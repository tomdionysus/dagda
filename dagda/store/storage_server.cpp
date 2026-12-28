//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/storage_server.h"

#include <algorithm>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dagda/ledger/trie_diff.h"
#include "dagda/store/messages.h"
#include "dagda/store/placement.h"
#include "dagda/store/put_claim.h"
#include "dannan/contract/scope.h"
#include "dannan/identity/node_id.h"
#include "dannan/membership/node_record.h"

namespace dagda::store {
namespace {

using dannan::net::Handled;
using dannan::net::Message;
using dannan::sched::FrameType;

Handled reply(dannan::net::MessageType type, Bytes payload) { return Handled::processed({type, std::move(payload), {}}); }

// A request that tried once, or a control slot not free.
Handled busy() { return Handled::failed(503, "storage_busy", "DATA resource admission busy or stopping"); }
// A request that waited with no deadline and still has no admission: the node is
// stopping, or its arbiter stalled for a whole no-progress window. Macha's words for both.
Handled gave_up() { return Handled::failed(503, "stopping", "DATA resource admission stopping"); }
// A request that waited its whole data_wait and still has no admission: busy, to be
// asked again later.
Handled waited_out() { return Handled::failed(503, "storage_busy", "DATA resource admission busy past its wait; try later"); }
// A put the pool did not take: full, or no disk is there to take it, which is no full store.
Handled put_refused(const StoragePool& data) {
  if (!data.online_backends()) return Handled::failed(503, "storage_unavailable", "no DATA disk is online");
  return Handled::failed(507, "storage_full", "storage limit reached");
}

}  // namespace

const std::vector<dannan::net::MessageType>& StorageServer::served() {
  static const std::vector<dannan::net::MessageType> types{
      message::have_object,        message::get_object,         message::put_object,           message::delete_object,
      message::get_control_object, message::put_control_object, message::put_object_deferred,  message::object_durability_barrier,
      message::retain_objects,     message::have_objects,       message::have_control_objects, message::have_valid_objects,
      message::trie_diff,          message::durability_covered, message::remove_objects,       message::offer_objects,
      message::get_objects,        message::object_claims,      message::unkept_objects,       message::repeat_claims,
      message::repeat_object,
  };
  return types;
}

StorageServer::StorageServer(dannan::Context& context, Stores stores, StorageServerOptions options, StorageServerAdmission admission)
    : _context(context),
      _data(stores.data),
      _control(stores.control),
      _claims(stores.claims),
      _cache(stores.cache),
      _ledger(stores.ledger),
      _currency(stores.currency),
      _unkept(std::move(stores.unkept)),
      _space_heads(std::move(stores.space_heads)),
      _deletes(stores.deletes),
      _offers(stores.offers),
      _options(options),
      _admission(admission),
      _logger(context.logger("dagda.server")),
      _storage_event(context.events().kind("storage")),
      _activity(stores.activity ? *stores.activity : context.activity()),
      _hosts_extents(options.hosts_extents) {
  refresh();
  for (const auto type : served()) {
    if (type == message::put_object || type == message::put_object_deferred) {
      // The request is the handler's own, so the object is sealed where it arrived, and
      // its buffer goes back to the node's pool once stored. It always answers at once.
      _context.routes().bind_deferred(type, [this](const dannan::membership::NodeRecord& peer, FrameType frame, Message request, dannan::net::Answer&) {
        auto handled = handle_put(peer, frame, request, request.payload);
        _context.buffers()->give(std::move(request.payload));
        return handled;
      });
      continue;
    }
    _context.routes().bind(
        type, [this](const dannan::membership::NodeRecord& peer, FrameType frame, const Message& request) { return handle(peer, frame, request); });
  }
  _refresher = std::jthread([this](std::stop_token stop) { _context.threads().loop("dagda.storage-refresh", stop, [this, stop] { refresh_loop(stop); }); });
}

// Routes first, so no request reaches a store while the refresher stops.
StorageServer::~StorageServer() {
  for (const auto type : served()) _context.routes().unbind(type);
  _refresher.request_stop();
  _refresh_wake.notify_all();
  if (_refresher.joinable()) _refresher.join();
}

void StorageServer::refresh() {
  const auto started = _context.time().now();
  _data.refresh();
  const auto refresh_ms = std::chrono::duration_cast<std::chrono::milliseconds>(_context.time().now() - started).count();
  if (refresh_ms >= 100) _logger.trace("DIAG node-stage stage=storage-refresh elapsed_ms=" + std::to_string(refresh_ms));
  advertise();
  // A disk come back changes what this node holds, with nothing written.
  const auto online = _data.online_backends();
  if (online > _online_backends.exchange(online, std::memory_order_relaxed)) _context.events().notify(_storage_event);
}

void StorageServer::set_hosts_extents(bool hosts) {
  _hosts_extents.store(hosts, std::memory_order_relaxed);
  advertise();
}

void StorageServer::advertise() {
  auto& nodes = _context.nodes();
  nodes.advertise(capacity_advert, dannan::membership::u64_advert(_data.limit()));
  StoreFigures figures;
  figures.used = _data.used();
  figures.backends_online = _data.online_backends();
  if (_cache) {
    const auto extent = static_cast<uint64_t>(_options.extent_size);
    const auto stats = _cache->stats();
    figures.has_cache = true;
    figures.cache_capacity = static_cast<uint64_t>(_cache->max_blocks()) * extent;
    figures.cache_used = static_cast<uint64_t>(_cache->blocks()) * extent;
    figures.cache_hits = stats.hits;
    figures.cache_misses = stats.misses;
    figures.cache_evictions = stats.evictions;
  }
  nodes.advertise(figures_advert, encode_figures(figures));
  if (_hosts_extents.load(std::memory_order_relaxed)) {
    // Open, the extents advert says what the hosting one said until now, and a record carries
    // as few adverts as it can: this one first, so that no record carries neither.
    nodes.advertise(extents_advert, Bytes{1});
    nodes.withdraw(hosting_advert);
  } else {
    // This one first: a record between the two is not read as a store still opening.
    nodes.withdraw(hosting_advert);
    nodes.withdraw(extents_advert);
  }
}

void StorageServer::refresh_loop(std::stop_token stop) {
  while (!stop.stop_requested()) {
    {
      std::unique_lock lock(_refresh_mutex);
      _refresh_wake.wait_for(lock, stop, _options.refresh_interval, [] { return false; });
    }
    if (stop.stop_requested()) return;
    refresh();
  }
}

std::optional<DataAdmission> StorageServer::admit_data(FrameType frame, uint64_t bytes, bool wait) {
  return store::admit_data(_admission.credit, _admission.io, frame, bytes, wait ? _options.data_wait : std::chrono::milliseconds::zero());
}

Handled StorageServer::refused_after_wait(dannan::contract::TimePoint asked) const {
  return _context.time().source().now() - asked >= _options.data_wait ? waited_out() : gave_up();
}

std::optional<IoReserve::Slot> StorageServer::admit_control() { return store::admit_control(_admission.io, _options.admission_wait); }

std::optional<Handled> StorageServer::scope_refusal(const dannan::membership::NodeRecord& peer, const std::optional<message::WritePrincipal>& writer) const {
  const dannan::contract::Principal sender{dannan::contract::Principal::Kind::node, dannan::identity::to_string(peer.id)};
  const auto& principal = writer ? writer->principal : sender;
  const auto& prefix = writer && !writer->prefix.empty() ? writer->prefix : _options.domain.name;
  const auto decision = _context.identity().verify(principal, prefix);
  if (decision.allowed) return std::nullopt;
  return Handled::failed(403, "scope_refused", decision.why + " (scope generation " + std::to_string(decision.generation) + ")");
}

Handled StorageServer::answer_trie(const Message& request) {
  const auto question = ledger::decode_trie_question(request.payload);
  const auto now = _context.time().source().now();
  if (question.kind == ledger::TrieQuestionKind::root) {
    auto view = question.trie == ledger::TrieName::held_control ? _control.held_view() : _data.held_view();
    if (!view.identity.complete || !view.trie) return Handled::failed(503, "holdings_seeding", "this node is still listing what it holds");
    const auto summary = view.trie->root();
    {
      dannan::contract::Lock lock(_pins_mutex);
      std::erase_if(_pins,
                    [&](const Pinned& pinned) { return (pinned.name == question.trie && pinned.hash == summary.hash) || now - pinned.used > pinned_for; });
      const auto of_trie = [&](const Pinned& pinned) { return pinned.name == question.trie; };
      if (static_cast<size_t>(std::count_if(_pins.begin(), _pins.end(), of_trie)) >= pinned_max) _pins.erase(std::find_if(_pins.begin(), _pins.end(), of_trie));
      _pins.push_back({question.trie, summary.hash, std::move(view.trie), now});
    }
    return reply(message::trie_diff_reply, ledger::encode_trie_root(summary));
  }
  std::shared_ptr<const ledger::TrieUnion> trie;
  {
    dannan::contract::Lock lock(_pins_mutex);
    std::erase_if(_pins, [&](const Pinned& pinned) { return now - pinned.used > pinned_for; });
    for (auto& pinned : _pins)
      if (pinned.name == question.trie && pinned.hash == question.at) {
        pinned.used = now;
        trie = pinned.trie;
      }
  }
  if (!trie) return Handled::failed(410, "snapshot_gone", "the trie snapshot asked about is no longer pinned");
  if (question.kind == ledger::TrieQuestionKind::children)
    return reply(message::trie_diff_reply, ledger::encode_trie_children(trie->children(question.prefixes)));
  // Records only where a diff reads them: below a leaf's worth.
  try {
    return reply(message::trie_diff_reply, ledger::encode_trie_records(trie->records(question.prefixes, ledger::ObjectTrie::leaf_max)));
  } catch (const std::length_error&) {
    return Handled::failed(413, "prefix_too_large", "a prefix asked for holds more than a leaf");
  }
}

Handled StorageServer::handle(const dannan::membership::NodeRecord& peer, FrameType frame, const Message& request) {
  const auto type = request.type;
  const bool control_frame = dannan::sched::work_class(frame) == dannan::sched::WorkClass::control;
  const uint64_t extent = std::max<uint64_t>(1, _options.extent_size);
  try {
    if (type == message::have_object) {
      const auto id = message::decode_id(request.payload);
      // Control work never enters the DATA arbiter, and this reads DATA.
      if (control_frame) return Handled::failed(400, "invalid_request", "a full read of DATA is not control work");
      const auto admitted = admit_data(frame, extent, false);
      if (!admitted) return busy();
      // Repair trusts this "present" without verifying again, so the copy is
      // read, opened and hashed: a corrupt one never counts as a holder.
      // (have_objects and retain_objects check presence only.)
      return reply(message::bool_reply, message::encode_bool(_data.valid(id)));
    }
    if (type == message::have_objects || type == message::have_control_objects) {
      const auto question = type == message::have_control_objects ? message::decode_control_question(request.payload)
                                                                  : message::ControlQuestion{message::decode_ids(request.payload)};
      const auto& ids = question.ids;
      std::vector<bool> present;
      present.reserve(ids.size());
      if (type == message::have_control_objects) {
        // The CONTROL counterpart answers from the control store and never
        // touches DATA (law 1).
        if (question.claim)
          if (auto refused = scope_refusal(peer, std::nullopt)) return std::move(*refused);
        const auto slot = admit_control();
        if (!slot) return busy();
        // Asked for a put: every id is claimed for it, held or not, and then no delete can begin on one, so
        // the answer holds. The slot is held, so a delete under way is not waited for.
        if (question.claim) {
          const auto& source = _context.time().source();
          switch (claim_put(_data.claim_locks(), _claims, contract::RetentionClass::control, ids, *question.claim, source, source.now())) {
            case PutClaimed::stands:
              break;
            case PutClaimed::closed:
              return Handled::failed(409, "put_closed", "the put's number is closed here");
            case PutClaimed::deleting:
              return Handled::failed(503, "storage_busy", "a delete has one of the objects");
          }
        }
        for (const auto& id : ids) present.push_back(_control.has(id));
        return reply(message::have_control_objects_reply, message::encode_presence(present));
      }
      // One admission for the batch: index lookups, no object read.
      std::optional<DataAdmission> admitted;
      if (!control_frame) {
        admitted = admit_data(frame, extent, false);
        if (!admitted) return busy();
      }
      for (const auto& id : ids) present.push_back(_data.has(id));
      return reply(message::have_objects_reply, message::encode_presence(present));
    }
    if (type == message::unkept_objects) {
      const auto ids = message::decode_ids(request.payload, message::max_unkept_batch);
      if (!_unkept) return Handled::failed(503, "unkept_unknown", "this server was not given what it takes to tell");
      const auto slot = admit_control();
      if (!slot) return busy();
      std::string why;
      auto unkept = unkept_here(*_unkept, ids, why);
      if (!unkept) return Handled::failed(503, "inventory_behind", why);
      message::UnkeptAnswer answer{_context.nodes().members(), std::move(*unkept)};
      answer.members.insert(_context.identity().id());
      return reply(message::unkept_objects_reply, message::encode_unkept(answer));
    }
    if (type == message::offer_objects) {
      // Repair's offer: what is held from the index, then whether a copy could be
      // stored, then the book's say. One admission for the batch, as a presence.
      const auto ids = message::decode_ids(request.payload, message::max_offer_batch);
      std::optional<DataAdmission> admitted;
      if (!control_frame) {
        admitted = admit_data(frame, extent, false);
        if (!admitted) return busy();
      }
      const auto limit = _data.limit();
      const bool room = _data.online_backends() > 0 && (!limit || _data.used() + extent <= limit);
      std::vector<message::OfferAnswer> answers;
      answers.reserve(ids.size());
      for (const auto& id : ids) {
        if (_data.has(id))
          answers.push_back(message::OfferAnswer::held);
        else if (!room)
          answers.push_back(message::OfferAnswer::no_room);
        else if (_offers && !_offers->want(peer.id, id))
          answers.push_back(message::OfferAnswer::fetching);
        else
          answers.push_back(message::OfferAnswer::wanted);
      }
      return reply(message::offer_objects_reply, message::encode_offer_answers(answers));
    }
    if (type == message::have_valid_objects) {
      const auto ids = message::decode_ids(request.payload, message::max_valid_batch);
      // Per id: absence is an index lookup, final with every disk online; a
      // held copy is read, opened and hashed under one DATA admission, and
      // while admission is busy it is "cannot say now".
      std::vector<message::Validity> answers;
      answers.reserve(ids.size());
      bool refused_admission = false;
      for (const auto& id : ids) {
        auto held = message::Validity::cannot_say;
        const bool every_backend = _data.every_backend_online();
        if (!_data.has(id)) {
          if (every_backend && _data.every_backend_online()) held = message::Validity::absent;
        } else if (!refused_admission) {
          if (const auto admitted = admit_data(frame, extent, false))
            held = _data.valid(id) ? message::Validity::intact : _data.every_backend_online() ? message::Validity::absent : message::Validity::cannot_say;
          else
            refused_admission = true;
        }
        answers.push_back(held);
      }
      return reply(message::have_valid_objects_reply, message::encode_validity(answers));
    }
    if (type == message::get_object) {
      const auto id = message::decode_id(request.payload);
      const auto timing = [&](std::string_view stage, uint64_t bytes) {
        if (_options.serve_timing) _options.serve_timing("get_object " + std::string(stage) + " peer=" + peer.host + " bytes=" + std::to_string(bytes));
      };
      timing("arrived", 0);
      const auto asked = _context.time().source().now();
      auto admitted = admit_data(frame, extent, true);
      if (!admitted) return refused_after_wait(asked);
      timing("admitted", 0);
      // Not found is final only when no offline backend could hold it.
      const bool every_backend = _data.every_backend_online();
      // Read and opened in the reply itself: one buffer of the object's size, taken
      // from the node's pool, to which Dannan gives it back once it is written.
      const auto pool = _context.buffers();
      Bytes payload;
      // Asked before the bytes are read: a class named since is said by its own writer.
      const auto classes = _data.copy_classes(id);
      const uint64_t beside = 36 + (message::says_classes(classes) ? message::classes_overhead : 0);
      const auto size = _data.get_into(id, [&](uint64_t wanted) {
        if (payload.capacity() < beside + wanted) {
          pool->give(std::move(payload));
          payload = pool->take(beside + wanted);
        }
        return message::object_room(payload, id, wanted);
      });
      admitted.reset();
      timing("read", size.value_or(0));
      if (!size) {
        pool->give(std::move(payload));
        if (!every_backend || !_data.every_backend_online()) return Handled::failed(503, "storage_unavailable", "object not found on the backends online");
        // The status is the answer; the code says as well whether this node owes the object.
        return Handled::failed(404, _claims.retained(contract::RetentionClass::data, id) ? message::not_found_claimed : "not_found", "object not found");
      }
      message::append_classes(payload, classes);
      _activity.note(frame, *size);
      return reply(message::object_reply, std::move(payload));
    }
    if (type == message::get_objects) {
      // Repair's fetch of many: one admission of an extent, then the objects in order
      // while the reply stays within it, each sized from the index before it is read.
      const auto ids = message::decode_ids(request.payload, message::max_fetch_batch);
      const auto timing = [&](std::string_view stage, uint64_t bytes) {
        if (_options.serve_timing)
          _options.serve_timing("get_objects " + std::string(stage) + " peer=" + peer.host + " ids=" + std::to_string(ids.size()) +
                                " bytes=" + std::to_string(bytes));
      };
      timing("arrived", 0);
      const auto asked = _context.time().source().now();
      auto admitted = admit_data(frame, extent, true);
      if (!admitted) return refused_after_wait(asked);
      timing("admitted", 0);
      // Each object read and opened in the reply itself, which holds an extent at most
      // (a put refuses more): no buffer of an object's size besides.
      Bytes payload = _context.buffers()->take(4 + 5 * ids.size() + extent + message::classes_overhead);
      message::fetched_count(payload, static_cast<uint32_t>(ids.size()));
      uint64_t sent = 0;
      // What was said of classes, which counts towards the extent as the bytes do.
      uint64_t said = 0;
      Bytes says;
      bool full = false;
      for (size_t i = 0; i < ids.size(); ++i) {
        if (full) {
          message::fetched_answer(payload, message::Fetched::left);
          continue;
        }
        // Not found is final only when no offline backend could hold it.
        const bool every_backend = _data.every_backend_online();
        if (!_data.has(ids[i])) {
          message::fetched_answer(payload, every_backend && _data.every_backend_online() ? message::Fetched::absent : message::Fetched::unavailable);
          continue;
        }
        // Asked before the bytes are read, as get_object does.
        const auto classes = _data.copy_classes(ids[i]);
        says.clear();
        message::append_classes(says, classes);
        if (sent && sent + said + says.size() + _data.payload_size(ids[i]) > extent) {
          full = true;
          message::fetched_answer(payload, message::Fetched::left);
          continue;
        }
        const auto mark = payload.size();
        const auto size = _data.get_into(ids[i], [&](uint64_t wanted) { return message::fetched_room(payload, mark, wanted); });
        if (!size) {
          payload.resize(mark);
          message::fetched_answer(payload, message::Fetched::unavailable);
          continue;
        }
        message::fetched_classes(payload, mark, classes);
        sent += *size;
        said += says.size();
      }
      admitted.reset();
      _activity.note(frame, sent);
      timing("read", sent);
      return reply(message::get_objects_reply, std::move(payload));
    }
    if (type == message::get_control_object) {
      const auto id = message::decode_id(request.payload);
      std::optional<Bytes> data;
      std::vector<contract::RetentionDot> claims;
      {
        const auto slot = admit_control();
        if (!slot) return busy();
        // Before the bytes: a release that lands between leaves the asker a claim the same clock ends
        // there, where the other order would leave it a copy with none.
        for (const auto& [origin, sequence] : _claims.claims(contract::RetentionClass::control, id).adds) claims.push_back({origin, sequence});
        data = _control.get(id);
      }
      // A copy here that cannot be read is not a copy not held: the asker may forget a debt on the
      // word of a peer that says it has none (DistributedStore::recover_lost_control).
      if (!data && _control.has(id)) return Handled::failed(503, "storage_unavailable", "the control object here cannot be read");
      if (!data) return Handled::failed(404, "not_found", "control object not found");
      return reply(message::control_object_reply, message::encode_control_object(id, *data, claims));
    }
    if (type == message::put_object || type == message::put_object_deferred) return handle_put(peer, frame, request, {});
    if (type == message::put_control_object) {
      const auto object = message::decode_object(request.payload);
      if (auto refused = scope_refusal(peer, object.principal)) return std::move(*refused);
      const auto slot = admit_control();
      if (!slot) return busy();
      if (!_control.put(object.id, object.data)) return Handled::failed(507, "storage_full", "control storage limit reached");
      return Handled::processed();
    }
    if (type == message::delete_object) {
      const auto id = message::decode_id(request.payload);
      {
        // The claim check first, as Macha's handler (storage_server.cpp:393-410 at
        // f0597a4): a claimed object is claimed whatever the node's load. It marks the
        // object for the delete; admission is tried once under the mark, never waited for.
        const auto deletion = _data.claim_locks().deletion(id, [&] { return _claims.retained(contract::RetentionClass::data, id); });
        if (deletion.claimed()) return Handled::failed(409, "claimed", "object has an active retention claim");
        const auto admitted = admit_data(frame, extent, false);
        if (!admitted) return busy();
        (void)_data.remove(id);
      }
      if (_cache) (void)_cache->remove(id);
      advertise();
      return Handled::processed();
    }
    if (type == message::object_durability_barrier) {
      const auto barrier = message::decode_barrier(request.payload);
      const auto epoch = _context.identity().durability_epoch();
      if (barrier.ticket.epoch != epoch) {
        // The asker's ticket is from a previous process and can never come
        // true, but the objects may be on disk. With ids, answer from disk
        // with fresh tickets (discipline 1: re-derive, do not assert);
        // without, refuse.
        const auto expected = dannan::identity::to_string(barrier.ticket.epoch).substr(0, 8);
        const auto current = dannan::identity::to_string(epoch).substr(0, 8);
        if (barrier.probe.empty()) {
          _logger.debug("object durability barrier refused: epoch changed expected=" + expected + " current=" + current +
                        " domain=" + std::to_string(barrier.ticket.domain) + " generation=" + std::to_string(barrier.ticket.generation));
          return Handled::failed(409, "epoch_changed", "storage durability epoch changed");
        }
        // The bytes can have outlived the claim they were put under. It is made again first, durably, so no
        // delete can begin on what is answered for; an object it cannot be made on is not answered for.
        std::vector<ObjectId> claimed;
        if (barrier.claim) {
          if (auto refused = scope_refusal(peer, std::nullopt)) return std::move(*refused);
          const auto& source = _context.time().source();
          const auto stands = [&](std::span<const ObjectId> ids) {
            return claim_put(_data.claim_locks(), _claims, contract::RetentionClass::data, ids, *barrier.claim, source, source.now()) == PutClaimed::stands;
          };
          try {
            if (stands(barrier.probe)) {
              claimed = barrier.probe;
            } else {
              for (const auto& id : barrier.probe)
                if (stands(std::span<const ObjectId>(&id, 1))) claimed.push_back(id);
            }
          } catch (const std::exception& error) {
            return Handled::failed(500, "barrier_failed", std::string("the claims cannot be made durable: ") + error.what());
          }
        }
        message::BarrierProbeAnswer answer{epoch, {}};
        for (const auto& id : barrier.claim ? claimed : barrier.probe)
          if (auto ticket = _data.reassert_durable(id, barrier.ticket)) answer.present.emplace_back(id, *ticket);
        // An owed pass asks with no process's epoch, and may ask often.
        const auto said = "object durability re-derived after epoch change present=" + std::to_string(answer.present.size()) + "/" +
                          std::to_string(barrier.probe.size()) + " expected=" + expected + " current=" + current;
        if (barrier.ticket.epoch == dannan::identity::NodeId{})
          _logger.debug(said);
        else
          _logger.info(said);
        advertise();
        return reply(dannan::net::message::ok, message::encode_probe_answer(answer));
      }
      // The claims first, and apart: a state disk that fails them is no fault of the disk that holds the bytes.
      try {
        _claims.sync_claims();
      } catch (const std::exception& error) {
        return Handled::failed(500, "barrier_failed", std::string("the claims cannot be made durable: ") + error.what());
      }
      try {
        _data.durability_barrier(barrier.ticket, DurabilityUrgency::batchable);
      } catch (const std::exception& error) {
        return Handled::failed(500, "barrier_failed", std::string("storage durability barrier failed: ") + error.what());
      }
      advertise();
      return Handled::processed();
    }
    if (type == message::durability_covered) {
      const auto ticket = message::decode_ticket(request.payload);
      if (ticket.epoch != _context.identity().durability_epoch()) return Handled::failed(409, "epoch_changed", "storage durability epoch changed");
      return reply(message::bool_reply, message::encode_bool(_claims.claims_synced() && _data.durability_covered(ticket)));
    }
    if (type == message::retain_objects) {
      const auto retain = message::decode_retain(request.payload);
      if (auto refused = scope_refusal(peer, retain.principal)) return std::move(*refused);
      // A claim says "this node holds the object, young": its time is renewed,
      // its bytes not read. They were verified when put and on every read;
      // scrub finds later corruption. One that cannot be renewed is not present. The claim's journal is control work. Under
      // the objects' claim guard, either class, a sub-batch at a time, so no
      // delete removes a copy between this check and the claim and a large
      // publication does not stop every delete behind it. One a delete has
      // marked is not present.
      const auto slot = admit_control();
      if (!slot) return busy();
      const auto claim = [&](std::span<const ObjectId> part) {
        for (const auto& id : part)
          if (_data.claim_locks().deleting(id)) return false;
        try {
          if (!(retain.object_class == contract::RetentionClass::data ? _data.renew(part) : _control.renew(part)).empty()) return false;
        } catch (const std::exception& error) {
          _logger.warn("claim refused, an object here could not be renewed: " + std::string(error.what()));
          return false;
        }
        _claims.retain_batch(retain.object_class, std::vector<ObjectId>(part.begin(), part.end()), retain.dot);
        return true;
      };
      if (!_data.claim_locks().in_batches(retain.ids, claim)) return Handled::failed(409, "not_present", "retention object is not durably present");
      return Handled::processed();
    }
    if (type == message::repeat_claims || type == message::repeat_object) return handle_repeat(peer, frame, request);
    if (type == message::object_claims) {
      // Asked by a node bringing a copy from here, which makes these claims its own.
      const auto ids = message::decode_ids(request.payload, message::max_fetch_batch);
      const auto slot = admit_control();
      if (!slot) return busy();
      std::vector<std::vector<contract::RetentionDot>> claims;
      size_t dots = 0;
      for (const auto& id : ids) {
        const auto adds = _claims.claims(contract::RetentionClass::data, id).adds;
        if (!claims.empty() && dots + adds.size() > message::max_claims_reply) break;
        dots += adds.size();
        auto& held = claims.emplace_back();
        held.reserve(adds.size());
        for (const auto& [origin, sequence] : adds) held.push_back({origin, sequence});
      }
      return reply(message::object_claims_reply, message::encode_claims(claims));
    }
    if (type == message::remove_objects) {
      auto remove = message::decode_remove(request.payload);
      ReplicaRemoval answer;
      const auto& prefix = remove.writer.prefix.empty() ? _options.domain.name : remove.writer.prefix;
      const auto decision = _context.identity().verify(remove.writer.principal, prefix);
      if (!decision.allowed) {
        answer.refused = true;
        answer.scope_generation = decision.generation;
        answer.why = decision.why;
        return reply(message::remove_objects_reply, message::encode_removal(answer));
      }
      // The claims' journal and the unlinks: DATA device work.
      const auto asked = _context.time().source().now();
      const auto admitted = admit_data(frame, extent, true);
      if (!admitted) return refused_after_wait(asked);
      answer.objects = remove_here({_data, _claims, _ledger, _cache, _currency, _deletes}, std::move(remove.ids), remove.observed, &answer.why);
      advertise();
      return reply(message::remove_objects_reply, message::encode_removal(answer));
    }
    if (type == message::trie_diff) return answer_trie(request);
  } catch (const dannan::net::DecodeError& error) {
    return Handled::failed(400, "invalid_request", error.what());
  }
  return Handled::unrecognised();
}

Handled StorageServer::handle_repeat(const dannan::membership::NodeRecord& peer, FrameType frame, const Message& request) {
  using message::Repeated;
  const auto& source = _context.time().source();
  const auto asked = source.now();
  const auto repeat = message::decode_repeat(request.payload);
  const bool is_data = repeat.object_class == contract::RetentionClass::data;
  if ((request.type == message::repeat_object) != (is_data && repeat.data)) throw dannan::net::DecodeError("a repeat under the wrong message");
  if (is_data && repeat.data && repeat.data->size() > _options.extent_size)
    return Handled::failed(413, "too_large", "DATA object exceeds configured extent size");
  if (auto refused = scope_refusal(peer, repeat.principal)) return std::move(*refused);
  // Past this the sender may have done something else about them, and what it knew then is old.
  const auto late = [&, end = asked + repeat.time_left] { return source.now() >= end; };
  const auto too_late = [] { return Handled::failed(408, "too_late", "the sender no longer waits for these claims"); };

  // The heads, a space once, before any admission or stripe: they may be read from the device.
  std::vector<RepeatedClaimCheck> checks;
  {
    const auto listing = _ledger ? _ledger->release() : nullptr;
    struct Read {
      std::optional<contract::SpaceHeads> heads;
      bool failed = false;
    };
    std::map<contract::SpaceId, Read> read;
    const ReadSpaceHeads heads = [&](const contract::SpaceId& space) {
      const auto [found, fresh] = read.try_emplace(space);
      auto& kept = found->second;
      if (fresh && _space_heads) {
        try {
          kept.heads = _space_heads(space);
        } catch (const std::exception& error) {
          kept.failed = true;
          _logger.debug("a repeated claim is not judged, the heads of its space cannot be read: " + std::string(error.what()));
        }
      }
      if (kept.failed) throw std::runtime_error("the space's heads cannot be read");
      return kept.heads;
    };
    checks.reserve(repeat.claims.size());
    for (const auto& claim : repeat.claims) checks.emplace_back(_ledger, _deletes.records, listing, heads, claim.space, claim.dot);
  }

  // Each object's claims, by where their answers go.
  struct Asked {
    size_t claim;
    size_t answer;
  };
  std::map<ObjectId, std::vector<Asked>> by_id;
  size_t count = 0;
  for (size_t i = 0; i < repeat.claims.size(); ++i)
    for (const auto& id : repeat.claims[i].ids) by_id[id].push_back({i, count++});
  std::vector<ObjectId> ids;
  ids.reserve(by_id.size());
  for (const auto& [id, claims] : by_id) ids.push_back(id);

  // Bytes for the DATA device are admitted as a put's; everything else is control work.
  std::optional<DataAdmission> admitted;
  std::optional<IoReserve::Slot> slot;
  if (is_data && repeat.data) {
    admitted = admit_data(frame, repeat.data->size(), true);
    if (!admitted) return refused_after_wait(asked);
  } else {
    slot = admit_control();
    if (!slot) return busy();
  }

  // Under the object's stripe.
  const auto standing = [&](const ObjectId& id, const contract::RetentionDot& dot) {
    if (_data.claim_locks().deleting(id) || !(is_data ? _data.has(id) : _control.has(id))) return false;
    const auto adds = _claims.claims(repeat.object_class, id).adds;
    const auto found = adds.find(dot.origin);
    return found != adds.end() && found->second >= dot.sequence;
  };
  std::vector<Repeated> answers(count, Repeated::unchecked);
  std::optional<Handled> refused;
  bool stored = false;
  const auto step = [&](std::span<const ObjectId> part) {
    if (late()) {
      refused = too_late();
      return false;
    }
    std::map<ObjectId, std::vector<Asked>> wanted;
    for (const auto& id : part)
      for (const auto& one : by_id.at(id)) {
        const auto judged = checks[one.claim].judge(repeat.object_class, id);
        if (judged == ClaimJudgement::over) answers[one.answer] = Repeated::over;
        // Made here already, it needs no judging: a commit no listing has covered yet would keep it owed.
        if (judged == ClaimJudgement::unchecked && standing(id, repeat.claims[one.claim].dot)) answers[one.answer] = Repeated::stands;
        if (judged != ClaimJudgement::write) continue;
        // One a delete has marked is going: not present.
        answers[one.answer] = Repeated::absent;
        if (!_data.claim_locks().deleting(id)) wanted[id].push_back(one);
      }
    if (wanted.empty()) return true;
    std::vector<ObjectId> held;
    for (const auto& [id, claims] : wanted) held.push_back(id);
    std::vector<ObjectId> missing;
    try {
      missing = is_data ? _data.renew(held) : _control.renew(held);
    } catch (const std::exception& error) {
      // Neither held nor known to be missing: still owed.
      _logger.warn("claims not made, an object here could not be renewed: " + std::string(error.what()));
      for (const auto& [id, claims] : wanted)
        for (const auto& one : claims) answers[one.answer] = Repeated::unchecked;
      return true;
    }
    for (const auto& id : missing) {
      if (!repeat.data) {
        wanted.erase(id);
        continue;
      }
      // Under the stripe the claim is made under: no delete or sweep comes between them.
      if (is_data ? !_data.put(id, *repeat.data, repeat.classes.value_or(ledger::PutClasses::written(""))) : !_control.put(id, *repeat.data)) {
        refused = is_data ? put_refused(_data) : Handled::failed(507, "storage_full", "control storage limit reached");
        return false;
      }
      stored = true;
    }
    std::map<contract::RetentionDot, std::vector<ObjectId>> by_dot;
    for (const auto& [id, claims] : wanted)
      for (const auto& one : claims) by_dot[repeat.claims[one.claim].dot].push_back(id);
    if (!by_dot.empty()) _claims.retain_dots(repeat.object_class, by_dot);
    for (const auto& [id, claims] : wanted)
      for (const auto& one : claims) answers[one.answer] = Repeated::stands;
    return true;
  };
  (void)_data.claim_locks().in_batches(ids, step);
  if (stored && is_data) {
    _activity.note(frame, repeat.data->size());
    _context.events().notify(_storage_event);
    if (_offers) _offers->arrived(ids.front());
    advertise();
  }
  if (refused) return std::move(*refused);
  return reply(message::repeat_reply, message::encode_repeated(answers));
}

Handled StorageServer::handle_put(const dannan::membership::NodeRecord& peer, FrameType frame, const Message& request, std::span<uint8_t> writable) {
  const auto type = request.type;
  try {
    // Stored from the request's own bytes, and sealed in them when the request is
    // this handler's to spend: no second buffer of an extent.
    const auto object = message::decode_object_view(request.payload);
    if (object.data.size() > _options.extent_size) return Handled::failed(413, "too_large", "DATA object exceeds configured extent size");
    std::span<uint8_t> bytes;
    if (!writable.empty()) bytes = writable.subspan(static_cast<size_t>(object.data.data() - request.payload.data()), object.data.size());
    // Checked before the device is asked for anything: a refused writer
    // costs no admission.
    if (auto refused = scope_refusal(peer, object.principal)) return std::move(*refused);
    const auto asked = _context.time().source().now();
    const auto admitted = admit_data(frame, object.data.size(), true);
    if (!admitted) return refused_after_wait(asked);
    // Claimed before the bytes, so no delete takes them between the two.
    if (object.claim) {
      const auto& source = _context.time().source();
      switch (claim_put(_data.claim_locks(), _claims, contract::RetentionClass::data, object.id, *object.claim, source, asked + _options.data_wait,
                        type == message::put_object_deferred)) {
        case PutClaimed::stands:
          break;
        case PutClaimed::closed:
          return Handled::failed(409, "put_closed", "the put's number is closed here");
        case PutClaimed::deleting:
          return refused_after_wait(asked);
      }
    }
    _activity.note(frame, object.data.size());
    if (!_data.has(object.id)) _context.events().notify(_storage_event);
    // A sender that says nothing wrote it under its stored kind's class.
    const auto classes = object.classes.value_or(ledger::PutClasses::written(""));
    if (type == message::put_object_deferred) {
      // Bound to this process and the backend incarnation that took it: a
      // later barrier for a covered generation waits on nothing.
      const auto ticket = bytes.empty() ? _data.put_deferred(object.id, object.data, classes) : _data.put_deferred_in_place(object.id, bytes, classes);
      if (!ticket) return put_refused(_data);
      if (_offers) _offers->arrived(object.id);
      advertise();
      return reply(dannan::net::message::ok, message::encode_ticket(*ticket));
    }
    if (!(bytes.empty() ? _data.put(object.id, object.data, classes) : _data.put_in_place(object.id, bytes, classes))) return put_refused(_data);
    if (_offers) _offers->arrived(object.id);
    advertise();
    return Handled::processed();
  } catch (const dannan::net::DecodeError& error) {
    return Handled::failed(400, "invalid_request", error.what());
  }
}

}  // namespace dagda::store
