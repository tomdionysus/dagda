//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/heads/caught_up.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <utility>

#include "dagda/heads/register_map.h"
#include "dagda/heads/space.h"
#include "dagda/store/placement.h"

namespace dagda::heads {
namespace {

using dannan::contract::Lock;
using dannan::contract::TimeWait;

// Runs `f` on the tracker while it is still there: a call or wait that ends as it stops finds nothing.
template <class Hold, class F>
void through(const std::shared_ptr<Hold>& hold, F&& f) {
  Lock lock(hold->mutex);
  if (hold->tracker) f(*hold->tracker);
}

}  // namespace

CaughtUpTracker::CaughtUpTracker(Services services)
    : _services(std::move(services)),
      _logger(_services.context.logger("dagda.heads.caught_up")),
      _majority(_services.space.spec().majority),
      _executor(boost::asio::make_strand(_services.context.time().executor())),
      _hold(std::make_shared<Hold>()) {
  Lock lock(_hold->mutex);
  _hold->tracker = this;
}

CaughtUpTracker::~CaughtUpTracker() { stop(); }

uint64_t CaughtUpTracker::asks() const {
  Lock lock(_mutex);
  return _asks;
}

// ---- Asking -----------------------------------------------------------------

void CaughtUpTracker::query(Freshness freshness, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Answer done) {
  Withdrawal withdrawal{*this};
  Lock lock(_mutex);
  if (_stopped) {
    CaughtUpReport out;
    out.why = "the node is stopping";
    boost::asio::post(executor, [done = std::move(done), out = std::move(out)] { done(out); });
    return;
  }
  // The round first: asks an activation starts begin after the call and serve a fresh one.
  const auto round = ++_round;
  activate_locked();
  members_locked();
  const auto id = _next_pending++;
  Pending pending;
  pending.freshness = freshness;
  pending.executor = std::move(executor);
  pending.done = std::move(done);
  for (auto& [peer_id, peer] : _peers) {
    if (!peer.active) {
      // Not to be asked: a fresh answer names it unheard while it holds, or may.
      if (freshness == Freshness::fresh && peer.holds) pending.holders.insert(peer_id);
      continue;
    }
    if (freshness == Freshness::fresh) {
      // Only an ask begun after the call will do: one in flight began before it.
      pending.holders.insert(peer_id);
      pending.awaiting[peer_id] = round;
      if (!peer.asking)
        schedule_locked(peer, true);
      else if (peer.asked_round < round)
        owe_locked(peer);
    } else if (peer.asking) {
      pending.awaiting[peer_id] = peer.asked_round;
    } else if (peer.stale || (peer.holds && !peer.heads)) {
      schedule_locked(peer, true);
      if (peer.asking) pending.awaiting[peer_id] = peer.asked_round;
    }
  }
  pending.deadline = TimeWait::start(_executor, _services.time, _services.time.now() + deadline,
                                     [hold = _hold, id] { through(hold, [id](CaughtUpTracker& tracker) { tracker.deadline_reached(id); }); });
  _pending.emplace(id, std::move(pending));
  settle_locked();
}

uint64_t CaughtUpTracker::watch(boost::asio::any_io_executor executor, Answer notice) {
  Lock lock(_mutex);
  const auto token = _next_watch++;
  if (_stopped) return token;
  activate_locked();
  members_locked();
  auto gate = std::make_shared<WatchGate>();
  // A watcher joining a settled table is told where it stands; the rest are told only of a change.
  if (settled_locked()) {
    auto report = report_locked(nullptr);
    _told = report.caught_up;
    post_locked(executor, notice, std::move(report), gate);
  }
  _watchers.emplace(token, Watcher{std::move(executor), std::move(notice), std::move(gate)});
  return token;
}

void CaughtUpTracker::unwatch(uint64_t token) {
  std::shared_ptr<WatchGate> gate;
  {
    Withdrawal withdrawal{*this};
    Lock lock(_mutex);
    const auto found = _watchers.find(token);
    if (found == _watchers.end()) return;
    gate = std::move(found->second.gate);
    _watchers.erase(found);
    deactivate_if_idle_locked();
  }
  // Closed with no lock of ours held: it may wait for the notice running on another thread.
  gate->close();
}

// ---- Events -----------------------------------------------------------------

void CaughtUpTracker::peer_moved(const NodeId& id) {
  Withdrawal withdrawal{*this};
  Lock lock(_mutex);
  if (!_active) return;
  const auto found = _peers.find(id);
  if (found == _peers.end() || !found->second.active) return;
  found->second.stale = true;
  found->second.holds = true;
  weigh_locked(found->second);
  schedule_locked(found->second, false);
}

void CaughtUpTracker::roster(const dannan::RosterChange& change) {
  Withdrawal withdrawal{*this};
  Lock lock(_mutex);
  if (!_active || change.node.id == _services.context.identity().id()) return;
  const auto found = _peers.find(change.node.id);
  if (change.kind == dannan::RosterChange::Kind::left) {
    if (found == _peers.end()) return;
    auto& peer = found->second;
    forget_locked(peer);
    for (auto& [_, pending] : _pending) pending.awaiting.erase(change.node.id);
    if (_services.context.nodes().members().contains(change.node.id)) {
      // Still a member: a holder this node cannot hear, not one that has gone (absence is no leave).
      peer.active = false;
      unheard_locked(peer);
      peer.stale = true;
      peer.again = false;
      peer.backoff = std::chrono::milliseconds(0);
    } else {
      for (auto& [_, pending] : _pending) {
        pending.holders.erase(change.node.id);
        pending.fresh.erase(change.node.id);
      }
      _peers.erase(found);
    }
    settle_locked();
    return;
  }
  if (found == _peers.end()) {
    schedule_locked(add_peer_locked(change.node), true);
    settle_locked();
    return;
  }
  auto& peer = found->second;
  if (!peer.active) {
    // An unheard member is back: asked now, and owed to every fresh query standing.
    peer.record = change.node;
    peer.advertised = change.node.advert_u64(_services.generation_advert);
    peer.active = true;
    peer.stale = true;
    peer.holds = true;
    peer.unhandled = false;
    weigh_locked(peer);
    schedule_locked(peer, true);
    for (auto& [_, pending] : _pending) {
      if (pending.freshness != Freshness::fresh) continue;
      pending.holders.insert(change.node.id);
      pending.awaiting[change.node.id] = peer.asked_round;
    }
    settle_locked();
    return;
  }
  peer.record = change.node;
  // A dropped notice is caught here: the peer's generation advert moved.
  const auto advertised = change.node.advert_u64(_services.generation_advert);
  if (advertised != peer.advertised) {
    peer.advertised = advertised;
    peer.stale = true;
    peer.holds = true;
    schedule_locked(peer, false);
  }
  weigh_locked(peer);
}

void CaughtUpTracker::members_moved() {
  Withdrawal withdrawal{*this};
  Lock lock(_mutex);
  if (!_active) return;
  members_locked();
  settle_locked();
}

void CaughtUpTracker::local_moved() {
  Withdrawal withdrawal{*this};
  Lock lock(_mutex);
  if (_active) settle_locked();
}

void CaughtUpTracker::floor_reached(const NodeId& id) {
  Withdrawal withdrawal{*this};
  Lock lock(_mutex);
  if (!_active) return;
  const auto found = _peers.find(id);
  if (found == _peers.end()) return;
  auto& peer = found->second;
  if (!peer.active) return;
  if (peer.asking) {
    // An ask owed to a fresh call made since this one began: replaced once the floor is passed.
    // A round older than the newest only: a cancelled ask's answer must not pass for its successor's.
    if (peer.again && peer.asked_round < _round) replace_locked(peer);
    return;
  }
  if (peer.stale || peer.again) ask_locked(peer);
}

void CaughtUpTracker::answered(const NodeId& id, uint64_t round, dannan::net::CallOutcome outcome) {
  Withdrawal withdrawal{*this};
  Lock lock(_mutex);
  if (!_active) return;
  const auto found = _peers.find(id);
  if (found == _peers.end()) return;
  auto& peer = found->second;
  // An ask this one replaced, or one cancelled as the table was dropped.
  if (!peer.asking || peer.asked_round != round) return;
  peer.asking = false;
  peer.call.reset();
  bool answered = false;
  if (outcome.reply) {
    peer.unhandled = _services.unhandled && _services.unhandled(*outcome.reply);
    try {
      if (_services.not_open(*outcome.reply)) {
        peer.holds = false;
        peer.heads.reset();
      } else {
        peer.heads = _services.heads_of(*outcome.reply);
        peer.holds = true;
      }
      answered = true;
    } catch (const std::exception& error) {
      _logger.debug("caught-up ask of " + peer.record.host + " answered with no heads: " + error.what());
    }
  } else {
    _logger.debug("caught-up ask of " + peer.record.host + " failed: " + outcome.failure);
  }
  weigh_locked(peer);
  ended_locked(peer, round, answered);
  settle_locked();
}

void CaughtUpTracker::deadline_reached(uint64_t id) {
  Withdrawal withdrawal{*this};
  Lock lock(_mutex);
  settle_locked(id);
}

void CaughtUpTracker::stop() {
  {
    Lock lock(_hold->mutex);
    _hold->tracker = nullptr;
  }
  std::vector<std::shared_ptr<WatchGate>> gates;
  {
    Withdrawal withdrawal{*this};
    Lock lock(_mutex);
    if (_stopped) return;
    _stopped = true;
    for (auto& [_, pending] : _pending) {
      if (pending.deadline) pending.deadline->cancel();
      CaughtUpReport out;
      out.why = "the node is stopping";
      boost::asio::post(pending.executor, [done = std::move(pending.done), out = std::move(out)] { done(out); });
    }
    _pending.clear();
    for (auto& [_, watcher] : _watchers) gates.push_back(std::move(watcher.gate));
    _watchers.clear();
    deactivate_if_idle_locked();
  }
  // As unwatch(): a notice still queued is dropped, one running on another thread finishes first.
  for (auto& gate : gates) gate->close();
}

std::optional<HeadClock> CaughtUpTracker::held_by_all() {
  Withdrawal withdrawal{*this};
  Lock lock(_mutex);
  if (!_active || _stopped) return std::nullopt;
  // A member retired since the last roster event is no longer a holder.
  members_locked();
  against_locked();
  try {
    auto& replica = _services.space.replica();
    const auto& codec = *_services.space.codec();
    const auto clock_of = [&](const Hash256& hash) -> std::optional<HeadClock> {
      const auto held = replica.materialized(hash);
      if (!held) return std::nullopt;
      return codec.head_fields(held->state).clock;
    };
    auto least = clock_of(_covered_against);
    if (!least) return std::nullopt;
    // Every agreed member that may hold the space counts, unlike the caught-up rule: one drained or
    // stood down (departed) is away, not gone, and holds the sweep until it is retired (keep-both, case 12).
    for (const auto& [id, peer] : _peers) {
      const auto sweep = sweep_of(peer);
      if (sweep == Sweep::holds_nothing) continue;
      if (sweep == Sweep::unheard) return std::nullopt;
      HeadClock theirs;
      for (const auto& head : *peer.heads) {
        const auto clock = clock_of(head.hash);
        if (!clock) return std::nullopt;
        for (const auto& [author, sequence] : *clock) theirs[author] = std::max(theirs[author], sequence);
      }
      for (auto at = least->begin(); at != least->end();) {
        const auto found = theirs.find(at->first);
        if (found == theirs.end()) {
          at = least->erase(at);
          continue;
        }
        at->second = std::min(at->second, found->second);
        ++at;
      }
    }
    return least;
  } catch (const std::exception& error) {
    _logger.debug(std::string("the holders' clock could not be had: ") + error.what());
    return std::nullopt;
  }
}

CaughtUpTracker::Holding CaughtUpTracker::holding() {
  Withdrawal withdrawal{*this};
  Lock lock(_mutex);
  Holding out;
  if (!_active || _stopped) return out;
  members_locked();
  // As held_by_all(): a departed member holds the sweep too.
  for (const auto& [id, peer] : _peers) {
    if (sweep_of(peer) != Sweep::unheard) continue;
    out.members.push_back(id);
    if (peer.unheard_since && (!out.since || *peer.unheard_since < *out.since)) out.since = peer.unheard_since;
  }
  std::sort(out.members.begin(), out.members.end());
  if (out.since)
    out.held_for = std::max(std::chrono::milliseconds(0), std::chrono::duration_cast<std::chrono::milliseconds>(_services.time.now() - *out.since));
  return out;
}

CaughtUpTracker::Sweep CaughtUpTracker::sweep_of(const Peer& peer) {
  // Never heard by this node: nothing is known of it.
  if (peer.record.incarnation == NodeId{}) return Sweep::unheard;
  const bool dagda = store::shows_dagda(peer.record);
  if (dagda) {
    const auto forms = peer.record.advert_u64(forms_advert).value_or(0);
    if (forms & forms_no_heads) return Sweep::holds_nothing;
    // A build before the form answers "not open" for a space its state holds, so no answer of its counts.
    if (!(forms & forms_keep_both)) return Sweep::unheard;
  }
  // No Dagda there holds nothing; a Dagda with heads off that does not say it holds none may.
  if (peer.unhandled) return dagda ? Sweep::unheard : Sweep::holds_nothing;
  if (!peer.holds) return Sweep::holds_nothing;
  return peer.heads ? Sweep::heard : Sweep::unheard;
}

void CaughtUpTracker::weigh_locked(Peer& peer) {
  if (sweep_of(peer) != Sweep::unheard)
    peer.unheard_since.reset();
  else if (!peer.unheard_since)
    peer.unheard_since = _services.time.now();
}

void CaughtUpTracker::unheard_locked(Peer& peer) {
  peer.heads.reset();
  weigh_locked(peer);
}

// ---- The table --------------------------------------------------------------

void CaughtUpTracker::activate_locked() {
  if (_active) return;
  _active = true;
  _told.reset();
  _covered.clear();
  const auto self = _services.context.identity().id();
  for (const auto& record : _services.context.nodes().active())
    if (record.id != self) schedule_locked(add_peer_locked(record), true);
  members_locked();
  // Posted, not run here: this notice runs inside the watch's gate, and withdraw_retired() closes that
  // gate under the hold, so the hold is never taken inside it.
  _space_watch = _services.space.watch(_executor, [hold = _hold, executor = _executor, noticed = _services.noticed](HeadMoved) {
    if (noticed) noticed();
    boost::asio::post(executor, [hold] { through(hold, [](CaughtUpTracker& tracker) { tracker.local_moved(); }); });
  });
}

void CaughtUpTracker::deactivate_if_idle_locked() {
  if (!_active || !_watchers.empty() || !_pending.empty()) return;
  // Nobody wants the answer: nothing is kept or asked until somebody does.
  for (auto& [_, peer] : _peers) forget_locked(peer);
  _peers.clear();
  // Withdrawn once _mutex is released (withdraw_retired). A notice of it running before then posts a
  // local_moved() at worst, which settles again and finds nothing new.
  if (_space_watch) _retired.push_back(*_space_watch);
  _space_watch.reset();
  _told.reset();
  _covered.clear();
  _active = false;
}

void CaughtUpTracker::withdraw_retired() {
  std::vector<uint64_t> retired;
  {
    Lock lock(_mutex);
    retired.swap(_retired);
  }
  // Called also from this tracker's strand, under its hold: the hold, then the watch's gate, is the one
  // order (the notice takes no hold inside its gate). The space watch's notices run only on that
  // strand, so none runs on another thread and nothing here waits.
  for (const auto token : retired) _services.space.unwatch(token);
}

void CaughtUpTracker::forget_locked(Peer& peer) {
  if (peer.call) peer.call->cancel();
  if (peer.wait) peer.wait->cancel();
  peer.call.reset();
  peer.wait.reset();
  peer.asking = false;
}

CaughtUpTracker::Peer& CaughtUpTracker::add_peer_locked(const dannan::membership::NodeRecord& record) {
  auto& peer = _peers[record.id];
  peer.record = record;
  peer.advertised = record.advert_u64(_services.generation_advert);
  peer.active = true;
  weigh_locked(peer);
  return peer;
}

void CaughtUpTracker::members_locked() {
  const auto self = _services.context.identity().id();
  const auto members = _services.context.nodes().members();
  for (const auto& id : members) {
    if (id == self || _peers.contains(id)) continue;
    auto& peer = _peers[id];
    peer.record.id = id;
    peer.active = false;
    weigh_locked(peer);
  }
  // Retired: out of the agreed roster, so no longer a holder.
  for (auto at = _peers.begin(); at != _peers.end();) {
    if (at->second.active || members.contains(at->first)) {
      ++at;
      continue;
    }
    forget_locked(at->second);
    for (auto& [_, pending] : _pending) {
      pending.awaiting.erase(at->first);
      pending.holders.erase(at->first);
      pending.fresh.erase(at->first);
    }
    at = _peers.erase(at);
  }
}

std::set<NodeId> CaughtUpTracker::departed_locked() const {
  const auto partition = _services.context.nodes().partition();
  return {partition.departed.begin(), partition.departed.end()};
}

void CaughtUpTracker::schedule_locked(Peer& peer, bool force) {
  if (!peer.active) return;
  if (peer.asking) {
    peer.again = true;
    return;
  }
  const auto now = _services.time.now();
  const auto floor = peer.last_asked + _services.min_interval;
  if (force || peer.last_asked == dannan::contract::TimePoint{} || now >= floor) {
    ask_locked(peer);
    return;
  }
  // Under the floor: one wait, armed only while an ask is owed.
  if (peer.wait && !peer.wait->over()) return;
  peer.wait = TimeWait::start(_executor, _services.time, floor,
                              [hold = _hold, id = peer.record.id] { through(hold, [&id](CaughtUpTracker& tracker) { tracker.floor_reached(id); }); });
}

void CaughtUpTracker::owe_locked(Peer& peer) {
  // The ask in flight began before the call and cannot serve it, and one sent into a cut since healed
  // would hold the call to its own deadline (caught_up_call). It is replaced, at most once per
  // min_interval, so a storm of calls still asks a peer at most twice.
  peer.again = true;
  const auto floor = peer.last_asked + _services.min_interval;
  if (_services.time.now() >= floor) {
    replace_locked(peer);
    return;
  }
  if (peer.wait && !peer.wait->over()) return;
  peer.wait = TimeWait::start(_executor, _services.time, floor,
                              [hold = _hold, id = peer.record.id] { through(hold, [&id](CaughtUpTracker& tracker) { tracker.floor_reached(id); }); });
}

void CaughtUpTracker::replace_locked(Peer& peer) {
  // The old ask's answer carries its round and is dropped by answered(); the new one serves every
  // call waiting on either.
  forget_locked(peer);
  ask_locked(peer);
}

void CaughtUpTracker::ask_locked(Peer& peer) {
  if (peer.wait) peer.wait->cancel();
  peer.wait.reset();
  peer.asking = true;
  peer.again = false;
  peer.stale = false;
  peer.asked_round = _round;
  peer.last_asked = _services.time.now();
  ++_asks;
  try {
    peer.call =
        _services.ask(peer.record, _services.call_deadline, _executor, [hold = _hold, id = peer.record.id, round = _round](dannan::net::CallOutcome outcome) {
          through(hold, [&](CaughtUpTracker& tracker) { tracker.answered(id, round, std::move(outcome)); });
        });
  } catch (const std::exception& error) {
    _logger.debug("caught-up ask of " + peer.record.host + " not sent: " + error.what());
    peer.asking = false;
    ended_locked(peer, _round, false);
  }
}

void CaughtUpTracker::ended_locked(Peer& peer, uint64_t round, bool answered) {
  peer.asked_once = true;
  const auto& id = peer.record.id;
  for (auto& [_, pending] : _pending) {
    const auto awaiting = pending.awaiting.find(id);
    if (awaiting == pending.awaiting.end() || round < awaiting->second) continue;
    // A fresh query waits on through a failed ask, for the retry, by its deadline.
    if (pending.freshness == Freshness::fresh && !answered) continue;
    pending.awaiting.erase(awaiting);
    if (pending.freshness != Freshness::fresh) continue;
    if (!peer.holds)
      pending.holders.erase(id);
    else
      pending.fresh.emplace(id, *peer.heads);
  }
  if (answered) {
    peer.backoff = std::chrono::milliseconds(0);
    if (peer.again) schedule_locked(peer, false);
    return;
  }
  // Unheard: asked again on a doubling backoff while it stays active, the one timer that runs
  // when no event does; at once when a call made since this ask began is owed one.
  unheard_locked(peer);
  peer.stale = true;
  if (peer.again) {
    schedule_locked(peer, false);
    return;
  }
  peer.backoff = peer.backoff.count() == 0 ? _services.retry_first : std::min(peer.backoff * 2, _services.retry_most);
  peer.wait = TimeWait::start(_executor, _services.time, _services.time.now() + peer.backoff,
                              [hold = _hold, id] { through(hold, [&id](CaughtUpTracker& tracker) { tracker.floor_reached(id); }); });
}

// ---- The answer -------------------------------------------------------------

bool CaughtUpTracker::covered_locked(const Acceptance& head) {
  if (head.hash == _covered_against) return true;
  if (const auto found = _covered.find(head.hash); found != _covered.end()) return found->second;
  bool covered = false;
  try {
    auto& replica = _services.space.replica();
    covered = replica.history_is_ancestor(head.hash, _covered_against);
    if (!covered) {
      // Not an ancestor, but the committed head may hold every mutation it does (a fold
      // elsewhere, the same commits merged on two paths): compared by clock.
      const auto theirs = replica.materialized(head.hash);
      const auto mine = replica.materialized(_covered_against);
      if (theirs && mine) {
        const auto& codec = *_services.space.codec();
        const auto their_clock = codec.head_fields(theirs->state).clock;
        const auto my_clock = codec.head_fields(mine->state).clock;
        covered = !their_clock.empty() && std::all_of(their_clock.begin(), their_clock.end(), [&](const auto& entry) {
          const auto at = my_clock.find(entry.first);
          return at != my_clock.end() && at->second >= entry.second;
        });
      }
    }
  } catch (const std::exception& error) {
    _logger.debug(std::string("caught-up comparison failed: ") + error.what());
    covered = false;
  }
  _covered.emplace(head.hash, covered);
  if (!covered && _services.behind)
    boost::asio::post(_executor, [hold = _hold, head] { through(hold, [&head](CaughtUpTracker& tracker) { tracker._services.behind(head); }); });
  return covered;
}

void CaughtUpTracker::compare_locked(const NodeId& peer, const std::vector<Acceptance>& heads, CaughtUpReport& report, size_t& covered) {
  ++report.peers_compared;
  bool all = true;
  for (const auto& head : heads) {
    if (covered_locked(head)) continue;
    all = false;
    report.behind.push_back({peer, {head.generation, head.hash}});
  }
  if (all) ++covered;
}

CaughtUpReport CaughtUpTracker::report_locked(const Pending* fresh) { return _majority ? majority_report_locked(fresh) : holders_report_locked(fresh); }

const std::vector<Acceptance>* CaughtUpTracker::heads_locked(const NodeId& id, const Peer& peer, const Pending* fresh) const {
  if (!fresh) return peer.heads ? &*peer.heads : nullptr;
  const auto found = fresh->fresh.find(id);
  return found == fresh->fresh.end() ? nullptr : &found->second;
}

CaughtUpReport CaughtUpTracker::majority_report_locked(const Pending* fresh) {
  against_locked();
  CaughtUpReport out;
  out.at = {_covered_generation, _covered_against};
  // The set a majority write counts (Exchange::majority_nodes): any other, and the two majorities
  // need not meet, so a node could be whole without a write that was acknowledged.
  const auto self = _services.context.identity().id();
  const auto members = _services.context.nodes().members();
  const bool counted = members.empty() || members.contains(self);
  size_t covered = 0;
  for (const auto& id : members) {
    if (id == self) continue;
    const auto found = _peers.find(id);
    if (found == _peers.end()) {
      out.unheard.push_back(id);
      continue;
    }
    const auto& peer = found->second;
    if (const auto* heads = heads_locked(id, peer, fresh)) {
      compare_locked(id, *heads, out, covered);
      continue;
    }
    // One that answered that the space is not open there was heard. It covers nothing all the same.
    const bool not_open = peer.active && !peer.holds && !(fresh && fresh->awaiting.contains(id));
    if (!not_open) out.unheard.push_back(id);
  }
  out.caught_up = 2 * (covered + (counted ? 1 : 0)) > std::max<size_t>(members.size(), 1);
  return out;
}

CaughtUpReport CaughtUpTracker::holders_report_locked(const Pending* fresh) {
  against_locked();
  CaughtUpReport out;
  out.at = {_covered_generation, _covered_against};
  const auto departed = departed_locked();
  size_t holders = 0;
  size_t heard = 0;
  size_t covered = 0;
  bool active_unheard = false;
  for (const auto& [id, peer] : _peers) {
    if (!peer.holds || (fresh && !fresh->holders.contains(id))) continue;
    const auto* heads = heads_locked(id, peer, fresh);
    if (!heads) out.unheard.push_back(id);
    // One that stopped in an orderly way is named, and holds nothing back.
    if (departed.contains(id)) continue;
    ++holders;
    if (heads) {
      ++heard;
      compare_locked(id, *heads, out, covered);
    } else {
      active_unheard = active_unheard || peer.active;
    }
  }
  // This node is counted among the holders, and heard.
  out.caught_up = !active_unheard && 2 * (heard + 1) > holders + 1 && out.behind.empty();
  return out;
}

bool CaughtUpTracker::settled_locked() const {
  return std::all_of(_peers.begin(), _peers.end(), [](const auto& entry) { return !entry.second.active || entry.second.asked_once; });
}

void CaughtUpTracker::against_locked() {
  const auto committed = _services.space.replica().committed();
  if (committed.hash == _covered_against) return;
  _covered.clear();
  _covered_against = committed.hash;
  _covered_generation = committed.generation;
}

void CaughtUpTracker::settle_locked(std::optional<uint64_t> due) {
  if (_stopped) return;
  for (auto at = _pending.begin(); at != _pending.end();) {
    auto& pending = at->second;
    const bool late = due && *due == at->first;
    std::optional<CaughtUpReport> answer;
    if (pending.freshness == Freshness::table) {
      if (late || pending.awaiting.empty()) answer = report_locked(nullptr);
    } else {
      // Fresh waits, by its deadline, for the rule to hold over what was answered after the call:
      // this node's own head moving can make it hold.
      auto report = report_locked(&pending);
      if (late || report.caught_up) answer = std::move(report);
    }
    if (!answer) {
      ++at;
      continue;
    }
    if (pending.deadline) pending.deadline->cancel();
    post_locked(pending.executor, std::move(pending.done), std::move(*answer));
    at = _pending.erase(at);
  }
  if (!_watchers.empty() && settled_locked()) {
    auto report = report_locked(nullptr);
    if (!_told || *_told != report.caught_up) {
      _told = report.caught_up;
      for (const auto& [_, watcher] : _watchers) post_locked(watcher.executor, watcher.notice, report, watcher.gate);
    }
  }
  deactivate_if_idle_locked();
}

void CaughtUpTracker::post_locked(const boost::asio::any_io_executor& executor, Answer answer, CaughtUpReport report, std::shared_ptr<WatchGate> gate) {
  boost::asio::post(_executor, [hold = _hold, executor, answer = std::move(answer), report = std::move(report), gate = std::move(gate)] {
    if (report.caught_up)
      through(hold, [&report](CaughtUpTracker& tracker) {
        try {
          tracker._services.space.follow(report.at);
        } catch (const std::exception& error) {
          tracker._logger.debug(std::string("caught-up view did not follow: ") + error.what());
        }
      });
    // Off the strand and every lock: the gate is taken by the delivery alone.
    boost::asio::post(executor, [answer, report, gate] {
      if (gate)
        gate->run([&] { answer(report); });
      else
        answer(report);
    });
  });
}

}  // namespace dagda::heads
