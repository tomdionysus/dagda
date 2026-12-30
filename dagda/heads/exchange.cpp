//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/heads/exchange.h"

#include <algorithm>
#include <atomic>
#include <boost/asio/strand.hpp>
#include <condition_variable>
#include <exception>
#include <future>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>

#include "dagda/contract/stopping.h"
#include "dagda/heads/register_map.h"
#include "dagda/store/messages.h"
#include "dagda/store/placement.h"
#include "dannan/contract/time_wait.h"
#include "dannan/encoding/base.h"
#include "dannan/identity/node_id.h"
#include "dannan/membership/node_record.h"
#include "dannan/placement/placement.h"

namespace dagda::heads {
namespace {

using contract::MaintenanceStopping;
using dannan::contract::Lock;
using dannan::membership::NodeRecord;
using dannan::net::CallOutcome;
using dannan::net::Message;

// How long a peer's certificate this replica cannot accept is left alone.
constexpr auto unacceptable_cooldown = std::chrono::seconds(30);
// The in-flight window of one history push: requests to one peer run in arrival order at
// the receiver, so a few overlap latency and appends while bounding what a call holds.
constexpr size_t transfer_window = 8;

// The bound on one majority offer, which confirm() runs on a thread of its own: every call the
// offer places ends by `deadline`, and is registered in `calls`, which confirm() stops once a
// majority holds the commit without it. Unset on any other thread.
struct OfferBound {
  dannan::contract::TimePoint deadline;
  contract::InFlightCalls* calls = nullptr;
};
thread_local const OfferBound* current_offer = nullptr;

// The refusals of a node that has not opened the space asked of (Spaces::handle): it has not the
// space, or its state has it and what it holds is not known until it opens it.
constexpr std::string_view space_not_open = "space_not_open";
constexpr std::string_view space_held_not_open = "space_held_not_open";

// Whether a peer refused a message as of a type nothing on it handles: Dannan's own answer for a type
// no hosted system bound. Told by the status, whose code and text are Dannan's to word.
bool unhandled_there(const dannan::net::Refusal& refusal) { return refusal.status == 501; }

// A merge that cannot be made with what this node can reach now.
struct MergeUnavailable : std::runtime_error {
  using std::runtime_error::runtime_error;
};

uint64_t microseconds_since(const dannan::contract::TimeSource& time, dannan::contract::TimePoint from) {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(time.now() - from).count());
}

std::string default_advert(std::string_view what, const SpaceId& space) {
  return "dagda/heads/" + std::string(what) + "/" + dannan::encoding::hex(space.bytes);
}

Exchange::Services resolved(Exchange::Services services) {
  if (services.generation_advert.empty()) services.generation_advert = default_advert("generation", services.space);
  if (services.write_copies_advert.empty()) services.write_copies_advert = default_advert("write-copies", services.space);
  return services;
}

// Ends a call that moves no byte of its reply for `stall`, read on `time` (Macha's write stall).
// One TimeWait at a time, armed for the moment the call would have been idle that long; bytes having
// moved meanwhile, it is armed again for the rest. A route that cannot say how idle its call is is
// judged by how long the call has taken.
class StallWatch : public std::enable_shared_from_this<StallWatch> {
 public:
  // Stops the watch however the wait for the call ends, a throw included.
  struct Ending {
    StallWatch& watch;
    ~Ending() { watch.stop(); }
  };

  StallWatch(std::shared_ptr<contract::CallWait> wait, std::shared_ptr<dannan::net::CallHandle> call, const dannan::contract::TimeSource& time,
             boost::asio::any_io_executor executor, std::chrono::milliseconds stall)
      : _given(std::move(wait)), _call(std::move(call)), _time(time), _executor(std::move(executor)), _stall(stall), _started(time.now()) {}

  void arm(dannan::contract::TimePoint at) {
    Lock lock(_mutex);
    if (_stopped) return;
    _wait = dannan::contract::TimeWait::start(_executor, _time, at, [self = shared_from_this()] { self->check(); });
  }
  void stop() {
    std::shared_ptr<dannan::contract::TimeWait> wait;
    {
      Lock lock(_mutex);
      _stopped = true;
      wait = std::move(_wait);
    }
    if (wait) wait->cancel();
  }
  bool fired() const { return _fired.load(std::memory_order_acquire); }

 private:
  void check() {
    if (_given->given()) return;
    auto quiet = _call->idle_for();
    if (quiet == std::chrono::milliseconds::max()) quiet = std::chrono::duration_cast<std::chrono::milliseconds>(_time.now() - _started);
    if (quiet < _stall) return arm(_time.now() + (_stall - quiet));
    _fired.store(true, std::memory_order_release);
    // Given here as well as cancelled: a simulated route's cancel is told only when its world steps.
    _given->give(dannan::net::CallOutcome{std::nullopt, "peer made no progress on a commit call", {}});
    _call->cancel();
  }

  const std::shared_ptr<contract::CallWait> _given;
  const std::shared_ptr<dannan::net::CallHandle> _call;
  const dannan::contract::TimeSource& _time;
  const boost::asio::any_io_executor _executor;
  const std::chrono::milliseconds _stall;
  const dannan::contract::TimePoint _started;
  std::atomic_bool _fired{false};
  dannan::contract::Mutex _mutex;
  bool _stopped DANNAN_GUARDED_BY(_mutex) = false;
  std::shared_ptr<dannan::contract::TimeWait> _wait DANNAN_GUARDED_BY(_mutex);
};

}  // namespace

std::vector<NodeRecord> order_commit_replicas(std::vector<NodeRecord> replicas, const NodeId& local,
                                              const std::function<std::optional<std::chrono::milliseconds>(const NodeId&)>& latency) {
  const auto rank = [&](const NodeRecord& node) -> std::pair<int, int64_t> {
    if (node.id == local) return {0, 0};
    const auto measured = latency ? latency(node.id) : std::nullopt;
    if (measured) return {1, measured->count()};
    return {2, 0};
  };
  std::stable_sort(replicas.begin(), replicas.end(), [&](const NodeRecord& a, const NodeRecord& b) { return rank(a) < rank(b); });
  return replicas;
}

const char* availability_name(Availability availability) noexcept {
  switch (availability) {
    case Availability::unavailable:
      return "unavailable";
    case Availability::read_only:
      return "read-only";
    case Availability::writable:
      return "writable";
  }
  return "unavailable";
}

Exchange::Exchange(Services services)
    : _services(resolved(std::move(services))),
      _options(_services.options),
      _context(_services.context),
      _time(_services.time ? *_services.time : _context.time().source()),
      _logger(_context.logger("dagda.heads")) {}

Exchange::~Exchange() { stop(); }

dannan::sched::RetryPolicy Exchange::retry_policy() const noexcept {
  // Never parked: repair is retried for as long as there is demand.
  return dannan::sched::RetryPolicy::unbounded(_options.retry_backoff, _options.retry_backoff_most);
}

std::chrono::milliseconds Exchange::waited_backoff() const noexcept { return std::max(_retry.current_backoff(), _options.retry_backoff); }

void Exchange::attach(Space& space) {
  _space = &space;
  // Events before this are not replayed; one run validates the state they left.
  _absorbed_metadata = _context.events().count(_services.metadata_event);
  _absorbed_topology = _context.events().count(dannan::status::NodeEvents::membership);
  _last_remote_epoch = remote_epoch();
  _last_local_generation = space.replica().committed_generation();
  _demand.request(known_generation());
  auto& nodes = _context.nodes();
  advertise_generation(space.replica().generation());
  try {
    nodes.advertise(_services.write_copies_advert, dannan::membership::u64_advert(_options.write_copies));
  } catch (const std::invalid_argument& error) {
    // Dannan's cap on a node's adverts: peers take this node's copies as the default.
    advert_refused("write copies advert", error.what());
  }
  _roster_hold = std::make_shared<RosterHold>();
  {
    Lock lock(_roster_hold->mutex);
    _roster_hold->exchange = this;
  }
  _caught_up = std::make_unique<CaughtUpTracker>(CaughtUpTracker::Services{
      .context = _context,
      .space = space,
      .time = _time,
      .ask =
          [this](const NodeRecord& peer, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, std::function<void(CallOutcome)> done) {
            return _context.routes().call(peer, _options.types.get_heads, addressed({}), FrameType::control, deadline, std::move(executor), std::move(done),
                                          {});
          },
      .heads_of =
          [heads_reply = _options.types.heads_reply.type()](const Message& reply) {
            if (reply.type != heads_reply) throw std::runtime_error("not a heads reply");
            return decode_acceptance_set(reply.payload);
          },
      .not_open =
          [](const Message& reply) {
            const auto refusal = dannan::net::refusal_of(reply);
            return refusal && refusal->code == space_not_open;
          },
      .unhandled =
          [](const Message& reply) {
            const auto refusal = dannan::net::refusal_of(reply);
            return refusal && unhandled_there(*refusal);
          },
      .generation_advert = _services.generation_advert,
      .behind = [this](const Acceptance& head) { note_behind(head); },
      .noticed = {},
      .call_deadline = _options.caught_up_call,
      .min_interval = _options.caught_up_min_interval,
      .retry_first = std::chrono::milliseconds(1000),
      .retry_most = std::chrono::milliseconds(30000),
  });
  _roster_watch = nodes.watch(boost::asio::make_strand(_context.time().executor()), [hold = _roster_hold](dannan::RosterChange change) {
    Lock lock(hold->mutex);
    if (hold->exchange) hold->exchange->observe_roster(change);
  });
  // The generation is advertised when it moves, and at no other time: an acceptance advertises it
  // (accepted()), and so does any other move of the committed head (an import that prunes one),
  // which the space's own watch tells. Dannan's gossip carries the advert; nothing re-sends it.
  _moved_watch = space.watch(_context.time().executor(), [hold = _roster_hold](HeadMoved) {
    Lock lock(hold->mutex);
    if (hold->exchange) hold->exchange->advertise_generation(hold->exchange->_space->replica().generation());
  });
  _replicator =
      std::jthread([this](std::stop_token stop) { _context.threads().loop("dagda.heads.replicator", stop, [this, stop] { replication_loop(stop); }); });
  _claimer = std::jthread([this](std::stop_token stop) { _context.threads().loop("dagda.heads.claimer", stop, [this, stop] { claims_loop(stop); }); });
}

void Exchange::keep_holders_table() {
  // The notice is nothing: the watch only keeps the table, which held_by_all() reads. stop()
  // withdraws it with the tracker's other watches.
  if (_caught_up) (void)_caught_up->watch(_context.time().executor(), [](CaughtUpReport) {});
  _holders_kept.store(true, std::memory_order_release);
}

CaughtUpTracker::Holding Exchange::sweep_holding() { return _caught_up ? _caught_up->holding() : CaughtUpTracker::Holding{}; }

std::optional<HeadClock> Exchange::held_by_all() { return _caught_up ? _caught_up->held_by_all() : std::nullopt; }

void Exchange::begin_stop() noexcept {
  _stopping.store(true, std::memory_order_release);
  _calls.stop();
}

void Exchange::stop() {
  _stopping.store(true, std::memory_order_release);
  if (_caught_up) _caught_up->stop();
  {
    Lock lock(_catch_up_mutex);
    if (_catch_up_wait) _catch_up_wait->cancel();
    _catch_up_wait.reset();
  }
  // Every call waited on is answered at once, as stopping: its waiter wakes on that.
  _calls.stop();
  if (_roster_hold) {
    _context.nodes().unwatch(_roster_watch);
    if (_space) _space->unwatch(_moved_watch);
    {
      Lock lock(_roster_hold->mutex);
      _roster_hold->exchange = nullptr;
    }
    _roster_hold.reset();
  }
  _replicator.request_stop();
  _claimer.request_stop();
  {
    Lock lock(_owed_mutex);
  }
  _owed_changed.notify_all();
  if (_replicator.joinable()) _replicator.join();
  if (_claimer.joinable()) _claimer.join();
}

NodeId Exchange::self() const { return _context.identity().id(); }

Bytes Exchange::addressed(Bytes payload) const {
  return message::with_space(std::move(payload), _services.unaddressed ? std::nullopt : std::optional<SpaceId>(_services.space));
}

// ---- Calls ------------------------------------------------------------------

Exchange::PendingCall Exchange::start_call(const Peer& owner, message::MessageType type, Bytes payload, FrameType frame, std::chrono::milliseconds deadline,
                                           dannan::net::CallWatch watch, std::shared_ptr<contract::CallArrivals> arrivals) {
  if (_stopping.load(std::memory_order_acquire)) throw std::runtime_error("node is stopping; outbound calls are unavailable");
  if (current_offer) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(current_offer->deadline - _time.now());
    if (left <= std::chrono::milliseconds::zero()) throw std::runtime_error("the majority offer's bound has passed");
    deadline = std::min(deadline, left);
  }
  PendingCall pending;
  pending.wait = std::make_shared<contract::CallWait>(std::move(arrivals));
  pending.handle = _context.routes().call(
      owner, type, std::move(payload), frame, deadline, _context.time().executor(),
      [wait = pending.wait](CallOutcome result) { wait->give(std::move(result)); }, watch);
  _calls.add(pending.handle, pending.wait);
  if (current_offer) current_offer->calls->add(pending.handle, pending.wait);
  return pending;
}

CallOutcome Exchange::wait_call(PendingCall& pending) {
  // Given by the call's completion, by its deadline, or by a stop at once: the wait polls nothing.
  auto outcome = pending.wait->wait();
  _calls.remove(pending.wait);
  if (current_offer) current_offer->calls->remove(pending.wait);
  if (!outcome.reply && _stopping.load(std::memory_order_acquire)) throw std::runtime_error(_calls.stopping());
  return outcome;
}

CallOutcome Exchange::call(const Peer& owner, message::MessageType type, Bytes payload, FrameType frame) {
  // Waited on here, as Macha's port waits on a synchronous call: its window too.
  auto pending = start_call(owner, type, std::move(payload), frame, _options.call_deadline, dannan::net::CallWatch{_options.call_no_progress, std::nullopt});
  return wait_call(pending);
}

Message Exchange::reply_of(CallOutcome outcome) const {
  if (!outcome.reply) throw std::runtime_error(outcome.failure.empty() ? std::string("no reply") : outcome.failure);
  return std::move(*outcome.reply);
}

void Exchange::note_refusal(const Peer& owner, const Message& reply) {
  const auto refusal = dannan::net::refusal_of(reply);
  if (!refusal) return;
  const auto why = std::to_string(refusal->status) + " " + refusal->code + ": " + refusal->message;
  _logger.debug("metadata refused by peer=" + owner.host + " " + why);
  Lock lock(_refusals_mutex);
  _refusals[owner.id] = why;
  // Neither can be offered a head: a round goes on without it.
  if (refusal->code == space_not_open || refusal->code == space_held_not_open)
    _without_space.insert(owner.id);
  else
    _without_space.erase(owner.id);
}

bool Exchange::without_space(const NodeId& peer) const {
  Lock lock(_refusals_mutex);
  return _without_space.contains(peer);
}

bool Exchange::forget_without_space(const NodeId& peer) {
  Lock lock(_refusals_mutex);
  return _without_space.erase(peer) > 0;
}

bool Exchange::bool_of(const Peer& owner, const Message& reply) {
  if (reply.type != store::message::bool_reply) {
    note_refusal(owner, reply);
    return false;
  }
  (void)forget_without_space(owner.id);
  return store::message::decode_bool(reply.payload);
}

std::vector<PeerRefusal> Exchange::refusals() const {
  Lock lock(_refusals_mutex);
  std::vector<PeerRefusal> out;
  for (const auto& [peer, why] : _refusals) out.push_back({peer, why});
  return out;
}

bool Exchange::stalled(const NodeId& peer) const {
  Lock lock(_stalled_mutex);
  const auto found = _stalled_until.find(peer);
  if (found == _stalled_until.end()) return false;
  if (_time.now() < found->second) return true;
  _stalled_until.erase(found);
  return false;
}

bool Exchange::stalled_since(const NodeId& peer, dannan::contract::TimePoint since) const {
  Lock lock(_stalled_mutex);
  const auto found = _stalled_until.find(peer);
  return found != _stalled_until.end() && found->second >= since + _options.dead_after;
}

bool Exchange::set_aside(const NodeId& peer) const {
  // A majority offer asks every active peer, marked or not: the offers run at once, each within
  // majority_offer_call, so a peer still stalled costs that bound at most, and one back from a cut
  // too short for the roster to drop it makes the majority again (0.6.0's hosted CI).
  return !current_offer && stalled(peer);
}

Message Exchange::commit_call(const Peer& owner, message::MessageType type, Bytes payload, FrameType frame) {
  if (set_aside(owner.id)) throw std::runtime_error("peer stalled on an earlier commit call");
  auto pending = start_call(owner, type, std::move(payload), frame, _options.call_deadline);
  // One wait on the space's clock, at the moment the call would have been idle for write_stall,
  // armed again only when bytes moved meanwhile: nothing polls, and a stepped clock decides it.
  const auto watch = std::make_shared<StallWatch>(pending.wait, pending.handle, _time, _context.time().executor(), _options.write_stall);
  watch->arm(_time.now() + _options.write_stall);
  const StallWatch::Ending ending{*watch};
  auto outcome = wait_call(pending);
  if (watch->fired()) {
    {
      Lock lock(_stalled_mutex);
      _stalled_until[owner.id] = _time.now() + _options.dead_after;
    }
    _logger.warn("metadata commit call stalled peer=" + owner.host + " no_progress_ms=" + std::to_string(_options.write_stall.count()) +
                 "; not asked again for " + std::to_string(_options.dead_after.count()) + " ms");
    throw std::runtime_error("peer made no progress on a commit call");
  }
  return reply_of(std::move(outcome));
}

// ---- History ----------------------------------------------------------------

std::vector<Exchange::Peer> Exchange::history_holders(const std::vector<Peer>& sources, const Hash256& hash, FrameType frame, std::chrono::milliseconds bound,
                                                      PeersPassedOver& missed) {
  std::vector<std::pair<Peer, PendingCall>> asked;
  for (const auto& owner : sources) {
    if (owner.id == self()) continue;
    try {
      asked.emplace_back(owner, start_call(owner, _options.types.get_history_entry, addressed(message::encode_hash(hash)), frame, bound));
    } catch (const MaintenanceStopping&) {
      throw;
    } catch (const std::exception& error) {
      _logger.debug("metadata history holder " + owner.host + ": " + error.what());
    }
  }
  std::vector<Peer> holders;
  for (auto& [owner, pending] : asked) {
    try {
      auto outcome = wait_call(pending);
      if (!outcome.reply) missed.insert(owner.id);
      if (reply_of(std::move(outcome)).type == _options.types.history_entry_reply) holders.push_back(owner);
    } catch (const MaintenanceStopping&) {
      throw;
    } catch (const std::exception& error) {
      _logger.debug("metadata history holder " + owner.host + ": " + error.what());
    }
  }
  return holders;
}

bool Exchange::import_history_from_peer(const Peer& owner, const Hash256& target, FrameType frame, const TreePause& pause,
                                        std::optional<std::chrono::milliseconds> bound, ReadBound* read) {
  auto& local = _space->replica();
  if (local.history_contains(target)) {
    // A peer's full checkpoint may lack an older part of its ancestry, so a hole below a
    // continuous suffix can make a real ancestor look rootless. Heal only while the
    // accepted heads lack a common ancestor, and stop once it is provable. Traverses the
    // resident link index, not payloads.
    const auto remains_rootless = [&] {
      const auto certificates = local.accepted_head_certificates();
      for (size_t left = 0; left < certificates.size(); ++left)
        for (size_t right = left + 1; right < certificates.size(); ++right)
          if (!local.history_common_ancestor(certificates[left].hash, certificates[right].hash)) return true;
      return false;
    };
    if (remains_rootless() && owner.id != self()) {
      std::vector<Hash256> pending{target};
      std::set<Hash256> inspected;
      while (!pending.empty()) {
        if (pause) pause();
        const auto hash = pending.back();
        pending.pop_back();
        if (!inspected.insert(hash).second) continue;
        const auto entry = local.history_links(hash);
        if (!entry) continue;
        std::vector<Hash256> parents = entry->merge_parents;
        if (entry->previous != Hash256{}) parents.push_back(entry->previous);
        for (const auto& parent : parents) {
          if (!local.history_contains(parent)) {
            (void)import_history_from_peer(owner, parent, frame, pause, bound, read);
            if (!remains_rootless()) return true;
          }
          if (local.history_contains(parent)) pending.push_back(parent);
        }
      }
    }
    return true;
  }
  if (owner.id == self()) return false;

  struct Task {
    Hash256 hash{};
    bool required = false;
    bool loaded = false;
    HistoryEntry entry;
  };
  std::vector<Task> stack;
  std::set<Hash256> active;
  stack.push_back({target, true, false, {}});
  active.insert(target);

  while (!stack.empty()) {
    if (pause) pause();
    auto& task = stack.back();
    if (local.history_contains(task.hash)) {
      active.erase(task.hash);
      stack.pop_back();
      continue;
    }
    if (!task.loaded) {
      // Past the read's time point nothing more is asked: what was not had is not had.
      std::optional<std::chrono::milliseconds> each = bound;
      if (read) {
        const auto left = survey_bound(read);
        if (left == std::chrono::milliseconds::zero()) return false;
        each = std::min(bound.value_or(left), left);
      }
      try {
        const auto payload = addressed(message::encode_hash(task.hash));
        CallOutcome outcome;
        if (each) {
          auto pending = start_call(owner, _options.types.get_history_entry, payload, frame, *each);
          outcome = wait_call(pending);
        } else {
          outcome = call(owner, _options.types.get_history_entry, payload, frame);
        }
        auto reply = reply_of(std::move(outcome));
        if (reply.type != _options.types.history_entry_reply) throw std::runtime_error("metadata history entry unavailable");
        task.entry = decode_history_entry(reply.payload);
        if (task.entry.hash != task.hash) throw std::runtime_error("metadata history reply identity mismatch");
        task.loaded = true;
      } catch (const MaintenanceStopping&) {
        throw;
      } catch (const std::exception&) {
        const bool required = task.required;
        active.erase(task.hash);
        stack.pop_back();
        if (required) return false;
        continue;
      }

      // A whole body is self-contained: its links are ancestry, not what the transfer
      // needs, and following them would copy unrelated retained history. A delta needs
      // its primary, so follow that chain to the nearest whole body.
      const auto dependencies = materialization_dependencies(task.entry);
      bool pushed = false;
      for (auto it = dependencies.rbegin(); it != dependencies.rend(); ++it) {
        if (local.history_contains(*it)) continue;
        if (!active.insert(*it).second) return false;
        // `task` is not touched past this point: the stack may move it.
        stack.push_back({*it, true, false, {}});
        pushed = true;
      }
      if (pushed) continue;
    }

    auto& ready = stack.back();
    const bool required = ready.required;
    const auto hash = ready.hash;
    const auto entry = ready.entry;
    active.erase(hash);
    stack.pop_back();
    if (!local.import_history(entry) && required) return false;
  }
  return local.history_contains(target);
}

size_t Exchange::repair_unreconstructable_heads(FrameType frame, const TreePause& pause) {
  auto& local = _space->replica();
  auto broken = local.unreconstructable_heads();
  if (broken.empty()) return 0;
  if (broken.size() > _options.repair_heads_per_pass) broken.resize(_options.repair_heads_per_pass);
  std::vector<Peer> peers;
  for (auto& peer : _context.nodes().active())
    if (peer.id != self()) peers.push_back(std::move(peer));
  if (peers.empty()) {
    _logger.debug("metadata head repair: " + std::to_string(broken.size()) + " unreconstructable head(s) flagged but no peer is reachable");
    return 0;
  }

  size_t repaired = 0;
  for (const auto& hash : broken) {
    bool done = false;
    for (const auto& owner : peers) {
      if (pause) pause();
      try {
        auto reply = reply_of(call(owner, _options.types.get_history_record, addressed(message::encode_hash(hash)), frame));
        if (reply.type != _options.types.history_entry_reply) {
          _logger.debug("metadata head repair: " + owner.host + " cannot serve hash=" + dannan::encoding::hex(hash.bytes));
          continue;
        }
        const auto entry = decode_history_entry(reply.payload);
        if (entry.hash != hash || entry.body != HistoryEntry::Body::full) {
          _logger.warn("metadata head repair: " + owner.host + " returned a mismatched record for hash=" + dannan::encoding::hex(hash.bytes));
          continue;
        }
        if (!local.reanchor_history(entry)) {
          _logger.warn("metadata head repair: record from " + owner.host + " rejected locally hash=" + dannan::encoding::hex(hash.bytes));
          continue;
        }
        _logger.info("metadata accepted head repaired from peer " + owner.host + " hash=" + dannan::encoding::hex(hash.bytes) +
                     " generation=" + std::to_string(entry.generation));
        done = true;
        break;
      } catch (const MaintenanceStopping&) {
        throw;
      } catch (const std::exception& error) {
        _logger.debug("metadata head repair: " + owner.host + ": " + error.what());
      }
    }
    if (done) ++repaired;
  }
  return repaired;
}

std::optional<Record> Exchange::fetch_record(const Hash256& hash, FrameType frame, const TreePause& pause) {
  const auto passed_over = [&](const Peer& owner, const std::exception& error) { _logger.debug("metadata record from " + owner.host + ": " + error.what()); };
  std::vector<std::pair<Peer, PendingCall>> asked;
  for (const auto& owner : _context.nodes().active()) {
    if (owner.id == self()) continue;
    try {
      asked.emplace_back(owner, start_call(owner, _options.types.has_history_entry, addressed(message::encode_hash(hash)), frame, _options.survey_call));
    } catch (const std::exception& error) {
      passed_over(owner, error);
    }
  }
  std::vector<Peer> holders;
  for (auto& [owner, pending] : asked) {
    try {
      const auto reply = reply_of(wait_call(pending));
      if (reply.type == store::message::bool_reply && store::message::decode_bool(reply.payload)) holders.push_back(owner);
    } catch (const std::exception& error) {
      passed_over(owner, error);
    }
  }
  const auto by = _time.now() + _options.survey_call;
  for (const auto& owner : holders) {
    if (pause) pause();
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(by - _time.now());
    if (left <= std::chrono::milliseconds::zero()) break;
    try {
      auto pending = start_call(owner, _options.types.get_history_record, addressed(message::encode_hash(hash)), frame, left);
      const auto reply = reply_of(wait_call(pending));
      if (reply.type != _options.types.history_entry_reply) continue;
      auto entry = decode_history_entry(reply.payload);
      Record record{entry.generation, entry.previous, entry.hash, std::move(entry.payload)};
      if (entry.body == HistoryEntry::Body::full && record.hash == hash && valid_record(record)) return record;
      _logger.warn("metadata record: " + owner.host + " returned another than the one asked for, hash=" + dannan::encoding::hex(hash.bytes));
    } catch (const std::exception& error) {
      passed_over(owner, error);
    }
  }
  return std::nullopt;
}

std::vector<message::AuthorsReply> Exchange::peer_authors(FrameType frame, const TreePause& pause) {
  const auto passed_over = [&](const Peer& peer, const std::exception& error) { _logger.debug("authors from " + peer.host + ": " + error.what()); };
  if (pause) pause();
  std::vector<std::pair<Peer, PendingCall>> asked;
  for (const auto& peer : _context.nodes().active()) {
    if (peer.id == self()) continue;
    try {
      asked.emplace_back(peer, start_call(peer, _options.types.get_authors, addressed({}), frame, _options.survey_call));
    } catch (const std::exception& error) {
      passed_over(peer, error);
    }
  }
  std::vector<message::AuthorsReply> answers;
  for (auto& [peer, pending] : asked) {
    try {
      const auto reply = reply_of(wait_call(pending));
      if (reply.type == _options.types.authors_reply) answers.push_back(message::decode_authors(reply.payload));
    } catch (const std::exception& error) {
      passed_over(peer, error);
    }
  }
  return answers;
}

namespace {
void raise_clock(HeadClock& to, const HeadClock& from) {
  for (const auto& [author, number] : from) {
    auto& at = to[author];
    at = std::max(at, number);
  }
}
}  // namespace

message::AuthorsReply Exchange::authors_answer() const {
  auto& replica = _space->replica();
  message::AuthorsReply out;
  out.authors = replica.own_authors();
  // The numbers first: a commit that closes one after this is in the heads and not in the numbers, never the reverse.
  // Heads known to be lost may be what closed one, so none is told until they are recovered.
  if (!replica.recovery_required()) {
    out.closed_puts = replica.own_closed_puts();
    // And what it knows of others: an author that has left answers nobody.
    if (const auto facts = replica.facts()) raise_clock(out.closed_puts, facts->closed);
  }
  enter_stage("authors-closed-read");
  for (const auto& head : certificates()) out.heads.push_back({head.generation, head.hash});
  return out;
}

std::optional<std::vector<Record>> Exchange::every_head_usable() const {
  auto usable = _space->usable_heads();
  const bool all = std::ranges::all_of(
      certificates(), [&](const auto& accepted) { return std::ranges::any_of(usable, [&](const Record& head) { return head.hash == accepted.hash; }); });
  if (!all || usable.empty()) return std::nullopt;
  return usable;
}

HeadClock Exchange::closed_puts(const HeadClock& wanted, FrameType frame, const TreePause& pause) {
  auto& replica = _space->replica();
  HeadClock out;
  const auto raise = [&](const HeadClock& closed) {
    for (const auto& [author, _] : wanted) {
      const auto found = closed.find(author);
      if (found == closed.end()) continue;
      auto& number = out[author];
      number = std::max(number, found->second);
    }
  };
  replica.trim_facts(wanted);
  if (wanted.empty() || replica.recovery_required()) return {};
  const auto raise_known = [&] {
    raise(replica.own_closed_puts());
    if (const auto facts = replica.facts()) raise(facts->closed);
  };
  // The numbers before the heads, as authors_answer.
  raise_known();
  if (!every_head_usable()) return {};
  const auto covered = [&] {
    return std::ranges::all_of(wanted, [&](const auto& item) {
      const auto found = out.find(item.first);
      return found != out.end() && found->second >= item.second;
    });
  };
  if (covered()) return out;

  const auto answers = peer_authors(frame, pause);
  // Judged by the heads as they are now: one that came meanwhile may be what an answer waits for.
  for (const auto& answer : answers) (void)replica.learn_closed(answer.closed_puts, answer.heads);
  raise_known();
  if (!every_head_usable()) return {};
  return out;
}

bool Exchange::push_history_to_peer(const Peer& owner, const Hash256& target, FrameType frame, const TreePause& pause) {
  auto& local = _space->replica();
  if (owner.id == self()) return local.history_contains(target);
  if (!local.history_contains(target) || set_aside(owner.id)) return false;

  // What the peer holds, each ask within survey_call: a peer that does not answer one, as one cut
  // off by a split does not, ends the push and is set aside as a stalled commit call's peer is, so
  // maintenance holds the space's mutation lock that long once rather than the call deadline
  // (the maintainer, 2026-12-02).
  std::map<Hash256, bool> remote_presence;
  bool unreachable = false;
  const auto set_aside_unanswered = [&](std::string_view asked) {
    unreachable = true;
    {
      Lock lock(_stalled_mutex);
      _stalled_until[owner.id] = _time.now() + _options.dead_after;
    }
    _logger.warn("metadata history push: peer=" + owner.host + " did not answer " + std::string(asked) + " within " +
                 std::to_string(_options.survey_call.count()) + " ms; not asked again for " + std::to_string(_options.dead_after.count()) + " ms");
  };
  const auto remote_has = [&](const Hash256& hash) {
    if (unreachable) return false;
    if (const auto found = remote_presence.find(hash); found != remote_presence.end()) return found->second;
    bool present = false;
    try {
      auto pending = start_call(owner, _options.types.has_history_entry, addressed(message::encode_hash(hash)), frame, _options.survey_call);
      auto outcome = wait_call(pending);
      if (!outcome.reply) {
        set_aside_unanswered("an ask");
        return false;
      }
      present = bool_of(owner, *outcome.reply);
      // Nothing is pushed to a peer that keeps none of the space.
      if (without_space(owner.id)) unreachable = true;
    } catch (const MaintenanceStopping&) {
      throw;
    } catch (const std::exception&) {
    }
    remote_presence.emplace(hash, present);
    return present;
  };

  struct Task {
    Hash256 hash{};
    bool required = false;
    bool expanded = false;
    HistoryEntry entry;
  };
  std::vector<Task> stack;
  std::set<Hash256> active;
  std::set<Hash256> planned;
  std::vector<std::pair<HistoryEntry, bool>> transfer;
  stack.push_back({target, true, false, {}});
  active.insert(target);

  while (!stack.empty()) {
    if (pause) pause();
    if (unreachable) return false;
    const auto hash_now = stack.back().hash;
    if (planned.contains(hash_now) || remote_has(hash_now)) {
      active.erase(hash_now);
      stack.pop_back();
      continue;
    }
    if (!stack.back().expanded) {
      const auto entry = local.history_entry(hash_now);
      if (!entry) {
        const bool required = stack.back().required;
        active.erase(hash_now);
        stack.pop_back();
        if (required) return false;
        continue;
      }
      stack.back().entry = *entry;
      stack.back().expanded = true;
      // As on the pull side: only a delta's primary is required; following optional links
      // would exchange entire retained histories.
      const auto dependencies = materialization_dependencies(*entry);
      bool pushed = false;
      for (auto it = dependencies.rbegin(); it != dependencies.rend(); ++it) {
        if (planned.contains(*it) || remote_has(*it)) continue;
        if (!active.insert(*it).second) return false;
        stack.push_back({*it, true, false, {}});
        pushed = true;
      }
      if (pushed) continue;
    }
    auto& task = stack.back();
    const bool required = task.required;
    transfer.emplace_back(std::move(task.entry), required);
    planned.insert(hash_now);
    active.erase(hash_now);
    stack.pop_back();
  }
  if (unreachable) return false;

  struct PendingTransfer {
    bool required = false;
    PendingCall call;
  };
  std::deque<PendingTransfer> pending;
  _history_transfers.fetch_add(1, std::memory_order_relaxed);

  // Each entry is sent within the call deadline, and ends sooner when it moves no byte for
  // survey_call: a large entry still moving goes on, and a peer that answers nothing, as one cut
  // off mid-push does not, ends the push and is set aside as above (found by SimStore's cut case,
  // 2026-12-03: such a push held maintenance, and the space's mutation lock, the 5 minute deadline).
  const auto finish_oldest = [&] {
    auto item = std::move(pending.front());
    pending.pop_front();
    try {
      auto outcome = wait_call(item.call);
      if (!outcome.reply) {
        set_aside_unanswered("an entry");
        return false;
      }
      return bool_of(owner, *outcome.reply) || !item.required;
    } catch (const MaintenanceStopping&) {
      throw;
    } catch (const std::exception&) {
      return !item.required;
    }
  };
  const auto note_depth = [&] {
    auto peak = _history_peak_in_flight.load(std::memory_order_relaxed);
    while (peak < pending.size() && !_history_peak_in_flight.compare_exchange_weak(peak, pending.size(), std::memory_order_relaxed)) {
    }
  };

  for (auto& [entry, required] : transfer) {
    if (pause) pause();
    try {
      pending.push_back({required, start_call(owner, _options.types.put_history_entry, addressed(encode_history_entry(entry)), frame, _options.call_deadline,
                                              dannan::net::CallWatch{_options.survey_call, std::nullopt})});
      _history_entries_submitted.fetch_add(1, std::memory_order_relaxed);
      note_depth();
    } catch (const MaintenanceStopping&) {
      throw;
    } catch (const std::exception&) {
      if (required) return false;
    }
    if (pending.size() == transfer_window && !finish_oldest()) return false;
  }
  while (!pending.empty())
    if (!finish_oldest()) return false;
  return true;
}

HistoryEntry Exchange::commit_history_entry(const Record& record, std::span<const uint8_t> delta) const {
  if (!valid_record(record)) throw std::runtime_error("cannot publish invalid metadata commit");
  HistoryEntry entry;
  entry.generation = record.generation;
  entry.previous = record.previous;
  entry.hash = record.hash;
  entry.previous_known = record.generation > 1 && record.previous != Hash256{};
  entry.merge_parents = _space->codec()->head_fields(_space->codec()->decode_full(record.payload)).merge_parents;
  if (!delta.empty()) {
    entry.body = HistoryEntry::Body::delta;
    entry.payload.assign(delta.begin(), delta.end());
  } else {
    entry.body = HistoryEntry::Body::full;
    entry.payload.assign(record.payload.begin(), record.payload.end());
  }
  return entry;
}

std::vector<Hash256> Exchange::record_parents(const Record& record) const {
  if (!valid_record(record)) throw DecodeError("invalid metadata record");
  std::vector<Hash256> parents;
  if (record.generation > 1 && record.previous != Hash256{}) parents.push_back(record.previous);
  for (const auto& parent : _space->codec()->head_fields(_space->codec()->decode_full(record.payload)).merge_parents) {
    if (parent == Hash256{} || parent == record.hash) throw DecodeError("bad metadata merge parent");
    if (std::find(parents.begin(), parents.end(), parent) == parents.end()) parents.push_back(parent);
  }
  return parents;
}

HeadClock Exchange::closed_beside(const Record& record) const {
  auto& replica = _space->replica();
  const auto facts = replica.facts();
  if (!facts) return {};
  auto behind = record_parents(record);
  behind.push_back(record.hash);
  const bool beside = std::ranges::all_of(facts->beside, [&](const HeadIdentity& head) {
    return std::ranges::any_of(behind, [&](const Hash256& at) { return at == head.hash || replica.history_is_ancestor(head.hash, at); });
  });
  return beside ? facts->closed : HeadClock{};
}

bool Exchange::store_commit_on(const Peer& owner, const HistoryEntry& compact, const Record& record, FrameType frame, const TreePause& pause) {
  if (owner.id == self()) {
    auto& local = _space->replica();
    if (compact.body != HistoryEntry::Body::delta) return local.store_commit(record);
    if (local.store_commit(record, compact.payload)) return true;
    // The full record is in the proposal. A compact body can be rejected for a missing
    // parent or a delta that does not reconstruct; fall back once, as a peer does.
    _logger.warn("local metadata delta rejected; retrying full record generation=" + std::to_string(record.generation));
    return local.store_commit(record);
  }
  try {
    const auto put = [&](const HistoryEntry& entry) {
      return bool_of(owner, commit_call(owner, _options.types.put_commit, addressed(encode_history_entry(entry)), frame));
    };
    if (put(compact)) return true;
    // A valid replica may not yet have the delta's parent. Supply it and retry the compact
    // body before a full fallback, so replica lag does not turn every reconciliation into
    // a full snapshot.
    if (compact.body == HistoryEntry::Body::delta) {
      if (push_history_to_peer(owner, compact.previous, frame, pause)) {
        if (put(compact)) return true;
      }
      return put(commit_history_entry(record));
    }
  } catch (const MaintenanceStopping&) {
    throw;
  } catch (const std::exception& error) {
    _logger.debug("metadata commit store " + owner.host + ": " + error.what());
  }
  return false;
}

bool Exchange::accept_commit_on(const Peer& owner, const Record& record, const Acceptance& acceptance, FrameType frame) {
  // The space detects and announces accepted-head changes for the local path; nothing
  // here announces again.
  if (owner.id == self()) return _space->accept(acceptance);
  try {
    // Every way a head reaches a peer ends here, so what is closed beside it goes with this.
    const auto payload = message::encode_accept({acceptance, closed_beside(record)});
    return bool_of(owner, commit_call(owner, _options.types.accept_commit, addressed(payload), frame));
  } catch (const MaintenanceStopping&) {
    throw;
  } catch (const std::exception& error) {
    _logger.debug("metadata acceptance " + owner.host + ": " + error.what());
    return false;
  }
}

PublishedCommit Exchange::publish_commit(const std::vector<Peer>& nodes, const Record& record, std::span<const uint8_t> delta, FrameType frame,
                                         const TreePause& pause) {
  // A commit is accepted once this node holds it. Further copies are sought from the
  // nodes present and owed to the rest; repair delivers them.
  const size_t sought = _options.write_copies;
  const auto compact = commit_history_entry(record, delta);
  PublishedCommit out;
  out.record = record;

  const auto me = self();
  auto& roster = _context.nodes();
  const auto ordered = order_commit_replicas(nodes, me, [&roster](const NodeId& peer) { return roster.latency(peer); });

  // Store on the nearest until enough hold it or none is left to ask. Receivers validate
  // and append to the DAG without comparing to their head. The local replica must hold it.
  std::vector<Peer> stored_on;
  for (const auto& owner : ordered) {
    if (store_commit_on(owner, compact, record, frame, pause)) stored_on.push_back(owner);
    if (stored_on.size() >= sought) break;
  }
  if (std::none_of(stored_on.begin(), stored_on.end(), [&](const Peer& owner) { return owner.id == me; }))
    throw std::runtime_error("local metadata commit store failed");

  // R5: `required` is how many held it. Never a condition.
  out.acceptance.generation = record.generation;
  out.acceptance.hash = record.hash;
  out.acceptance.required = static_cast<uint32_t>(stored_on.size());
  for (const auto& owner : stored_on) out.acceptance.replicas.push_back(owner.id);
  std::sort(out.acceptance.replicas.begin(), out.acceptance.replicas.end());
  out.acceptance.replicas.erase(std::unique(out.acceptance.replicas.begin(), out.acceptance.replicas.end()), out.acceptance.replicas.end());
  out.stored_on = out.acceptance.replicas;

  // Acceptance is evidence about completed stores, not a second consensus. Each holder
  // first receives the commit's parent history, to reconstruct the branch later.
  const auto parents = record_parents(record);
  // Local first: a peer must never hold an accepted commit its author lacks.
  std::stable_partition(stored_on.begin(), stored_on.end(), [&](const Peer& owner) { return owner.id == me; });
  bool local_accepted = false;
  for (const auto& owner : stored_on) {
    if (owner.id != me && !local_accepted) throw std::runtime_error("local metadata acceptance persistence failed");
    bool ancestry_ready = true;
    if (owner.id != me) {
      for (const auto& parent : parents) {
        if (!push_history_to_peer(owner, parent, frame, pause)) {
          ancestry_ready = false;
          break;
        }
      }
    }
    const bool accepted_here = ancestry_ready && accept_commit_on(owner, record, out.acceptance, frame);
    if (accepted_here) {
      out.accepted_on.push_back(owner.id);
      if (owner.id == me) local_accepted = true;
    }
  }
  if (!local_accepted) throw std::runtime_error("local metadata acceptance persistence failed");
  for (auto&& refusal : refusals())
    if (std::any_of(ordered.begin(), ordered.end(), [&](const Peer& owner) { return owner.id == refusal.peer; })) out.refused.push_back(std::move(refusal));
  return out;
}

PublishedCommit Exchange::publish_to_active(const Record& record) { return publish_commit(_context.nodes().active(), record, {}, FrameType::control); }

std::set<NodeId> Exchange::majority_nodes() const {
  auto out = _context.nodes().members();
  if (out.empty()) out.insert(self());
  return out;
}

size_t Exchange::members() const { return majority_nodes().size(); }

MajorityOffer Exchange::confirm(const Record& record) {
  const auto active = _context.nodes().active();
  const auto counted = majority_nodes();
  const auto me = self();
  MajorityOffer out;
  out.members = counted.size();
  const size_t needed = out.needed();
  // What a shortfall names: every other member that did not say it holds the commit.
  const auto short_with = [&](const std::set<NodeId>& asked, const std::set<NodeId>& took) {
    for (const auto& member : counted)
      if (member != me && !took.contains(member)) (asked.contains(member) ? out.unconfirmed : out.not_offered).push_back(member);
  };
  const auto acceptance = _space->replica().acceptance(record.hash);
  // Not accepted here: nothing to offer, and this node is not yet one of its holders.
  if (!acceptance) {
    out.held = 0;
    short_with({}, {});
    return out;
  }
  if (needed <= 1) return out;

  // Every active peer that counts is offered it at once, each offer on a thread of its own and bounded by
  // majority_offer_call, and the first majority answers: a peer that takes an offer and never
  // answers it holds the commit that long at most, whichever peer it is (Ilmarinen's finding,
  // the maintainer's decision, 2026-12-02). The calls of the offers still running then are
  // ended, as a stop ends them, so their threads join at once.
  struct Tally {
    dannan::contract::Mutex mutex;
    std::condition_variable_any changed;
    std::set<NodeId> took DANNAN_GUARDED_BY(mutex);
    size_t finished DANNAN_GUARDED_BY(mutex) = 0;
    std::exception_ptr stopping DANNAN_GUARDED_BY(mutex);
  } tally;
  contract::InFlightCalls offer_calls{"the majority was made without this offer; its call was cancelled"};
  const OfferBound bound{_time.now() + _options.majority_offer_call, &offer_calls};
  std::set<NodeId> asked;
  std::vector<std::jthread> offers;
  offers.reserve(active.size());
  for (const auto& owner : active) {
    if (owner.id == me || !counted.contains(owner.id)) continue;
    asked.insert(owner.id);
    offers.emplace_back([this, owner, &record, &acceptance, &bound, &tally] {
      current_offer = &bound;
      bool took = false;
      std::exception_ptr stopping;
      try {
        took = replicate_accepted_head(owner, record, *acceptance, FrameType::control, [] {});
      } catch (const MaintenanceStopping&) {
        stopping = std::current_exception();
      } catch (const std::exception& error) {
        _logger.debug("metadata majority offer " + owner.host + " generation=" + std::to_string(record.generation) + ": " + error.what());
      }
      current_offer = nullptr;
      Lock lock(tally.mutex);
      if (took) tally.took.insert(owner.id);
      if (stopping && !tally.stopping) tally.stopping = stopping;
      ++tally.finished;
      tally.changed.notify_all();
    });
  }
  {
    Lock lock(tally.mutex);
    tally.changed.wait(lock.native(),
                       [&]() DANNAN_REQUIRES(tally.mutex) { return tally.took.size() + 1 >= needed || tally.finished == offers.size() || tally.stopping; });
  }
  offer_calls.stop();
  offers.clear();
  Lock lock(tally.mutex);
  if (tally.stopping) std::rethrow_exception(tally.stopping);
  out.held = 1 + tally.took.size();
  if (out.held < needed) short_with(asked, tally.took);
  return out;
}

std::vector<Acceptance> Exchange::certificates() const { return _space->replica().accepted_head_certificates(); }

Exchange::HeadSurvey Exchange::discover_accepted_heads(const std::vector<Peer>& nodes, FrameType frame, std::chrono::milliseconds bound,
                                                       PeersPassedOver& missed, std::set<NodeId>* heard) {
  HeadSurvey out;
  const auto found = [&](const Peer& owner, std::vector<Acceptance> heads) {
    for (auto& head : heads) out.emplace_back(owner, std::move(head));
  };
  const auto take = [&](const Peer& owner, CallOutcome outcome) {
    const auto reply = reply_of(std::move(outcome));
    if (reply.type == _options.types.heads_reply)
      found(owner, decode_acceptance_set(reply.payload));
    else if (!holds_none(owner, reply))
      return;
    if (heard) heard->insert(owner.id);
  };
  // Every peer asked at once, each given `bound`, so a peer cut off costs the survey that long at
  // most, and nothing once it has missed an ask.
  std::vector<std::pair<Peer, PendingCall>> asked;
  for (const auto& owner : nodes) {
    try {
      if (owner.id == self()) {
        found(owner, certificates());
      } else if (!missed.contains(owner.id)) {
        asked.emplace_back(owner, start_call(owner, _options.types.get_heads, addressed({}), frame, bound, {}));
      }
    } catch (const MaintenanceStopping&) {
      throw;
    } catch (const std::exception& error) {
      _logger.debug("metadata head survey " + owner.host + ": " + error.what());
    }
  }
  for (auto& [owner, pending] : asked) {
    try {
      auto outcome = wait_call(pending);
      if (!outcome.reply) missed.insert(owner.id);
      take(owner, std::move(outcome));
    } catch (const MaintenanceStopping&) {
      throw;
    } catch (const std::exception& error) {
      _logger.debug("metadata head survey " + owner.host + ": " + error.what());
    }
  }
  return out;
}

bool Exchange::holds_none(const Peer& owner, const Message& reply) const {
  const auto refusal = dannan::net::refusal_of(reply);
  if (!refusal) return false;
  // A build that reads the keep-both form says apart a space its state has; an older one says "not
  // open" of that too, which proves nothing.
  const auto forms = owner.advert_u64(forms_advert).value_or(0);
  if (refusal->code == space_not_open) return (forms & forms_keep_both) != 0;
  // Only a member that runs no Dagda, or says that its Dagda keeps no heads: one with heads off over
  // a state that has the space handles no message either.
  return unhandled_there(*refusal) && owner.incarnation != NodeId{} && (!store::shows_dagda(owner) || (forms & forms_no_heads));
}

bool Exchange::replicate_accepted_head(const Peer& owner, const Record& record, const Acceptance& acceptance, FrameType frame, const TreePause& pause) {
  if (owner.id == self()) {
    if (!_space->replica().store_commit(record)) return false;
    return _space->accept(acceptance);
  }
  if (!push_history_to_peer(owner, record.hash, frame, pause)) {
    if (without_space(owner.id)) return false;
    // Local history may be compactly rooted at this record; a full commit suffices for any
    // replica without earlier ancestry.
    if (!store_commit_on(owner, commit_history_entry(record), record, frame, pause)) return false;
  }
  return accept_commit_on(owner, record, acceptance, frame);
}

Record Exchange::read_group(const std::vector<Peer>& given, FrameType frame, const TreePause& pause, PeersPassedOver* round, ReadBound* read) {
  if (given.empty()) throw HeadsNotReady("metadata replicas unavailable");
  PeersPassedOver own;
  auto& missed = round ? *round : own;
  const auto bound = survey_bound(read);
  auto asked = given;
  if (bound == std::chrono::milliseconds::zero()) {
    // Past the time point only this node's own heads are surveyed; every peer is left.
    for (const auto& peer : given)
      if (peer.id != self() && !missed.contains(peer.id)) read->leave(peer.host, "not asked for its heads by the read's time point");
    std::erase_if(asked, [&](const Peer& peer) { return peer.id != self(); });
  }
  const auto before = missed;
  if (read) read->heard.clear();
  auto surveyed = discover_accepted_heads(asked, frame, bound, missed, read ? &read->heard : nullptr);
  // A peer that missed a survey the time point cut short is left by it; one that missed a whole
  // survey_call is cut off, as without a time point.
  if (read && bound < _options.survey_call)
    for (const auto& peer : asked)
      if (missed.contains(peer.id) && !before.contains(peer.id)) read->leave(peer.host, "no answer for its heads by the read's time point");
  // What follows asks only those that answered: a peer cut off is neither a witness nor a replica.
  auto nodes = asked;
  std::erase_if(nodes, [&](const Peer& peer) { return missed.contains(peer.id); });
  return settle_heads(nodes, std::move(surveyed), frame, pause, missed, read);
}

void Exchange::ReadBound::leave(const std::string& host, std::string_view stage) { left.push_back(host + " (" + std::string(stage) + ")"); }

std::string Exchange::ReadBound::why() const {
  std::string out;
  for (const auto& one : left) out += (out.empty() ? "" : ", ") + one;
  return out;
}

size_t Exchange::peers_compared() const {
  Lock lock(_compared_mutex);
  return _compared.size();
}

std::chrono::milliseconds Exchange::survey_bound(const ReadBound* read) const {
  if (!read) return _options.survey_call;
  const auto now = _time.now();
  if (now >= read->by) return std::chrono::milliseconds::zero();
  return std::min(_options.survey_call, std::chrono::ceil<std::chrono::milliseconds>(read->by - now));
}

Record Exchange::settle_heads(const std::vector<Peer>& nodes, HeadSurvey surveyed, FrameType frame, const TreePause& pause, PeersPassedOver& missed,
                              ReadBound* read) {
  struct ObservedHead {
    std::vector<Acceptance> certificates;
    std::vector<Peer> owners;
  };
  std::map<Hash256, ObservedHead> observed;
  for (auto& [owner, acceptance] : surveyed) {
    auto& head = observed[acceptance.hash];
    if (std::none_of(head.owners.begin(), head.owners.end(), [&](const Peer& value) { return value.id == owner.id; })) head.owners.push_back(owner);
    if (std::find(head.certificates.begin(), head.certificates.end(), acceptance) == head.certificates.end())
      head.certificates.push_back(std::move(acceptance));
  }
  if (observed.empty()) throw HeadsNotReady("no accepted metadata heads available");

  // Import each accepted head independently: the receiver stores the DAG material and the
  // certificate, and is never asked to replace its head.
  auto& local = _space->replica();
  std::set<NodeId> not_taken;
  const auto leave = [&](const ObservedHead& head) {
    for (const auto& owner : head.owners) not_taken.insert(owner.id);
  };
  // A head whose history the read's time point ended the fetch of: the read is short, by its holders.
  const auto left_by_time = [&](const ObservedHead& head) {
    leave(head);
    for (const auto& owner : head.owners)
      if (owner.id != self()) read->leave(owner.host, "its head's history not had by the read's time point");
  };
  for (const auto& [hash, head] : observed) {
    if (pause) pause();
    {
      Lock lock(_unacceptable_mutex);
      const auto found = _unacceptable_until.find(hash);
      if (found != _unacceptable_until.end() && _time.now() < found->second.until) {
        if (found->second.unadmitted && (!_admit_again || found->second.until < *_admit_again)) _admit_again = found->second.until;
        leave(head);
        continue;
      }
    }
    std::vector<Peer> history_sources = head.owners;
    for (const auto& certificate : head.certificates) {
      for (const auto& witness : certificate.replicas) {
        const auto found = std::find_if(nodes.begin(), nodes.end(), [&](const Peer& peer) { return peer.id == witness; });
        if (found != nodes.end() && std::none_of(history_sources.begin(), history_sources.end(), [&](const Peer& peer) { return peer.id == found->id; }))
          history_sources.push_back(*found);
      }
    }
    bool imported = local.history_contains(hash);
    // A head this node lacks is asked of its holders and witnesses at once, each within
    // survey_call, and imported only from those that answered: a witness cut off holds the
    // survey (and the mutation lock maintenance holds over it) that long once, not the call
    // deadline each (the maintainer, 2026-12-02). A read with a deadline asks nothing past it.
    if (!imported) {
      const auto bound = survey_bound(read);
      if (bound == std::chrono::milliseconds::zero()) {
        left_by_time(head);
        continue;
      }
      history_sources = history_holders(history_sources, hash, frame, bound, missed);
    }
    for (const auto& owner : history_sources) {
      if (owner.id == self()) continue;
      imported = import_history_from_peer(owner, hash, frame, pause, _options.survey_call, read) || imported;
    }
    if (!imported) {
      if (read && survey_bound(read) == std::chrono::milliseconds::zero())
        left_by_time(head);
      else
        leave(head);
      continue;
    }
    // The owner's admission of a peer's head (D6's HLC), judged against the peer that holds it:
    // refused, it waits out the cooldown as an unacceptable head does, with its reason.
    std::optional<std::string> refused;
    for (const auto& owner : head.owners) {
      if (owner.id == self()) continue;
      refused = _space->admit(hash, owner.id);
      break;
    }
    // As for a head a peer offers: taken once its tree is here. Until then it is a head not had, and
    // is asked for again at the next read or run, with no cooldown: what was fetched stays.
    if (!refused && !_space->hold_beyond_own(hash, [this, read] { return survey_bound(read); }, pause)) {
      leave(head);
      _logger.debug("not taking metadata head hash=" + dannan::encoding::hex(hash.bytes) + ": its tree is not all here");
      if (read)
        for (const auto& owner : head.owners)
          if (owner.id != self()) read->leave(owner.host, "its head's tree not had by the read's time point");
      continue;
    }
    bool accepted = false;
    if (!refused)
      for (const auto& certificate : head.certificates) accepted = _space->accept(certificate) || accepted;
    if (!accepted) {
      leave(head);
      {
        Lock lock(_unacceptable_mutex);
        const auto now = _time.now();
        std::erase_if(_unacceptable_until, [&](const auto& entry) { return entry.second.until <= now; });
        const auto until = now + unacceptable_cooldown;
        _unacceptable_until[hash] = Unacceptable{until, refused.has_value()};
        if (refused && (!_admit_again || until < *_admit_again)) _admit_again = until;
      }
      if (refused)
        _logger.warn("not admitting metadata head hash=" + dannan::encoding::hex(hash.bytes) + ": " + *refused);
      else
        _logger.warn("ignoring metadata head without a valid acceptance certificate hash=" + dannan::encoding::hex(hash.bytes));
    } else {
      {
        Lock lock(_unacceptable_mutex);
        _unacceptable_until.erase(hash);
      }
      // This certificate may expose a second head whose history this node lacks; revisit
      // it so the rootless healer fetches the missing records now.
      for (const auto& owner : history_sources)
        if (owner.id != self()) (void)import_history_from_peer(owner, hash, frame, pause, _options.survey_call, read);
    }
  }

  {
    Lock lock(_compared_mutex);
    for (const auto& [_, head] : observed)
      for (const auto& owner : head.owners)
        if (owner.id != self() && !not_taken.contains(owner.id)) _compared.insert(owner.id);
  }

  // Taken lazily on seeing more than one head; heads are re-read once held. Guards no state,
  // so the analysis need not see it held.
  std::optional<Lock> reconciliation;
  constexpr int merge_retries = 3;
  int nodes_gone = 0;
  for (;;) {
    if (pause) pause();
    auto heads = _space->usable_heads();
    if (heads.empty()) throw HeadsNotReady("metadata accepted-head set is empty");
    std::sort(heads.begin(), heads.end(), [](const Record& a, const Record& b) {
      if (a.hash != b.hash) return a.hash < b.hash;
      return a.generation < b.generation;
    });

    const bool cut = read && (!read->left.empty() || survey_bound(read) == std::chrono::milliseconds::zero());
    if (heads.size() == 1 || cut) {
      // A read the time point cut short starts no merge, a write: this node's own head serves, and
      // maintenance folds the rest.
      if (heads.size() > 1 && read->left.empty()) read->leave("this node", "the heads' merge not started by the read's time point");
      const auto selected = heads.size() == 1 ? heads.front() : _space->own_head(heads);
      const auto materialized = local.materialized(selected.hash);
      if (!materialized) throw HeadsNotReady("selected metadata head cannot be materialized");
      // A short read's head is the Space's to install, labelled.
      if (read && !read->left.empty()) return selected;
      return _space->cache_record(selected, materialized->state, {}, std::nullopt, read ? std::optional(read->heard) : std::nullopt, ViewFrom::converged);
    }

    // A read falls back to this node's own head, as Macha's read_record does on any failure,
    // and a run stays dirty.
    if (!_space->merge())
      throw HeadsNotReady("metadata histories have diverged: " + std::to_string(heads.size()) + " heads, and this space's owner gave no merge");
    if (!reconciliation) {
      const auto waited = _time.now();
      reconciliation.emplace(_reconciliation_mutex);
      _context.observations().record("heads.reconcile_wait_us", microseconds_since(_time, waited));
      continue;  // The heads again, now that this holds the lock: they may be resolved.
    }

    // The maximal head set folded deterministically, two branches at a time. A merge that
    // cannot be made now never holds reads or writes: the head that is not this node's own is
    // set aside and the loop goes on with the rest. An accepted merge drops its parents from
    // the head set, so the loop folds what remains into it.
    const auto aside = [&](std::string_view reason) {
      const auto kept = _space->own_head({heads[0], heads[1]});
      if (_space->set_aside(kept.hash == heads[0].hash ? heads[1] : heads[0], reason)) _heads_set_aside.fetch_add(1, std::memory_order_relaxed);
    };
    try {
      reconcile(nodes, heads[0], heads[1], frame, pause, heads.size() - 1);
    } catch (const NodeGone& error) {
      // Made again, which writes the node again; a store that keeps losing it holds up no read.
      if (++nodes_gone >= merge_retries) aside(error.what());
    } catch (const MergeUnavailable& error) {
      aside(error.what());
    } catch (const DecodeError& error) {
      // A tree node of one branch that no node present can supply.
      aside(error.what());
    }
  }
}

void Exchange::reconcile(const std::vector<Peer>& nodes, const Record& left, const Record& right, FrameType frame, const TreePause& pause, size_t remaining) {
  const auto started = _time.now();
  // Where a reconciliation's time goes, stage by stage.
  auto stage_started = started;
  const auto stage_ms = [&] {
    const auto now = _time.now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - stage_started).count();
    stage_started = now;
    return ms;
  };

  auto& local = _space->replica();
  const auto& codec = *_space->codec();
  const auto& merge = *_space->merge();
  const auto left_materialized = local.materialized(left.hash);
  const auto right_materialized = local.materialized(right.hash);
  if (!left_materialized || !right_materialized) throw MergeUnavailable("metadata merge head cannot be materialized");
  // All a merge brings is named by one of its two heads, so both are held until it is published. One already
  // replaced ends it: the caller reads the heads again.
  const auto held_left = _space->hold(SpaceView{left.generation, 0, left.hash, left_materialized->state, {}});
  const auto held_right = _space->hold(SpaceView{right.generation, 0, right.hash, right_materialized->state, {}});
  if (!held_left || !held_right) return;
  const auto materialise_ms = stage_ms();
  const auto left_fields = codec.head_fields(left_materialized->state);
  const auto right_fields = codec.head_fields(right_materialized->state);
  if (_space->spec().tree && (!left_fields.root || !right_fields.root)) throw MergeUnavailable("a metadata head to merge holds no namespace tree");

  std::optional<State> base;
  if (merge.reads_base())
    if (const auto common = local.history_common_ancestor(left.hash, right.hash))
      if (const auto ancestor = local.materialized(*common)) base = ancestor->state;

  const auto reader = _space->_services.read_nodes();
  const auto commit_nodes = _space->commit_nodes();
  // `left` is the primary parent, the lower hash, so every reconciler of the same head pair
  // produces the same merge commit. A merge is a pure join, not a mutation: a fresh dot of this
  // node's in its clock would make simultaneous reconcilers mint sibling merges for ever.
  // A fork found turns this node's author where the dot issued twice is its own.
  const bool fork = merge.reads_fork() && local.forked(left.hash, right.hash);
  auto result = merge.merge(base, MergeHeads{left, right, left_materialized->state, right_materialized->state, *reader, *commit_nodes, pause, fork});
  if (!result.state) throw MergeUnavailable(result.why.empty() ? "the owner's merge gave no state" : result.why);
  const auto merged_fields = codec.head_fields(result.state);
  if (merged_fields.merge_parents != std::vector<Hash256>{right.hash}) throw std::logic_error("a merge names exactly its secondary as its merge parent");
  // A flag the owner's merge must join: on where either side is.
  if ((left_fields.values_say_references || right_fields.values_say_references) && !merged_fields.values_say_references)
    throw std::logic_error("a merge of a head that declared its values say their references declares it too: the owner's merge of head space " +
                           _space->name() + " lost it");
  const auto merge_ms = stage_ms();

  Record reconciliation;
  reconciliation.generation = std::max(left.generation, right.generation) + 1;
  reconciliation.previous = left.hash;
  reconciliation.payload = codec.encode_full(result.state);
  reconciliation.hash = record_hash(reconciliation.generation, reconciliation.previous, reconciliation.payload);
  if (auto* costs = _space->_costs) {
    costs->record_bytes_encoded.fetch_add(reconciliation.payload.size(), std::memory_order_relaxed);
    costs->record_bytes_hashed.fetch_add(reconciliation.payload.size(), std::memory_order_relaxed);
  }
  Bytes delta;
  if (!result.delta.empty() && result.delta.size() < reconciliation.payload.size()) delta = std::move(result.delta);
  const auto encode_ms = stage_ms();

  // The merge claims what it introduces before it is published, as a mutation does. This is
  // one route by which an object regains a claim it has lost. Its dot is a fresh local sequence
  // the merged clock does not carry (R3), so every reconciler still mints the same commit and
  // no earlier release here can void the claim; the head that carries this node's next
  // mutation covers it.
  std::optional<OwedClaims> claimed;
  if (_space->_services.claims) {
    const auto dot = local.reserve_mutation_dot(_space->_services.self, merged_fields.clock);
    Introduced introduced;
    introduced.data = result.claims.data;
    introduced.control = result.claims.control;
    claimed = _space->claim(dot, left_fields, merged_fields, introduced, *reader, *commit_nodes, pause);
  }
  const auto retention_ms = stage_ms();
  (void)publish_commit(nodes, reconciliation, delta, frame, pause);
  // The peers' share is the replicator's, as a mutation's is: it waits on each peer for as long as
  // one may take to claim, and this holds the space's locks (a peer cut off in the middle of a merge
  // held them 30 s).
  if (claimed) _space->owe_claims(std::move(*claimed));
  const auto publish_ms = stage_ms();

  _reconciliations.fetch_add(1, std::memory_order_relaxed);
  _conflicts_created.fetch_add(result.conflicts_created, std::memory_order_relaxed);
  _conflicts_superseded.fetch_add(result.conflicts_superseded, std::memory_order_relaxed);
  const auto took_us = microseconds_since(_time, started);
  _context.observations().record("heads.reconcile_us", took_us);
  _logger.info("metadata histories reconciled generation=" + std::to_string(reconciliation.generation) + " ms=" + std::to_string(took_us / 1000) +
               " materialise_ms=" + std::to_string(materialise_ms) + " merge_ms=" + std::to_string(merge_ms) + " encode_ms=" + std::to_string(encode_ms) +
               " retention_ms=" + std::to_string(retention_ms) + " publish_ms=" + std::to_string(publish_ms) +
               " history_body=" + std::string(delta.empty() ? "full" : "delta") +
               " history_bytes=" + std::to_string(delta.empty() ? reconciliation.payload.size() : delta.size()) +
               " conflicts=" + std::to_string(result.conflicts_created) + " superseded=" + std::to_string(result.conflicts_superseded) +
               " standing=" + std::to_string(result.conflicts_standing) + " remaining_heads=" + std::to_string(remaining));
  merge.published(result, reconciliation);
}

Exchange::RecoverySurvey Exchange::recover_from_committed_checkpoints(const std::vector<Peer>& active, const ReadBound* read) {
  RecoverySurvey survey;
  if (active.empty()) return survey;

  struct PendingRead {
    PendingCall call;
    bool done = false;
  };
  std::vector<PendingRead> pending;
  size_t failed = 0;
  bool durable_history = false;

  for (const auto& owner : active) {
    if (owner.id == self()) {
      durable_history = durable_history || _space->replica().committed().generation > 1;
      continue;
    }
    const auto bound = survey_bound(read);
    if (bound == std::chrono::milliseconds::zero()) {
      ++failed;
      continue;
    }
    try {
      pending.push_back({start_call(owner, _options.types.get_committed, addressed({}), FrameType::control, bound), false});
    } catch (const std::exception&) {
      ++failed;
    }
  }
  // Each call completes within survey_call, so this does too: a peer that does not answer leaves
  // the survey incomplete, and the joiner asks again at its next run.
  for (auto& item : pending) {
    try {
      const auto reply = reply_of(wait_call(item.call));
      if (reply.type != _options.types.record_reply) {
        ++failed;
        continue;
      }
      durable_history = durable_history || decode_record(reply.payload).generation > 1;
    } catch (const std::exception&) {
      ++failed;
    }
  }
  // A joiner may form a virgin space only once every active bootstrap peer has shown no
  // durable post-genesis history exists.
  survey.complete = failed == 0;
  survey.durable_history = durable_history;
  return survey;
}

Record Exchange::discover_or_form(const TreePause& pause, PeersPassedOver* round, ReadBound* read) {
  PeersPassedOver own;
  auto& missed = round ? *round : own;
  const auto active = _context.nodes().active();
  if (_options.joiner && active.size() == 1) throw HeadsNotReady("metadata replica set forming: waiting for bootstrap peer");

  // Import any post-genesis accepted commit, and siblings, through the ordinary path. A founder
  // asks each peer for founding_survey_call at most: a peer cut off by a split stays active
  // until dead_after, and the first commit into a new space must not wait it out. It may found
  // without a slow peer's answer because every founder builds the one founding commit, so the
  // two converge (R3); a joiner needs every peer's answer, and is not ready without one, which
  // keeps it from forming a space that exists elsewhere.
  const auto full = _options.joiner ? _options.survey_call : _options.founding_survey_call;
  const auto bound = read ? std::min(full, survey_bound(read)) : full;
  const auto before = missed;
  std::set<NodeId> heard;
  auto surveyed = discover_accepted_heads(active, FrameType::control, bound, missed, &heard);
  if (read) read->heard = heard;
  // A peer that missed a survey the time point cut short may hold the space: none is founded on it.
  // The cut is the read's allowance against the call, not the time this survey started into the read,
  // or a read given exactly the founding call would leave a peer it had waited the whole call for.
  if (read && read->by - read->started < full)
    for (const auto& peer : active)
      if (missed.contains(peer.id) && !before.contains(peer.id)) read->leave(peer.host, "no answer for its heads by the read's time point");
  const bool founded = std::any_of(surveyed.begin(), surveyed.end(), [](const auto& one) { return one.second.generation > 1; });
  if (founded) {
    // A bounded read settles on the survey it has: a second one would start where a silent peer
    // left the time point, and so leave every peer.
    if (!read) return read_group(active, FrameType::control, pause, &missed, read);
    auto nodes = active;
    std::erase_if(nodes, [&](const Peer& peer) { return missed.contains(peer.id); });
    return settle_heads(nodes, std::move(surveyed), FrameType::control, pause, missed, read);
  }

  if (_options.joiner) {
    const bool unanswered = std::any_of(active.begin(), active.end(), [&](const Peer& peer) { return missed.contains(peer.id); });
    const auto survey = unanswered ? RecoverySurvey{} : recover_from_committed_checkpoints(active, read);
    if (!survey.complete) throw HeadsNotReady("metadata replica set forming: waiting for bootstrap checkpoint survey");
    if (survey.durable_history) return read_group(active, FrameType::control, pause, &missed, read);
  }

  if (read && !read->left.empty()) throw HeadsNotReady("not founded: the survey was cut short by the read's time point: " + read->why());
  const auto& founding = _space->spec().founding;
  if (!founding) throw HeadsNotReady("no head here yet, and this space's owner founds none here");

  const auto base = genesis_record(_space->codec()->genesis());
  // Founders agree with no coordinator: the state is a function of what the owner was
  // configured with, so its tree is too.
  const auto nodes = _space->commit_nodes();
  State state;
  try {
    state = founding(*nodes);
  } catch (NotFounded& refused) {
    // A read answers this as finding nothing only over every member, those away included: one may
    // have founded the space and written alone. No head past genesis was found, so those heard hold none.
    auto owed = others().all;
    std::erase_if(owed, [&](const NodeId& id) { return heard.contains(id); });
    refused.asked(std::move(owed));
    throw;
  }
  _space->check_declaration(nullptr, _space->codec()->head_fields(state), *nodes);
  Record formed;
  formed.generation = base.generation + 1;
  formed.previous = base.hash;
  formed.payload = _space->codec()->encode_full(state);
  formed.hash = record_hash(formed.generation, formed.previous, formed.payload);
  // Stored here and on the peers that answered this survey, none of which holds the space; a peer
  // silent to it is not waited for again: every founder builds this one commit (R3), and that peer
  // meets it in the adverts and the history of the commit made on it.
  auto answered = active;
  std::erase_if(answered, [&](const Peer& peer) { return missed.contains(peer.id) && peer.id != self(); });
  (void)publish_commit(answered, formed, {}, FrameType::control);
  _logger.info("metadata replica set formed active=" + std::to_string(active.size()));
  return _space->cache_record(formed, std::move(state), {}, std::nullopt, std::move(heard), ViewFrom::converged);
}

ConvergedRecord Exchange::read_base(dannan::contract::TimePoint by) {
  const auto now = _time.now();
  auto until = now + _options.survey_call;
  if (by != dannan::contract::TimePoint{} && by < until) until = by;
  ReadBound read{until, {}, now};
  auto record = _space->replica().committed().generation <= 1 ? discover_or_form({}, nullptr, &read)
                                                              : read_group(_context.nodes().active(), FrameType::control, {}, nullptr, &read);
  ConvergedRecord out{std::move(record), read.why()};
  out.heard = std::move(read.heard);
  return out;
}

OtherNodes Exchange::others() const {
  auto all = _context.nodes().members();
  std::set<NodeId> active;
  for (const auto& peer : _context.nodes().active()) active.insert(peer.id);
  all.insert(active.begin(), active.end());
  all.erase(self());
  OtherNodes out;
  out.all.assign(all.begin(), all.end());
  std::copy_if(out.all.begin(), out.all.end(), std::back_inserter(out.away), [&](const NodeId& id) { return !active.contains(id); });
  return out;
}

ComparedHead Exchange::read_by_majority(dannan::contract::TimePoint by) {
  constexpr const char* too_late = "no answer by the deadline";
  const auto& replica = _space->replica();
  // What it left is told by node in the count below, not as a short read.
  ReadBound read{by, {}, _time.now()};
  if (replica.committed().generation <= 1) (void)discover_or_form({}, nullptr, &read);
  read.left.clear();
  const auto active = _context.nodes().active();
  auto silent = majority_nodes();  // those not asked below: members that are not active
  const size_t count = silent.size();
  const size_t needed = count / 2 + 1;

  // One node of the read: its call while that is out, then its heads, or why it gave none.
  struct Asked {
    Peer peer;
    PendingCall call;
    bool ended = false;
    bool answered = false;
    std::vector<Acceptance> heads;
    std::string why;
  };
  std::vector<Asked> asked;
  asked.reserve(active.size());
  // The calls still out when this ends, by an answer or by a throw, are ended with it.
  struct Ending {
    Exchange& exchange;
    std::vector<Asked>& asked;
    ~Ending() {
      for (auto& one : asked) {
        if (one.ended || !one.call.wait) continue;
        exchange._calls.remove(one.call.wait);
        if (one.call.handle) one.call.handle->cancel();
      }
    }
  } const ending{*this, asked};

  const auto arrivals = std::make_shared<contract::CallArrivals>();
  for (const auto& peer : active) {
    if (!silent.erase(peer.id)) continue;
    auto& one = asked.emplace_back();
    one.peer = peer;
    if (peer.id == self()) {
      one.ended = one.answered = true;
      one.heads = certificates();
      continue;
    }
    // Every call ends by `by` on this exchange's clock, so the loop below, which wakes for each end,
    // waits on nothing past it.
    const auto bound = survey_bound(&read);
    if (bound == std::chrono::milliseconds::zero()) {
      one.ended = true;
      one.why = too_late;
      continue;
    }
    try {
      one.call = start_call(peer, _options.types.get_heads, addressed({}), FrameType::control, bound, {}, arrivals);
    } catch (const MaintenanceStopping&) {
      throw;
    } catch (const std::exception& error) {
      one.ended = true;
      one.why = std::string("not asked: ") + error.what();
    }
  }
  const auto take = [&](Asked& one) {
    one.ended = true;
    const auto outcome = wait_call(one.call);
    if (!outcome.reply) {
      if (_time.now() >= by)
        one.why = too_late;
      else
        one.why = "no answer: " + (outcome.failure.empty() ? std::string("no reply") : outcome.failure);
      return;
    }
    if (outcome.reply->type != _options.types.heads_reply) {
      const auto refusal = dannan::net::refusal_of(*outcome.reply);
      one.why = refusal ? "refused: " + std::to_string(refusal->status) + " " + refusal->code + ": " + refusal->message : "answered without its heads";
      return;
    }
    try {
      one.heads = decode_acceptance_set(outcome.reply->payload);
      one.answered = true;
    } catch (const std::exception& error) {
      one.why = std::string("its heads cannot be read: ") + error.what();
    }
  };

  PeersPassedOver missed;
  for (;;) {
    // Counted before the calls are looked at, so an answer that comes in between is not slept past.
    const auto seen = arrivals->count();
    for (auto& one : asked)
      if (!one.ended && one.call.wait->given()) take(one);
    const bool all = std::all_of(asked.begin(), asked.end(), [](const Asked& one) { return one.ended; });
    if (all || static_cast<size_t>(std::count_if(asked.begin(), asked.end(), [](const Asked& one) { return one.answered; })) >= needed) {
      std::vector<Peer> nodes;
      HeadSurvey surveyed;
      for (const auto& one : asked) {
        if (!one.answered) continue;
        nodes.push_back(one.peer);
        for (const auto& head : one.heads) surveyed.emplace_back(one.peer, head);
      }
      if (nodes.empty()) throw HeadsNotReady("metadata replicas unavailable");
      ComparedHead out{settle_heads(nodes, std::move(surveyed), FrameType::control, {}, missed, &read), 0, count, {}};
      for (const auto& one : asked) {
        // This node is judged as its peers are: a head of its own that was set aside is not in the one read.
        const bool counts = one.answered && std::all_of(one.heads.begin(), one.heads.end(), [&](const Acceptance& head) {
                              return head.generation <= 1 || replica.history_is_ancestor(head.hash, out.record.hash);
                            });
        // A head that answered but whose history the deadline cut off was not had for want of time, not
        // because it cannot be had: it is told as the deadline.
        const bool late = _time.now() >= by;
        if (counts)
          ++out.compared;
        else
          out.left_out.push_back({one.peer.host, !one.answered ? one.why : late ? too_late : "its head could not be had here"});
      }
      if (out.compared >= needed) {
        out.left_out.clear();
        return out;
      }
      if (all) {
        if (!silent.empty()) {
          for (const auto& known : _context.nodes().roster())
            if (silent.erase(known.id)) out.left_out.push_back({known.host, "a member that is not active"});
          for (const auto& id : silent) out.left_out.push_back({dannan::identity::to_string(id), "a member that is not active"});
        }
        return out;
      }
    }
    arrivals->wait_past(seen);
  }
}

// ---- Adverts and notices ----------------------------------------------------

void Exchange::advertise_generation(uint64_t generation) {
  _advertised.store(generation, std::memory_order_relaxed);
  try {
    _context.nodes().advertise(_services.generation_advert, dannan::membership::u64_advert(generation));
  } catch (const std::invalid_argument& error) {
    // Dannan's cap on a node's adverts: the space goes on by notice, and says so.
    advert_refused("generation advert", error.what());
  }
}

void Exchange::advert_refused(std::string_view which, std::string_view why) {
  _adverts_refused.fetch_add(1, std::memory_order_relaxed);
  const auto now = _time.now();
  std::string said = std::string(which) + " refused: " + std::string(why);
  bool warn = false;
  {
    Lock lock(_advert_mutex);
    _advert_refused_why = said;
    if (!_advert_warned || now - *_advert_warned >= _options.advert_warn_interval) {
      _advert_warned = now;
      warn = true;
    }
  }
  if (!warn) return;
  _advert_warnings.fetch_add(1, std::memory_order_relaxed);
  _logger.warn("the space's " + said + "; its peers learn its generation by notice alone until this node carries fewer adverts (" +
               std::to_string(_adverts_refused.load(std::memory_order_relaxed)) + " refused so far)");
}

void Exchange::notify_metadata() {
  _context.events().notify(_services.metadata_event);
  if (_services.wake) _services.wake();
}

void Exchange::announce(uint64_t generation) {
  // The accepted-head set can change without a higher generation: a concurrent
  // same-generation sibling. A space's cached views key off this epoch too, so advance it
  // before broadcasting, or a node serves its pre-sibling view until the TTL ends.
  _announcements.fetch_add(1, std::memory_order_relaxed);
  _remote_epoch.fetch_add(1, std::memory_order_acq_rel);
  notify_metadata();
  advertise_generation(generation);
  _context.channels().broadcast({_options.types.notice, addressed(message::encode_notice(generation)), {}});
}

void Exchange::accepted(const Acceptance& acceptance, bool heads_changed, const Record& committed) {
  const auto generation = std::max(committed.generation, acceptance.generation);
  advertise_generation(generation);
  // Decided under the replica's lock: a same-generation sibling may leave the preferred
  // head unchanged, and peers still need the wake-up.
  if (heads_changed) announce(generation);
}

void Exchange::raise_remote(uint64_t generation) noexcept {
  auto current = _remote_generation.load(std::memory_order_relaxed);
  while (current < generation && !_remote_generation.compare_exchange_weak(current, generation)) {
  }
}

void Exchange::note_notice(const NodeId& peer, uint64_t generation) {
  if (_caught_up) _caught_up->peer_moved(peer);
  auto current = _remote_generation.load(std::memory_order_relaxed);
  while (current < generation && !_remote_generation.compare_exchange_weak(current, generation)) {
  }
  // A notice is sent only when a peer's head set changes, so an equal generation can still
  // carry a sibling. Only one made stale by a strictly newer generation is ignored.
  if (current <= generation) {
    _heard.fetch_add(1, std::memory_order_acq_rel);
    _remote_epoch.fetch_add(1, std::memory_order_acq_rel);
    notify_metadata();
  }
}

void Exchange::note_behind(const Acceptance& head) {
  // As a notice of it would: the loop's demand, one run fetching for every reason it has.
  raise_remote(head.generation);
  _heard.fetch_add(1, std::memory_order_acq_rel);
  _remote_epoch.fetch_add(1, std::memory_order_acq_rel);
  notify_metadata();
  if (_services.catch_up_on && !_catching_up.exchange(true, std::memory_order_acq_rel)) submit_catch_up();
}

void Exchange::submit_catch_up() {
  if (_stopping.load(std::memory_order_acquire) || !_services.catch_up_on([this] { catch_up(); })) _catching_up.store(false, std::memory_order_release);
}

void Exchange::catch_up() {
  // Stopping: the flight stays taken, so nothing starts another.
  if (_stopping.load(std::memory_order_acquire)) return;
  _catch_ups.fetch_add(1, std::memory_order_relaxed);
  const auto before = _space->replica().committed().hash;
  std::string why;
  try {
    // The epoch moved, so this is a read of the peers, not the cached view.
    const auto view = _space->converged();
    // A short read that moved nothing has not fetched; one that moved the head has, and the
    // caught-up signal tells again of whatever is still not covered. A head set aside is
    // fetched, its merge maintenance's, and asks no catch-up again; a read that also failed or
    // was cut short does. So does one that moved nothing and did not hear a member that is
    // not away: the read cut it off, and what it holds was not fetched.
    const bool aside = _space->set_aside_only(view.hash);
    const bool moved = _space->replica().committed().hash != before;
    if (!view.short_why.empty() && !aside && !moved) why = view.short_why;
    if (why.empty() && !moved && !view.unheard.empty()) {
      const auto away = others().away;
      for (const auto& id : view.unheard)
        if (std::find(away.begin(), away.end(), id) == away.end()) {
          why = "a member that is not away was not heard: " + dannan::identity::to_string(id);
          break;
        }
    }
  } catch (const std::exception& error) {
    why = error.what();
  }
  if (why.empty()) {
    _catch_up_backoff = std::chrono::milliseconds(0);
    _catching_up.store(false, std::memory_order_release);
    return;
  }
  const auto failures = _catch_up_failures.fetch_add(1, std::memory_order_relaxed) + 1;
  _catch_up_backoff = _catch_up_backoff.count() == 0 ? _options.convergence_settle : std::min(_catch_up_backoff * 2, _options.retry_backoff);
  _logger.debug("catch-up read failed (" + std::to_string(failures) + " of " + std::to_string(_catch_ups.load(std::memory_order_relaxed)) + "), again in " +
                std::to_string(_catch_up_backoff.count()) + " ms: " + why);
  Lock lock(_catch_up_mutex);
  if (_stopping.load(std::memory_order_acquire)) return;
  _catch_up_wait =
      dannan::contract::TimeWait::start(boost::asio::make_strand(_context.time().executor()), _time, _time.now() + _catch_up_backoff, [hold = _roster_hold] {
        Lock held(hold->mutex);
        if (hold->exchange) hold->exchange->submit_catch_up();
      });
}

uint64_t Exchange::remote_generation() const noexcept {
  // A generation no higher than a head set aside is that head again, not news.
  const auto remote = _remote_generation.load(std::memory_order_acquire);
  return _space && remote > _space->replica().set_aside_generation() ? remote : 0;
}

uint64_t Exchange::known_generation() const { return std::max(_space->replica().generation(), remote_generation()); }

RemoteKnown Exchange::remote_known() const noexcept { return {remote_epoch(), remote_generation(), _heard.load(std::memory_order_acquire)}; }

std::optional<std::string> Exchange::scope_refusal(const NodeId& writer) const {
  const dannan::contract::Principal principal{dannan::contract::Principal::Kind::node, dannan::identity::to_string(writer)};
  const auto decision = _context.identity().verify(principal, _services.name);
  if (decision.allowed) return std::nullopt;
  return decision.why + " (scope generation " + std::to_string(decision.generation) + ")";
}

void Exchange::observe_roster(const dannan::RosterChange& change) {
  if (_caught_up) _caught_up->roster(change);
  if (change.kind == dannan::RosterChange::Kind::left || change.node.id == self()) return;
  bool moved = false;
  bool opened = false;
  if (const auto generation = change.node.advert_u64(_services.generation_advert)) {
    const auto before = _remote_generation.load(std::memory_order_relaxed);
    raise_remote(*generation);
    moved = *generation > before;
    // It has opened the space since it said it had not, and is owed the head.
    opened = forget_without_space(change.node.id);
  }
  bool write_copies_changed = false;
  {
    const auto copies = change.node.advert_u64(_services.write_copies_advert);
    Lock lock(_roster_mutex);
    const auto [at, inserted] = _peer_write_copies.try_emplace(change.node.id, copies);
    if (!inserted && at->second != copies) {
      at->second = copies;
      write_copies_changed = true;
    }
  }
  // A mismatch marks membership changed and does not fail closed (H28); Dannan's own
  // membership event leaves adverts out, and this one is what makes a peer re-ask.
  if (write_copies_changed || opened) {
    _context.events().notify(dannan::status::NodeEvents::membership);
    if (_services.wake) _services.wake();
  }
  if (moved) notify_metadata();
}

// ---- The replicator ---------------------------------------------------------

// Two threads, so that no peer's claims keep a head from another: a claim may wait for its peer
// up to its own bound, and the head does not need it. A head whose claims have not been made is
// safe, since a peer keeps what its own heads name.
void Exchange::replication_loop(std::stop_token stop) {
  for (;;) {
    std::optional<Record> head;
    {
      Lock lock(_owed_mutex);
      _owed_changed.wait(lock.native(), stop, [&]() DANNAN_REQUIRES(_owed_mutex) { return _space->head_owed(); });
      if (stop.stop_requested()) return;
      head = _space->take_owed_head();
      _replicating = true;
    }
    if (head) offer_to_all(*head, stop);
    {
      Lock lock(_owed_mutex);
      _replicating = false;
    }
    _owed_changed.notify_all();
  }
}

void Exchange::offer_to_all(const Record& head, const std::stop_token& stop) {
  const auto acceptance = _space->replica().acceptance(head.hash);
  if (!acceptance) return;
  const TreePause pause = [&stop] {
    if (stop.stop_requested()) throw MaintenanceStopping{};
  };
  // To every node present, not only the copies a commit seeks: nobody is waiting on this. All at
  // once, so a peer that answers nothing costs the others nothing.
  std::vector<std::jthread> offers;
  for (const auto& owner : _context.nodes().active()) {
    if (owner.id == self() || stop.stop_requested()) continue;
    offers.emplace_back([this, owner, &head, &acceptance, &pause, &stop] {
      try {
        if (!replicate_accepted_head(owner, head, *acceptance, FrameType::read_ahead, pause))
          note_offer_deferred(owner.id, head.generation, "the peer did not take it", stop);
      } catch (const MaintenanceStopping&) {
        // The loop sees the stop itself.
      } catch (const std::exception& error) {
        note_offer_deferred(owner.id, head.generation, error.what(), stop);
      }
    });
  }
}

void Exchange::note_offer_deferred(const NodeId& peer, uint64_t generation, std::string_view why, const std::stop_token& stop) {
  // One our own stop cut short says nothing of the peer.
  if (stop.stop_requested() || _stopping) return;
  const auto deferred = _offers_deferred.fetch_add(1, std::memory_order_relaxed) + 1;
  {
    Lock lock(_offer_warned_mutex);
    const auto now = _time.now();
    if (_offer_warned && now - *_offer_warned < std::chrono::minutes(1)) return;
    _offer_warned = now;
  }
  _logger.warn("a peer did not take this space's head, and has it from its own repair peer=" + dannan::identity::to_string(peer) +
               " generation=" + std::to_string(generation) + " deferred_total=" + std::to_string(deferred) + " why=" + std::string(why));
}

void Exchange::claims_loop(std::stop_token stop) {
  for (;;) {
    std::deque<OwedClaims> owed;
    {
      Lock lock(_owed_mutex);
      _owed_changed.wait(lock.native(), stop, [&]() DANNAN_REQUIRES(_owed_mutex) { return _space->owed_backlog().commits > 0; });
      if (stop.stop_requested()) return;
      owed = _space->take_owed_claims();
      _claiming = true;
    }
    // Each commit's claims on the peers, in order. What a stop leaves here goes to the walk with
    // its ticket.
    for (auto& claims : owed) {
      if (stop.stop_requested()) break;
      if (!_services.claims) continue;
      try {
        _services.claims->retain_on_peers(_services.space, claims.dot, claims.claims, claims.ticket.number());
        claims.ticket.settled();
      } catch (const MaintenanceStopping&) {
        break;
      } catch (const std::exception& error) {
        claims.ticket.leave();
        _logger.debug("metadata claims on peers deferred sequence=" + std::to_string(claims.dot.sequence) + " error=" + error.what());
      }
    }
    {
      Lock lock(_owed_mutex);
      _claiming = false;
    }
    _owed_changed.notify_all();
  }
}

size_t Exchange::replication_pending() const {
  Lock lock(_owed_mutex);
  return _space->owed_commits() + (_replicating ? 1 : 0) + (_claiming ? 1 : 0);
}

bool Exchange::wait_replicated(std::chrono::milliseconds timeout) {
  Lock lock(_owed_mutex);
  return _owed_changed.wait_for(lock.native(), timeout,
                                [&]() DANNAN_REQUIRES(_owed_mutex) { return _space->owed_commits() == 0 && !_replicating && !_claiming; });
}

void Exchange::wake_replicator() {
  // Taken so a replicator between its check and its wait cannot miss this.
  {
    Lock lock(_owed_mutex);
  }
  _owed_changed.notify_all();
}

// ---- Repair -----------------------------------------------------------------

void Exchange::enter(const dannan::sched::WorkContext& work, dannan::sched::Waits declared, std::string_view operation) const {
  if (_services.guard) (void)_services.guard->enter(work, declared, operation);
}

void Exchange::repair_once(const TreePause& pause) {
  PeersPassedOver missed;
  repair_round(pause, missed);
}

void Exchange::repair_once(const dannan::sched::WorkContext& work, const TreePause& pause) {
  enter(work, repair_waits, "heads::Exchange::repair_once");
  repair_once(pause);
}

size_t Exchange::repair_unreconstructable_heads(const dannan::sched::WorkContext& work, FrameType frame, const TreePause& pause) {
  enter(work, head_repair_waits, "heads::Exchange::repair_unreconstructable_heads");
  return repair_unreconstructable_heads(frame, pause);
}

void Exchange::truncate_history(const dannan::sched::WorkContext& work) {
  enter(work, truncate_waits, "heads::Exchange::truncate_history");
  truncate_history();
}

void Exchange::repair_round(const TreePause& pause, PeersPassedOver& missed) {
  std::vector<Peer> active;
  Record record;
  std::optional<Acceptance> acceptance;
  {
    // Must not race a foreground mutation through discovery, head selection or
    // reconfiguration.
    Lock mutation(_space->_mutation_mutex);
    active = _context.nodes().active();
    if (active.empty()) throw HeadsNotReady("metadata replicas unavailable");
    if (_space->replica().committed().generation <= 1) {
      record = discover_or_form(pause, &missed);
    } else {
      record = _space->maybe_reconfigure(read_group(active, FrameType::speculative, pause, &missed));
    }
    acceptance = _space->replica().acceptance(record.hash);
    if (!acceptance) throw HeadsNotReady("selected metadata head has no acceptance certificate");
  }

  // Convergence is replication, not head replacement: every active node is offered the head
  // and its proof; a node on another branch keeps it as a second head to reconcile. Runs
  // without the mutation lock. A node known only through gossip cannot be offered anything
  // from here and does not hold convergence back, nor does one that answers this round that it has
  // not opened the space: it is offered the head once it has (observe_roster). One that left an ask of this round unanswered is
  // not waited for again: it is as one that did not take the head.
  const auto selected_generation = record.generation;
  bool incomplete = false;
  uint64_t holders = 0;
  for (const auto& owner : active) {
    if (pause) pause();
    (void)forget_without_space(owner.id);
    if (!missed.contains(owner.id) && replicate_accepted_head(owner, record, *acceptance, FrameType::speculative, pause))
      ++holders;
    else if (!without_space(owner.id) && _context.nodes().directly_reachable(owner.id))
      incomplete = true;
  }
  _head_holders.store(holders, std::memory_order_relaxed);
  _head_present.store(active.size(), std::memory_order_relaxed);
  Lock mutation(_space->_mutation_mutex);
  if (incomplete) throw HeadsNotReady("metadata accepted-head replication incomplete");
  if (_space->replica().committed_generation() > selected_generation) return;
  const auto materialized = _space->replica().materialized(record.hash);
  if (!materialized) throw HeadsNotReady("metadata repair head cannot be materialized");
  // Release follows each node's sole accepted head and its clock; unknown concurrent claim
  // dots survive.
  _space->replica().compact();
  (void)_space->cache_record(record, materialized->state);
}

void Exchange::truncate_history(size_t record_threshold, uint64_t byte_threshold) {
  // Serialised against foreground mutations: both read and change the accepted-head set.
  Lock mutation(_space->_mutation_mutex);
  auto& replica = _space->replica();
  if (replica.recovery_required()) return;
  if (const auto dropped = replica.expire_set_aside(_services.wall ? _services.wall->unix_ms() : _context.time().unix_ms(), _services.garbage_grace))
    _logger.warn("metadata: dropped " + std::to_string(dropped) + " head(s) set aside for the absence horizon; their content never arrived");
  // A node's history is its own: once it holds one head and the history has grown past the
  // thresholds, the head becomes its root. Nothing a peer may still hold depends on it, as
  // heads merge without ancestry. A commit stored here and not yet accepted is kept while its
  // offer may still be accepted: its store with the delta retry and the whole fallback, each a
  // commit call, then the accept, twice over. Past that its writer has stopped waiting: the
  // writer counts a node only on that node's own taken, given only while the commit is held, so
  // letting it go can make a commit short, which repair delivers, and never counts it twice.
  (void)replica.compact_history_if_safe(record_threshold, byte_threshold, 2 * (3 * _options.call_deadline + _options.majority_offer_call));
}

void Exchange::truncate_history() { truncate_history(_options.truncate_records, _options.truncate_bytes); }

void Exchange::request_demand() {
  _demand.request(known_generation());
  if (_services.wake) _services.wake();
}

bool Exchange::absorb_events() {
  const auto& events = _context.events();
  const auto metadata = events.count(_services.metadata_event);
  const auto topology = events.count(dannan::status::NodeEvents::membership);
  const bool changed = metadata != _absorbed_metadata || topology != _absorbed_topology;
  if (changed) {
    if (!_demand.request(known_generation())) note_retry_trigger(_time.now());
  }
  _absorbed_metadata = metadata;
  _absorbed_topology = topology;
  return changed;
}

void Exchange::note_retry_trigger(dannan::contract::TimePoint now) {
  if (!_retry_first) _retry_first = now;
  _retry_last = now;
}

std::optional<dannan::contract::TimePoint> Exchange::retry_trigger_due() const {
  if (!_retry_first) return std::nullopt;
  if (!_failed) return *_retry_first;
  return std::min(*_retry_first + _options.convergence_max_delay, _retry_last + _options.convergence_settle);
}

const char* unfounded_name(Unfounded why) noexcept { return why == Unfounded::refused ? "refused" : "waiting"; }

std::optional<Unfounded> Exchange::unfounded() const {
  const auto& replica = _space->replica();
  if (!_failed && !_waited) return std::nullopt;
  if (replica.recovery_required() || replica.committed_generation() > 1 || known_generation() > 1) return std::nullopt;
  // A failed run stands until another run: a wait after it does not hide the refusal.
  return _failed ? Unfounded::refused : Unfounded::waiting;
}

std::optional<dannan::contract::TimePoint> Exchange::turn_due() const {
  if (!_demand.pending()) return std::nullopt;
  const auto now = _time.now();
  auto due = _retry_due == dannan::contract::TimePoint{} ? now : _retry_due;
  if (const auto trigger = retry_trigger_due()) due = std::min(due, std::max(*trigger, now));
  return due;
}

void Exchange::enter_stage(std::string_view stage) const {
  if (_options.stage) _options.stage(stage);
}

RepairTurn Exchange::repair_turn(std::stop_token stop, bool forced, PeersPassedOver* round) {
  RepairTurn turn;
  const auto now = _time.now();
  if (absorb_events()) _last_event = now;
  turn.dirty = _demand.pending();

  // Whether this node's generation moved while a run stood: a burst's trigger.
  const auto local_generation = _space->replica().committed_generation();
  if (local_generation != _last_local_generation) {
    if (turn.dirty) note_retry_trigger(now);
    _last_event = now;
    _last_local_generation = local_generation;
  }
  std::vector<NodeId> active_nodes;
  bool established_peer = false;
  for (const auto& peer : _context.nodes().active()) {
    active_nodes.push_back(peer.id);
    if (peer.id == self()) continue;
    const auto generation = peer.advert_u64(_services.generation_advert);
    established_peer = established_peer || (generation && *generation > 1);
  }
  std::sort(active_nodes.begin(), active_nodes.end());
  const auto epoch = remote_epoch();
  const bool topology_changed = active_nodes != _last_active;
  if (epoch != _last_remote_epoch || topology_changed) {
    if (turn.dirty) note_retry_trigger(now);
    if (topology_changed) _formation_settle_due = now + _options.dead_after;
    _last_event = now;
    _last_remote_epoch = epoch;
    _last_active = std::move(active_nodes);
  }
  if (const auto due = retry_trigger_due(); due && now >= *due) {
    _retry_due = {};
    _retry_first.reset();
  }

  if (!turn.dirty) return turn;
  if (!forced && _retry_due != dannan::contract::TimePoint{} && now < _retry_due) return turn;

  auto& replica = _space->replica();
  const bool virgin = replica.committed_generation() <= 1;
  // A space its owner founds elsewhere, or by hand, has no virgin run to wait for.
  if (virgin && !_space->spec().founding && !established_peer) {
    turn.waited = _waited = true;
    _retry_due = now + waited_backoff();
    return turn;
  }
  if (virgin && !established_peer && !forced && now < _formation_settle_due) {
    turn.waited = _waited = true;
    _retry_due = _formation_settle_due;
    return turn;
  }
  // Exactly one deterministic founder forms generation 2. Followers stay event-driven and
  // wake on its notice; the retry deadline only covers a founder that disappeared without a
  // last connectivity event.
  if (virgin && !established_peer && !_last_active.empty() && self() != *std::min_element(_last_active.begin(), _last_active.end())) {
    turn.waited = _waited = true;
    _retry_due = _time.now() + waited_backoff();
    return turn;
  }

  const auto run = _demand.begin();
  {
    Lock lock(_unacceptable_mutex);
    _admit_again.reset();
  }
  // This run covers every demand so far, but begun within the settle of the last event it has
  // not seen its burst settle: failing, it is retried once the burst has, not after the backoff,
  // even if nothing more arrives. A heal is such a burst, on both sides at once (Lir's finding
  // on 0.8.2). Once per burst: a run begun after the settle backs off.
  const auto unsettled_burst = _last_event && now < *_last_event + _options.convergence_settle ? _last_event : std::nullopt;
  _retry_first.reset();
  _failed = false;
  _waited = false;
  if (!run) {
    turn.dirty = false;
    return turn;
  }
  enter_stage("metadata-repair");
  const auto pause = [&stop] {
    if (stop.stop_requested()) throw MaintenanceStopping{};
  };
  // A failed run: retried after a backoff, and repair goes on beside it unless the
  // replica cannot yet be a source. `why` empty is Macha's line without a reason.
  const auto deferred = [&](const std::string& validation, const std::string& why) {
    note_validation(false, validation);
    _failed = true;
    turn.ran = true;
    turn.failed = true;
    turn.why = why.empty() ? validation : why;
    const auto failed_at = _time.now();
    _retry_due = failed_at + _retry.failed(retry_policy(), failed_at).value_or(_options.retry_backoff_most);
    if (unsettled_burst) note_retry_trigger(*unsettled_burst);
    // Failing to reconcile every active head must not stall non-destructive repair: a
    // locally committed branch is still a valid reachability source.
    if (replica.recovery_required() || replica.committed_generation() <= 1)
      turn.hold_pass = true;
    else
      _logger.debug("metadata repair deferred; continuing non-destructive maintenance" + (why.empty() ? std::string() : ": " + why));
  };
  PeersPassedOver own;
  auto& missed = round ? *round : own;
  // A peer a commit call or a push of this run set aside, the round's later turns pass over too.
  const auto began = _time.now();
  const auto pass_over_stalled = [&] {
    for (const auto& peer : _last_active)
      if (stalled_since(peer, began)) missed.insert(peer);
  };
  try {
    enter_stage("metadata-repair-begin");
    enter(dannan::sched::WorkContext(FrameType::speculative, {}, nullptr, "heads::metadata-repair"), repair_waits, "heads::Exchange::repair_turn");
    repair_round(pause, missed);
    pass_over_stalled();
    note_validation(true);
    turn.dirty = _demand.complete(*run);
    turn.ran = true;
    _retry_due = {};
    _retry.succeeded();
    // A head left unadmitted is owed: the demand stands until it may be tried again.
    std::optional<dannan::contract::TimePoint> admit_again;
    {
      Lock lock(_unacceptable_mutex);
      admit_again = _admit_again;
    }
    if (admit_again) {
      (void)_demand.request(known_generation());
      turn.dirty = true;
      _retry_due = *admit_again;
    }
  } catch (const MaintenanceStopping&) {
    throw;
  } catch (const std::exception& error) {
    pass_over_stalled();
    deferred(error.what(), error.what());
  } catch (...) {
    // Macha's catch of anything else (maintenance.cpp:517-531 at 98b816d): no reason to give.
    deferred("metadata validation failed", {});
  }
  return turn;
}

void Exchange::note_validation(bool validated, std::string_view reason) { publish_replica_state(validated, reason); }

void Exchange::publish_replica_state(bool validated, std::string_view reason) {
  // Every known node is capable and any node may accept a mutation alone; copies on other
  // nodes are sought, never required.
  const auto view = _space->current();
  const auto membership = _context.nodes().snapshot();
  const size_t required = _options.write_copies;
  const size_t known = membership.all.size();
  const size_t online = membership.active.size();
  const uint64_t generation = view ? view->generation : 0;

  // Validation describes convergence, not write authority: a local committed branch
  // suffices to mutate, and divergent peers are reconciled on the mutation and read paths.
  const auto next = view ? Availability::writable : Availability::unavailable;

  _status_generation.store(generation, std::memory_order_release);
  _status_replicas.store(static_cast<uint32_t>(known), std::memory_order_release);
  _status_replicas_online.store(static_cast<uint32_t>(online), std::memory_order_release);
  _status_write_required.store(static_cast<uint32_t>(required), std::memory_order_release);
  _status_observed_unix_ms.store(_context.time().unix_ms(), std::memory_order_release);
  _status_write_available.store(next == Availability::writable, std::memory_order_release);
  _status_stable.store(validated, std::memory_order_release);

  const auto previous = _status_availability.exchange(next, std::memory_order_acq_rel);
  if (previous == next) return;

  std::string transition;
  if (next == Availability::writable) {
    transition = validated ? "local metadata state ready" : "local metadata state ready; reconciliation pending";
  } else if (!reason.empty()) {
    transition.assign(reason);
  } else {
    transition = "coherent metadata unavailable";
  }
  std::string line = "metadata availability changed state=" + std::string(availability_name(next)) + " previous=" + availability_name(previous) + " reason=\"" +
                     transition + "\"";
  if (generation)
    line += " generation=" + std::to_string(generation) + " replicas=" + std::to_string(online) + "/" + std::to_string(known) +
            " required=" + std::to_string(required);
  if (next == Availability::writable || (previous == Availability::unavailable && next == Availability::read_only))
    _logger.info(line);
  else
    _logger.warn(line);
}

ExchangeStatus Exchange::status() const noexcept {
  ExchangeStatus out;
  out.generation = _status_generation.load(std::memory_order_acquire);
  out.observed_unix_ms = _status_observed_unix_ms.load(std::memory_order_acquire);
  out.replicas = _status_replicas.load(std::memory_order_acquire);
  out.replicas_online = _status_replicas_online.load(std::memory_order_acquire);
  out.write_replicas_required = _status_write_required.load(std::memory_order_acquire);
  out.availability = _status_availability.load(std::memory_order_acquire);
  out.stable = _status_stable.load(std::memory_order_acquire);
  out.write_available = _status_write_available.load(std::memory_order_acquire);
  out.head_holders = _head_holders.load(std::memory_order_relaxed);
  out.head_present = _head_present.load(std::memory_order_relaxed);
  out.adverts_refused = _adverts_refused.load(std::memory_order_relaxed);
  out.advert_warnings = _advert_warnings.load(std::memory_order_relaxed);
  {
    Lock lock(_advert_mutex);
    out.advert_refused_why = _advert_refused_why;
  }
  return out;
}

}  // namespace dagda::heads
