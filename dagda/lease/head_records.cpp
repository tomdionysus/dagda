//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/lease/head_records.h"

#include <boost/asio/post.hpp>
#include <exception>
#include <utility>

#include "dagda/detail/deadline.h"

namespace dagda::lease {

using dannan::contract::Lock;

namespace {

constexpr const char* node_stopping = "the node is stopping";
constexpr const char* join_late = "the deadline passed with the join still running; it may yet land, and reading the record will tell";
constexpr const char* bad_scope = "a lease scope holds no NUL";

bool valid_scope(const std::string& scope) { return scope.find('\0') == std::string::npos; }

}  // namespace

HeadLeaseRecords::HeadLeaseRecords(heads::Spaces& spaces, dannan::Time& time, heads::Policy policy)
    : _shared(std::make_shared<Shared>(spaces, policy)), _time(time) {
  // Opened now on every node, so every node holds every lease's record from the first commit on:
  // here, on the thread that opens the node, as its configured spaces are. Nothing reaches a
  // peer until the first read converges: a node opened in one part opens its store before its
  // Dannan node starts, and a converged read queued now would call the network while it starts
  // (TSan, 0.5.0's gate). Failing here leaves the open to the first read's refresh.
  try {
    (void)open_space(*_shared);
  } catch (const std::exception&) {
  }
}

heads::Space& HeadLeaseRecords::open_space(Shared& shared) {
  const auto name = space_name();
  if (auto* found = shared.spaces.find(shared.spaces.id_of(name))) return *found;
  return shared.spaces.open(LeaseSpace::spec(name, shared.policy));
}

void HeadLeaseRecords::refresh() const {
  auto shared = _shared;
  {
    Lock lock(shared->mutex);
    if (shared->refreshing) return;
    shared->refreshing = true;
  }
  const bool queued = shared->spaces.submit([shared] {
    // A refresh that fails leaves the view where it was: the next read asks again.
    try {
      if (!shared->spaces.stopping()) {
        const auto view = open_space(*shared).converged();
        if (view.state) forget_lost(*shared, LeaseSpace::head_of(view.state));
      }
    } catch (const std::exception&) {
    }
    Lock lock(shared->mutex);
    shared->refreshing = false;
  });
  if (!queued) {
    Lock lock(shared->mutex);
    shared->refreshing = false;
  }
}

std::optional<Lease> HeadLeaseRecords::read(const std::string& scope, const std::string& name) const {
  if (!valid_scope(scope)) return std::nullopt;
  refresh();
  auto* space = _shared->spaces.find(_shared->spaces.id_of(space_name()));
  if (!space) return std::nullopt;
  const auto view = space->current();
  if (!view || !view->state) return std::nullopt;
  const auto key = record_name(scope, name);
  auto lease = LeaseSpace::standing(LeaseSpace::head_of(view->state), key);
  if (lease) {
    Lock lock(_shared->mutex);
    if (const auto found = _shared->unconfirmed.find(key); found != _shared->unconfirmed.end() && found->second.holder == lease->holder) return std::nullopt;
  }
  return lease;
}

uint64_t HeadLeaseRecords::passed(const std::string& scope, const std::string& name) const {
  if (!valid_scope(scope)) return 0;
  auto* space = _shared->spaces.find(_shared->spaces.id_of(space_name()));
  if (!space) return 0;
  const auto view = space->current();
  if (!view || !view->state) return 0;
  const auto* entry = LeaseSpace::head_of(view->state).table.find(record_name(scope, name));
  return entry ? entry->passed : 0;
}

size_t HeadLeaseRecords::unconfirmed() const {
  Lock lock(_shared->mutex);
  return _shared->unconfirmed.size();
}

void HeadLeaseRecords::forget_lost(Shared& shared, const LeaseHead& head) {
  Lock lock(shared.mutex);
  std::erase_if(shared.unconfirmed, [&](const auto& claim) {
    const auto& [key, mine] = claim;
    const auto* entry = head.table.find(key);
    if (entry && entry->lease && entry->lease->holder == mine.holder) return false;
    // A view may lag this node's own commit: one that has not seen the grant says nothing of it.
    return !mine.dot || heads::clock_covers(head.clock, *mine.dot);
  });
}

LeaseRecords::Joined HeadLeaseRecords::commit_join(Shared& shared, const std::string& key, const Lease& proposed) {
  Joined out;
  try {
    auto& space = open_space(shared);
    // The proposal was made on this node's view, which may lag the record: one a peer committed
    // may not have folded here yet. So the record is brought up to date first, and a proposal
    // that does not account for another holder's lease at its epoch or above is not committed:
    // the record as it stands answers, and the caller's next try proposes from it. Two holders
    // at one epoch would leave a fence nothing to tell them apart by.
    try {
      const auto known = space.converged();
      if (known.state)
        if (const auto current = LeaseSpace::standing(LeaseSpace::head_of(known.state), key);
            current && !released(*current) && current->holder != proposed.holder && current->epoch >= proposed.epoch) {
          out.standing = current;
          return out;
        }
    } catch (const std::exception&) {
      // No converged view to check against: the join below folds with what this node holds.
    }
    auto joined = std::make_shared<LeaseJoin>();
    try {
      try {
        // The lease space's spec asks for a majority: this returns once one holds the commit.
        (void)space.mutate_delta(LeaseSpace::join(key, proposed, joined));
      } catch (const JoinChangesNothing&) {
        // The record already stands at or above the proposal: nothing committed. The head that
        // holds it is confirmed instead, so a claim of this node's that fell short of a majority
        // before is acknowledged now or not at all.
        (void)space.confirm_majority();
      }
    } catch (const heads::CommitNotReplicated& error) {
      // A release that falls short hides nothing: until a majority has it, the others see the
      // lease still held.
      if (!released(proposed)) {
        const auto* entry = joined->head ? joined->head->table.find(key) : nullptr;
        Lock lock(shared.mutex);
        shared.unconfirmed[key] = {proposed.holder, entry ? entry->dot : std::nullopt};
      }
      out.failure = error.what();
      return out;
    }
    {
      Lock lock(shared.mutex);
      shared.unconfirmed.erase(key);
    }
    // The record as it stands: what this node's head holds after the join, folded with the
    // newest head known, which may carry a peer's claim the order prefers. The converged view
    // can lag this node's own commit, so the two are joined.
    if (joined->head) out.standing = LeaseSpace::standing(*joined->head, key);
    try {
      const auto view = space.converged();
      if (view.state) {
        const auto& newest = LeaseSpace::head_of(view.state);
        out.standing = joined->head ? LeaseSpace::standing(*joined->head, newest, key) : LeaseSpace::standing(newest, key);
      }
    } catch (const std::exception&) {
      // What this node committed still stands; the fold is the next read's.
    }
  } catch (const std::exception& error) {
    out.failure = error.what();
  }
  return out;
}

void HeadLeaseRecords::join(const std::string& scope, const std::string& name, const Lease& proposed, std::chrono::milliseconds deadline,
                            boost::asio::any_io_executor executor, JoinDone done) {
  // Whichever comes first, the commit's end or the deadline, answers; the other is dropped.
  auto deadline_of = detail::Deadline::make();
  auto shared_done = std::make_shared<JoinDone>(std::move(done));
  const auto answer = [deadline_of, shared_done, executor](Joined value) {
    if (!deadline_of->answer()) return;
    boost::asio::post(executor, [shared_done, value = std::move(value)] { (*shared_done)(value); });
  };
  const auto failed = [answer](const char* why) {
    Joined out;
    out.failure = why;
    answer(std::move(out));
  };
  if (!valid_scope(scope)) return failed(bad_scope);
  auto shared = _shared;
  if (!shared->spaces.submit([shared, key = record_name(scope, name), proposed, deadline_of, answer, failed] {
        if (deadline_of->answered()) return;
        if (shared->spaces.stopping()) return failed(node_stopping);
        answer(commit_join(*shared, key, proposed));
      }))
    return failed(node_stopping);
  // At the deadline the wait has already answered for itself: it posts the failure directly.
  deadline_of->arm(_time, deadline, [shared_done, executor] {
    Joined out;
    out.failure = join_late;
    boost::asio::post(executor, [shared_done, out = std::move(out)] { (*shared_done)(out); });
  });
}

}  // namespace dagda::lease
