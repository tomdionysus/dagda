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
      if (!shared->spaces.stopping()) (void)open_space(*shared).converged();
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
  return read_held(scope, name);
}

std::optional<std::chrono::milliseconds> HeadLeaseRecords::held_age() const {
  auto* space = _shared->spaces.find(_shared->spaces.id_of(space_name()));
  if (!space) return std::nullopt;
  return space->view_age();
}

std::optional<Lease> HeadLeaseRecords::read_held(const std::string& scope, const std::string& name) const {
  if (!valid_scope(scope)) return std::nullopt;
  auto* space = _shared->spaces.find(_shared->spaces.id_of(space_name()));
  if (!space) return std::nullopt;
  const auto view = space->current();
  if (!view || !view->state) return std::nullopt;
  const auto key = record_name(scope, name);
  const auto* entry = LeaseSpace::head_of(view->state).table.find(key);
  if (!entry) return std::nullopt;
  auto lease = standing_lease(*entry);
  if (lease) {
    Lock lock(_shared->mutex);
    if (const auto found = _shared->unconfirmed.find(key); found != _shared->unconfirmed.end() && found->second == lease->holder) return std::nullopt;
  }
  return lease;
}

LeaseRecords::Joined HeadLeaseRecords::commit_join(Shared& shared, const std::string& key, const Lease& proposed, dannan::contract::TimePoint by) {
  Joined out;
  try {
    auto& space = open_space(shared);
    // The proposal was made on this node's view, which may lag the record: one a peer committed
    // may not have folded here yet. So the record is brought up to date first, and a proposal
    // that does not account for another holder's lease at its epoch or above is not committed:
    // the record as it stands answers, and the caller's next try proposes from it. Two holders
    // at one epoch would leave a fence nothing to tell them apart by.
    std::optional<heads::SpaceView> known;
    if (!released(proposed)) {
      // A claim is made only on a view compared with a majority, the majority a claim is confirmed
      // by: the two share a node, so an epoch already given out is seen. This node's own records
      // cannot answer for that once it has been put back from an older copy. The read asks
      // nothing past `by`, so a peer that holds it answers here, as left out, by the deadline.
      auto read = space.converged_by_majority(by);
      if (!read.by_majority()) {
        out.failure = "the lease's record was compared with " + std::to_string(read.compared) + " of " + std::to_string(read.active) +
                      " members, and a claim needs " + std::to_string(read.needed());
        // Nothing was written: the claim was never offered.
        out.failed_as = Settled::refused;
        for (const auto& node : read.left_out) out.failure += "; not " + node.host + " (" + node.why + ")";
        return out;
      }
      known = std::move(read.view);
    } else {
      // A release needs no majority's view: it gives up only this node's own claim. Its read asks
      // nothing past `by`, so a peer that never answers cannot hold it past its deadline.
      try {
        known = space.converged_by_majority(by).view;
      } catch (const std::exception&) {
        // No converged view to check against: the join below folds with what this node holds.
      }
    }
    if (known && known->state)
      if (const auto* there = LeaseSpace::head_of(known->state).table.find(key))
        if (const auto current = standing_lease(*there); current && current->holder != proposed.holder && current->epoch >= proposed.epoch) {
          out.standing = current;
          return out;
        }
    auto joined = std::make_shared<LeaseJoin>();
    try {
      try {
        // The lease space's spec asks for a majority: this returns once one holds the commit.
        (void)space.mutate_delta(LeaseSpace::join(LeaseEntry{key, proposed, 0}, joined));
      } catch (const JoinChangesNothing&) {
        // The record already stands at or above the proposal: nothing committed. The head that
        // holds it is confirmed instead, so a claim of this node's that fell short of a majority
        // before is acknowledged now or not at all.
        (void)space.confirm_majority();
      }
    } catch (const heads::CommitNotReplicated& error) {
      // A claim no majority holds is not read as this node's. A release is not hidden: it gives up
      // only this node's claim, and hidden it left the record looking empty here, so every later
      // claim proposed epoch 1 beneath it and lost to it (2026-12-14).
      Lock lock(shared.mutex);
      if (released(proposed))
        shared.unconfirmed.erase(key);
      else
        shared.unconfirmed[key] = proposed.holder;
      out.failure = error.what();
      out.failed_as = Settled::short_of_majority;
      return out;
    }
    {
      Lock lock(shared.mutex);
      shared.unconfirmed.erase(key);
    }
    // The record as it stands: what this node's head holds after the join, folded with the
    // newest head known, which may carry a peer's claim the order prefers. The converged view
    // can lag this node's own commit, so the two are joined. Its read asks nothing past `by`: an
    // unbounded one waited survey_call on a peer that never answers, past the deadline, though the
    // claim had been compared and committed.
    std::optional<LeaseEntry> standing = joined->entry;
    try {
      const auto view = space.converged_by_majority(by).view;
      if (view.state)
        if (const auto* there = LeaseSpace::head_of(view.state).table.find(key)) standing = standing ? LeaseTable::merge(*standing, *there) : *there;
    } catch (const std::exception&) {
      // What this node committed still stands; the fold is the next read's.
    }
    if (standing) out.standing = standing_lease(*standing);
  } catch (const std::exception& error) {
    // Where it was thrown is not known here, so whether the claim was offered is not either.
    out.failure = error.what();
    out.failed_as = Settled::may_land;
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
  const auto failed = [answer](const char* why, Settled as) {
    Joined out;
    out.failure = why;
    out.failed_as = as;
    answer(std::move(out));
  };
  if (!valid_scope(scope)) return failed(bad_scope, Settled::invalid);
  auto shared = _shared;
  // Half the deadline for the claim's read: a read that cannot make the claim says why in time,
  // and the commit has the rest.
  const auto by = _time.source().now() + deadline / 2;
  if (!shared->spaces.submit([shared, key = record_name(scope, name), proposed, by, deadline_of, answer, failed] {
        if (deadline_of->answered()) return;
        if (shared->spaces.stopping()) return failed(node_stopping, Settled::refused);
        shared->running.fetch_add(1);
        struct Ended {
          Shared& shared;
          ~Ended() { shared.running.fetch_sub(1); }
        } const ended{*shared};
        answer(commit_join(*shared, key, proposed, by));
      }))
    return failed(node_stopping, Settled::refused);
  // At the deadline the wait has already answered for itself: it posts the failure directly.
  deadline_of->arm(_time, deadline, [shared_done, executor] {
    Joined out;
    out.failure = join_late;
    // The commit may still run, and land, after the answer.
    out.failed_as = Settled::may_land;
    boost::asio::post(executor, [shared_done, out = std::move(out)] { (*shared_done)(out); });
  });
}

}  // namespace dagda::lease
