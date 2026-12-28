//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/heads/spaces.h"

#include <algorithm>
#include <mutex>
#include <set>
#include <stdexcept>
#include <utility>

#include "dagda/domain/domain_id.h"
#include "dagda/heads/control_node_store.h"
#include "dagda/store/messages.h"
#include "dannan/encoding/base.h"

namespace dagda::heads {
namespace {

using dannan::contract::Lock;

contract::RetentionDot retention_dot(const Dot& dot) { return {dot.author, dot.sequence}; }

// A reader that holds its own source, for one bounded walk.
class NodesWithin final : public TreeNodeStore {
 public:
  NodesWithin(store::LocalStore& control, store::DistributedStore& store, std::chrono::milliseconds bound, std::function<std::chrono::milliseconds()> left)
      : _source(store, bound, std::move(left)), _nodes(ControlTreeNodeStore::for_reading(control, _source)) {}
  ObjectId put(std::span<const uint8_t> node) override { return _nodes.put(node); }
  std::optional<Bytes> get(const ObjectId& id) const override { return _nodes.get(id); }

 private:
  BoundedTreeNodeSource _source;
  ControlTreeNodeStore _nodes;
};

// A commit's or a merge's nodes, each held from before it is asked for until this goes: after the
// commit's claims and its acceptance, or with the attempt that failed.
class HeldNodes final : public TreeNodeStore {
 public:
  HeldNodes(store::LocalStore& control, store::ControlObjectSource& source, ledger::Holds& holds)
      : _hold(holds), _nodes(ControlTreeNodeStore::for_commit(control, source, &_hold)) {}
  ObjectId put(std::span<const uint8_t> node) override { return _nodes.put(node); }
  std::optional<Bytes> get(const ObjectId& id) const override { return _nodes.get(id); }
  std::optional<ObjectId> lost() const override { return _nodes.lost(); }

 private:
  ledger::Hold _hold;
  ControlTreeNodeStore _nodes;
};

}  // namespace

std::vector<ObjectId> StoreClaimBarrier::retain_data_here(const std::vector<ObjectId>& ids, const Dot& dot) {
  return _store.retain_data_here(ids, retention_dot(dot));
}

std::vector<ObjectId> StoreClaimBarrier::retain_data(const std::vector<ObjectId>& ids, const Dot& dot) { return _store.retain_data(ids, retention_dot(dot)); }

ControlClaimed StoreClaimBarrier::retain_control_here(const std::vector<ObjectId>& ids, const Dot& dot) {
  auto claim = _store.retain_control(ids, retention_dot(dot), store::DistributedStore::ClaimScope::here, {}, _store.claim_bound());
  return {claim.held_here, std::move(claim.not_local)};
}

std::vector<ObjectId> StoreClaimBarrier::renew_control_here(const std::vector<ObjectId>& ids) { return _store.renew_control_here(ids); }

std::vector<ObjectId> StoreClaimBarrier::renew_data_here(const std::vector<ObjectId>& ids) { return _store.renew_data_here(ids); }

void StoreClaimBarrier::retain_on_peers(const SpaceId& space, const Dot& dot, const CommitClaims& claims, uint64_t ticket) {
  _store.claim_on_members(space, retention_dot(dot), claims.data, claims.control, ticket);
}

uint64_t StoreClaimBarrier::owe_peers(const Dot& dot, const std::vector<ObjectId>& elsewhere) {
  try {
    return _store.owe_claims(retention_dot(dot), elsewhere);
  } catch (const ledger::ClaimDebtsFull&) {
    throw HeadsNotReady(std::string(Space::owed_full_refusal));
  }
}

namespace {

// The services a node must hand the spaces: there is no default wall clock or file system.
Spaces::Services required(Spaces::Services services) {
  if (services.wall == nullptr) throw std::invalid_argument("the head spaces need a wall clock");
  if (services.files == nullptr) throw std::invalid_argument("the head spaces need a file system");
  return services;
}

}  // namespace

Spaces::Spaces(Services services)
    : _services(required(std::move(services))),
      _barrier(_services.store, [this] { _services.context.events().notify(_services.claims_event); }),
      _tree_source(_services.store, _services.exchange.tree_node_call),
      _held(space_directories(_services.state)),
      _guard(_services.context.logger("dagda.heads")),
      _logger(_services.context.logger("dagda.heads")),
      _thread([this](std::stop_token stop) { _services.context.threads().loop("dagda.heads", stop, [this, stop] { worker(stop); }); }),
      _handle_thread([this](std::stop_token stop) { _services.context.threads().loop("dagda.heads.handle", stop, [this, stop] { handle_worker(stop); }); }) {
  if (_services.local_key) {
    const auto domain = domain::node_local_domain(_services.context.identity().id());
    Bytes aad;
    const std::string_view label = "dagda/node-local/generations/1";
    aad.insert(aad.end(), label.begin(), label.end());
    aad.insert(aad.end(), domain.bytes.begin(), domain.bytes.end());
    _generations = std::make_unique<NodeLocalGenerations>(NodeLocalGenerations::file(_services.state), _services.local_key, std::move(aad), *_services.files);
  }
  bind_routes();
}

Spaces::~Spaces() { stop(); }

void Spaces::stop() {
  {
    Lock lock(_queue_mutex);
    _stopping.store(true, std::memory_order_release);
  }
  // Routes first, so no request reaches a space while its exchange stops.
  unbind_routes();
  stop_handling();
  for (auto* exchange : exchanges()) exchange->stop();
  if (_thread.joinable()) {
    _thread.request_stop();
    _queue_changed.notify_all();
    _thread.join();
  }
  for (auto* exchange : exchanges()) exchange->space().replica().keep_facts();
}

bool Spaces::submit(std::function<void()> job) {
  {
    Lock lock(_queue_mutex);
    if (_stopping.load(std::memory_order_acquire)) return false;
    _queue.push_back(std::move(job));
  }
  _queue_changed.notify_one();
  return true;
}

void Spaces::worker(std::stop_token stop) {
  for (;;) {
    std::function<void()> job;
    {
      Lock lock(_queue_mutex);
      _queue_changed.wait(lock.native(), stop, [&]() DANNAN_REQUIRES(_queue_mutex) { return !_queue.empty(); });
      if (_queue.empty()) return;
      job = std::move(_queue.front());
      _queue.pop_front();
    }
    job();
  }
}

dannan::net::Handled Spaces::defer(const dannan::membership::NodeRecord& peer, dannan::sched::FrameType frame, dannan::net::Message request,
                                   dannan::net::Answer& answer) {
  {
    Lock lock(_handle_mutex);
    if (_handle_stopping) return dannan::net::Handled::failed(503, "stopping", "the node's head spaces are stopping");
    // Shared, as std::function must be copyable; run once.
    auto kept = std::make_shared<dannan::net::Answer>(std::move(answer));
    _handling.push_back([this, peer, frame, request = std::move(request), kept]() {
      dannan::net::Handled handled = dannan::net::Handled::unrecognised();
      try {
        handled = handle(peer, frame, request);
      } catch (const std::exception& error) {
        handled = dannan::net::Handled::failed(500, "internal", error.what());
      }
      if (handled.outcome() == dannan::net::Handled::Outcome::unrecognised) return kept->fail(501, "unrecognised", "no handler for this type");
      (*kept)(handled.take_reply());
    });
  }
  _handle_changed.notify_one();
  return dannan::net::Handled::deferred();
}

void Spaces::handle_worker(std::stop_token stop) {
  for (;;) {
    std::function<void()> job;
    {
      Lock lock(_handle_mutex);
      _handle_changed.wait(lock.native(), stop, [&]() DANNAN_REQUIRES(_handle_mutex) { return !_handling.empty(); });
      if (_handling.empty()) return;
      job = std::move(_handling.front());
      _handling.pop_front();
    }
    job();
  }
}

void Spaces::stop_handling() {
  std::deque<std::function<void()>> refused;
  {
    Lock lock(_handle_mutex);
    _handle_stopping = true;
    refused.swap(_handling);
  }
  // Dropped outside the lock: each Answer dropped ungiven refuses its call (500 "abandoned").
  refused.clear();
  if (_handle_thread.joinable()) {
    _handle_thread.request_stop();
    _handle_changed.notify_all();
    _handle_thread.join();
  }
}

Space& Spaces::open(SpaceSpec spec) {
  if (const auto why = policy_refusal(spec.policy)) throw std::invalid_argument(*why);
  const auto id = id_of(spec.name);
  Lock lock(_mutex);
  if (_spaces.contains(id)) throw std::invalid_argument("head space " + spec.name + " is open already");
  if (spec.policy.is_node_local()) return open_node_local_locked(std::move(spec), id);

  auto seed = std::make_unique<CacheSeed>(_services.cache, _services.content_key, _services.domain, spec.seed_magic, _logger, *_services.files);

  ReplicaOptions replica;
  replica.directory = space_directory(_services.state, id);
  replica.content_key = _services.content_key;
  replica.local_key = _services.local_key;
  replica.magics = spec.magics;
  replica.aad = replica_aad(_services.domain, id);
  replica.codec = spec.codec;
  replica.recovery_seed = seed->load(id);
  // A joiner never holds genesis as authority, whatever the spec says of a founder.
  replica.accept_pristine_genesis_authority = spec.accept_pristine_genesis_authority && !_services.exchange.joiner;
  replica.materialization_cache_limit_bytes = spec.materialization_cache_limit_bytes;
  auto& control = _services.control;
  // A tree node any of the space's stores lacks is fetched within tree_node_call, every peer
  // asked at once: a peer's pushed delta applied in the push's handler, maintenance's import
  // under the space's lock, and a caller's commit or read, each bounded work (finding 1, the
  // maintainer's decision, 2026-12-02). Replay writes nodes locally and replicates nothing: the
  // commit reached its holders when made, and rebuilding a local head must not depend on peers.
  auto& source = _tree_source;
  replica.tree_store = [&control, &source] { return std::make_unique<ControlTreeNodeStore>(ControlTreeNodeStore::for_replay(control, source)); };
  replica.time = &_services.context.time().source();
  replica.wall = _services.wall;
  replica.files = _services.files;
  replica.file_identity = _services.file_identity;
  replica.logger = _logger;

  SpaceServices services;
  services.self = _services.context.identity().id();
  services.commit_nodes = [&control, &source, &holds = _services.holds] { return std::make_unique<HeldNodes>(control, source, holds); };
  services.read_nodes = [&control, &source] { return std::make_unique<ControlTreeNodeStore>(ControlTreeNodeStore::for_reading(control, source)); };
  services.read_nodes_within = [&control, &store = _services.store,
                                bound = _services.exchange.tree_node_call](std::function<std::chrono::milliseconds()> left) {
    return std::make_unique<NodesWithin>(control, store, bound, std::move(left));
  };
  ClaimBarrier* const barrier = _services.exchange.claims ? _services.exchange.claims : &_barrier;
  services.claims = barrier;
  services.wall = _services.wall;
  services.guard = &_guard;
  services.seed = seed.get();
  services.space = id;
  auto& nodes = _services.context.nodes();
  services.membership_stamp = [&nodes] {
    auto active = nodes.active();
    std::sort(active.begin(), active.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    uint64_t stamp = 1469598103934665603ULL;
    for (const auto& peer : active)
      for (const auto byte : peer.id.bytes) stamp = (stamp ^ byte) * 1099511628211ULL;
    return stamp;
  };

  if (spec.unaddressed && _unaddressed)
    throw std::invalid_argument("head space " + spec.name + " and " + _unaddressed->name() + " both take unaddressed messages");

  std::function<bool(std::function<void()>)> catch_up;
  if (_services.catch_up) catch_up = [this](std::function<void()> job) { return submit(std::move(job)); };
  auto exchange = std::make_unique<Exchange>(Exchange::Services{_services.context, _services.exchange, id, spec.name, spec.unaddressed, spec.generation_advert,
                                                                spec.write_copies_advert, barrier, _services.wall, _services.garbage_grace, _services.time,
                                                                _services.metadata_event, _services.wake, &_guard, catch_up});
  auto* exchanging = exchange.get();
  services.converge = [exchanging](dannan::contract::TimePoint by) { return exchanging->read_base(by); };
  services.accepted = [exchanging](const Acceptance& acceptance, bool heads_changed, const Record& committed) {
    exchanging->accepted(acceptance, heads_changed, committed);
  };
  services.owed_changed = [exchanging] { exchanging->wake_replicator(); };
  services.publish_policy = [exchanging](const Record& record) { (void)exchanging->publish_to_active(record); };
  services.confirm = [exchanging](const Record& record) { return exchanging->confirm(record); };
  services.members = [exchanging] { return exchanging->members(); };
  services.compare = [exchanging](dannan::contract::TimePoint by) { return exchanging->read_by_majority(by); };
  services.view_ttl = _services.exchange.view_ttl;
  services.view_time = _services.exchange.view_time;
  services.remote = [exchanging] { return exchanging->remote_known(); };
  services.others = [exchanging] { return exchanging->others(); };
  const auto writer = services.self;
  services.scope_refusal = [exchanging, writer] { return exchanging->scope_refusal(writer); };

  const bool unaddressed = spec.unaddressed;
  const bool sweep_after_holders = spec.sweep_after_holders;
  if (sweep_after_holders) services.held_by_all = [exchanging] { return exchanging->held_by_all(); };
  auto space = std::make_unique<Space>(std::move(spec), std::move(replica), std::move(services));
  auto& out = *space;
  exchanging->attach(out);
  if (sweep_after_holders) exchanging->keep_holders_table();
  if (unaddressed) _unaddressed = exchanging;
  _opened.push_back(exchanging);
  _exchanges.emplace(id, std::move(exchange));
  _seeds.emplace(id, std::move(seed));
  _spaces.emplace(id, std::move(space));
  return out;
}

// D3: this node's alone. No exchange, no seed in the shared cache (sealed under the
// domain's key), no claim in the shared store; the replica and the tree nodes sealed
// under the node-local key, with the node-local domain in every AAD.
Space& Spaces::open_node_local_locked(SpaceSpec spec, const SpaceId& id) {
  if (spec.unaddressed) throw std::invalid_argument("node-local head space " + spec.name + " answers no peer, so it takes no unaddressed message");
  if (!_services.local_key || !_generations) throw std::invalid_argument("node-local head space " + spec.name + " needs this node's node-local key");
  const auto self = _services.context.identity().id();
  const auto domain = domain::node_local_domain(self);
  const auto directory = space_directory(_services.state, id);
  auto pack = std::make_unique<NodePack>(directory / "nodes", _services.local_key, replica_aad(domain, id)(Magic{}), _logger, *_services.files);
  auto* nodes = pack.get();

  ReplicaOptions replica;
  replica.directory = directory;
  replica.content_key = _services.local_key;
  replica.local_key = _services.local_key;
  replica.magics = spec.magics;
  replica.aad = replica_aad(domain, id);
  replica.codec = spec.codec;
  replica.accept_pristine_genesis_authority = spec.accept_pristine_genesis_authority;
  replica.materialization_cache_limit_bytes = spec.materialization_cache_limit_bytes;
  replica.tree_store = nodes->factory();
  replica.time = &_services.context.time().source();
  replica.wall = _services.wall;
  replica.files = _services.files;
  replica.file_identity = _services.file_identity;
  replica.logger = _logger;

  SpaceServices services;
  services.self = self;
  services.commit_nodes = nodes->factory();
  services.read_nodes = nodes->factory();
  services.claims = &_node_local_barrier;
  services.wall = _services.wall;
  services.guard = &_guard;
  services.space = id;
  // No rollback: each accepted head raises the record kept outside the space's directory.
  auto* generations = _generations.get();
  services.accepted = [generations, id](const Acceptance&, bool, const Record& committed) { generations->raise(id, committed.generation); };

  auto space = std::make_unique<Space>(std::move(spec), std::move(replica), std::move(services));
  auto& out = *space;
  if (const auto recorded = generations->of(id); out.replica().committed().generation < recorded)
    throw std::runtime_error("node-local head space " + out.name() + " opens at generation " + std::to_string(out.replica().committed().generation) +
                             " and this node recorded generation " + std::to_string(recorded) + " for it: an older copy restored in place is refused (" +
                             directory.string() + ")");
  // The founder is this node, alone: the exchange's forming, with no peer to ask first.
  if (out.replica().committed().generation <= 1 && out.spec().founding) {
    const auto base = genesis_record(out.codec()->genesis());
    const auto writer = nodes->factory()();
    State state = out.spec().founding(*writer);
    out.check_declaration(nullptr, out.codec()->head_fields(state), *writer);
    Record formed;
    formed.generation = base.generation + 1;
    formed.previous = base.hash;
    formed.payload = out.codec()->encode_full(state);
    formed.hash = record_hash(formed.generation, formed.previous, formed.payload);
    Acceptance acceptance;
    acceptance.generation = formed.generation;
    acceptance.hash = formed.hash;
    acceptance.required = 1;
    acceptance.replicas = {self};
    if (!out.replica().store_commit(formed) || !out.accept(acceptance))
      throw std::runtime_error("node-local head space " + out.name() + " could not store the head it was founded with");
  }
  _packs.emplace(id, std::move(pack));
  _spaces.emplace(id, std::move(space));
  return out;
}

size_t Spaces::upkeep_node_local() {
  std::vector<std::pair<Space*, NodePack*>> local;
  {
    Lock lock(_mutex);
    for (const auto& [id, pack] : _packs) local.emplace_back(_spaces.at(id).get(), pack.get());
  }
  size_t compacted = 0;
  for (auto [space, pack] : local) {
    space->upkeep_node_local([&](const std::set<ObjectId>& reached) {
      // Only when it frees something worth a rewrite: a quarter of the pack, or more.
      if (pack->nodes() <= reached.size() + reached.size() / 3) return;
      const auto result = pack->compact(reached);
      ++compacted;
      _logger.info("node-local space " + space->name() + " compacted kept=" + std::to_string(result.kept) + " dropped=" + std::to_string(result.dropped) +
                   " bytes=" + std::to_string(result.bytes_before) + "->" + std::to_string(result.bytes_after));
    });
  }
  return compacted;
}

Exchange* Spaces::exchange(const SpaceId& space) const {
  Lock lock(_mutex);
  const auto found = _exchanges.find(space);
  return found == _exchanges.end() ? nullptr : found->second.get();
}

std::vector<Exchange*> Spaces::exchanges() const {
  Lock lock(_mutex);
  return _opened;
}

Exchange* Spaces::addressed_to(const std::optional<SpaceId>& space) const {
  if (space) return exchange(*space);
  Lock lock(_mutex);
  return _unaddressed;
}

void Spaces::bind_routes() {
  const auto& n = _services.exchange.types;
  _bound = {n.put_history_entry,  n.put_commit,    n.accept_commit, n.get_history_entry, n.has_history_entry, n.get_heads,
            n.get_history_record, n.get_committed, n.get_current,   n.get_identity,      n.get_authors,       n.notice};
  for (const auto type : _bound) {
    const bool deferred = type == n.put_history_entry || type == n.put_commit || type == n.accept_commit;
    _services.context.routes().bind_deferred(type, [this, deferred](const dannan::membership::NodeRecord& peer, dannan::sched::FrameType frame,
                                                                    dannan::net::Message request, dannan::net::Answer& answer) {
      if (_services.front) {
        if (auto answered = _services.front(peer, frame, request)) return std::move(*answered);
      }
      if (deferred) return defer(peer, frame, std::move(request), answer);
      return handle(peer, frame, request);
    });
  }
}

void Spaces::unbind_routes() {
  for (const auto type : _bound) _services.context.routes().unbind(type);
  _bound.clear();
}

dannan::net::Handled Spaces::handle(const dannan::membership::NodeRecord& peer, dannan::sched::FrameType, const dannan::net::Message& request) {
  using dannan::net::Handled;
  using dannan::net::Message;
  namespace store_message = store::message;
  const auto& n = _services.exchange.types;
  const auto not_open = [this](const std::optional<SpaceId>& space) {
    if (space && _held.contains(dannan::encoding::hex(space->bytes)))
      return Handled::failed(503, "space_held_not_open", "this node holds the head space asked of and has not opened it");
    return Handled::failed(503, "space_not_open", "the head space asked of is not open on this node");
  };
  const auto yes_no = [](bool answer) { return Handled::processed(Message{store_message::bool_reply, store_message::encode_bool(answer), {}}); };
  const auto payload = std::span<const uint8_t>(request.payload);
  const auto type = request.type;

  if (type == n.put_history_entry || type == n.put_commit) {
    const auto commit = message::addressed(payload, [](std::span<const uint8_t> bytes) { return decode_history_entry(bytes); });
    auto* exchange = addressed_to(commit.space);
    if (!exchange) return not_open(commit.space);
    if (const auto why = exchange->scope_refusal(peer.id)) return Handled::failed(403, "scope_refused", *why);
    const bool imported = exchange->space().replica().import_history(commit.form);
    // An import can prune an accepted head and so move the committed one, with no accept.
    exchange->space().notice_if_moved();
    return yes_no(imported);
  }
  if (type == n.accept_commit) {
    const auto accepted = message::addressed(payload, [](std::span<const uint8_t> bytes) { return message::decode_accept(bytes); });
    const auto& acceptance = accepted.form.acceptance;
    auto* exchange = addressed_to(accepted.space);
    if (!exchange) return not_open(accepted.space);
    if (const auto why = exchange->scope_refusal(peer.id)) return Handled::failed(403, "scope_refused", *why);
    // The owner's admission of a peer's head (D6's HLC): refused with its reason, which the
    // offering peer records and offers again later.
    if (const auto why = exchange->space().admit(acceptance.hash, peer.id)) return Handled::failed(409, "not_admitted", *why);
    // A yes counts this node among the head's holders: it holds the tree the head introduced
    // first, whatever body brought the record (finding 1d).
    if (!exchange->space().hold_introduced(acceptance.hash)) return yes_no(false);
    // And what the commits it missed before that one introduced, for as long as the peer waits for
    // a call that moves nothing; a later offer goes on from what was fetched.
    const auto& time = _services.context.time().source();
    const auto by = time.now() + _services.exchange.call_no_progress;
    const auto left = [&time, by] { return std::chrono::ceil<std::chrono::milliseconds>(by - time.now()); };
    if (!exchange->space().hold_beyond_own(acceptance.hash, left, {}, true)) return yes_no(false);
    // Nor does it count where the commit was let go on the clocks alone: they cannot tell it from another one under the
    // same number, which a node restored from an older copy of its state writes.
    bool behind_by_clock = false;
    const bool taken = exchange->space().accept(acceptance, &behind_by_clock);
    if (!taken || behind_by_clock) return yes_no(false);
    // Only now that the head is held here is the peer's word on what is closed beside it taken.
    (void)exchange->space().replica().learn_closed(accepted.form.closed_puts, {{acceptance.generation, acceptance.hash}});
    return yes_no(true);
  }
  if (type == n.notice) {
    const auto notice = message::addressed(payload, [](std::span<const uint8_t> bytes) { return message::decode_notice(bytes); });
    if (auto* exchange = addressed_to(notice.space)) exchange->note_notice(peer.id, notice.form);
    return Handled::processed();
  }
  if (type == n.get_history_entry || type == n.get_history_record || type == n.has_history_entry) {
    const auto hash = message::addressed(payload, [](std::span<const uint8_t> bytes) { return message::decode_hash(bytes); });
    auto* exchange = addressed_to(hash.space);
    if (!exchange) return not_open(hash.space);
    auto& replica = exchange->space().replica();
    if (type == n.has_history_entry) return yes_no(replica.history_contains(hash.form));
    // Repair of a peer's unreconstructable head is served as a whole body, whatever shape
    // is stored.
    const auto entry = type == n.get_history_entry ? replica.history_entry(hash.form) : replica.full_history_record(hash.form);
    if (!entry)
      return Handled::failed(404, "not_found", type == n.get_history_entry ? "metadata history entry unavailable" : "metadata history record unavailable");
    return Handled::processed(Message{n.history_entry_reply, encode_history_entry(*entry), {}});
  }

  const auto asked = message::space_of_empty(payload);
  auto* exchange = addressed_to(asked);
  if (!exchange) return not_open(asked);
  auto& replica = exchange->space().replica();
  if (type == n.get_heads) return Handled::processed(Message{n.heads_reply, encode_acceptance_set(exchange->certificates()), {}});
  if (type == n.get_committed) return Handled::processed(Message{n.record_reply, encode_record(replica.committed()), {}});
  if (type == n.get_current) return Handled::processed(Message{n.record_reply, encode_record(replica.current()), {}});
  // R11: the committed identity. Macha's case compares it with current_identity(), equal
  // unless a journal is mid-replay.
  if (type == n.get_identity) return Handled::processed(Message{n.identity_reply, message::encode_identity(replica.committed_identity()), {}});
  if (type == n.get_authors) return Handled::processed(Message{n.authors_reply, message::encode_authors(exchange->authors_answer()), {}});
  return Handled::unrecognised();
}

Space* Spaces::find(const SpaceId& space) const {
  Lock lock(_mutex);
  const auto found = _spaces.find(space);
  return found == _spaces.end() ? nullptr : found->second.get();
}

}  // namespace dagda::heads
