//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/lease/head_records.h"

#include <atomic>
#include <boost/asio/post.hpp>
#include <exception>
#include <utility>

#include "dagda/detail/deadline.h"

namespace dagda::lease {

using dannan::contract::Lock;

namespace {

constexpr const char* node_stopping = "the node is stopping";
constexpr const char* join_late = "the deadline passed with the join still running; it may yet land, and reading the record will tell";

}  // namespace

HeadLeaseRecords::HeadLeaseRecords(heads::Spaces& spaces, dannan::Time& time, heads::Policy policy)
    : _shared(std::make_shared<Shared>(spaces, policy)), _time(time) {}

heads::Space& HeadLeaseRecords::open_space(Shared& shared, const std::string& scope) {
  const auto name = space_name(scope);
  if (auto* found = shared.spaces.find(shared.spaces.id_of(name))) return *found;
  return shared.spaces.open(LeaseSpace::spec(name, shared.policy));
}

void HeadLeaseRecords::refresh(const std::string& scope) const {
  auto shared = _shared;
  {
    Lock lock(shared->mutex);
    if (!shared->refreshing.insert(scope).second) return;
  }
  const bool queued = shared->spaces.submit([shared, scope] {
    // A refresh that fails leaves the view where it was: the next read asks again.
    try {
      if (!shared->spaces.stopping()) (void)open_space(*shared, scope).converged();
    } catch (const std::exception&) {
    }
    Lock lock(shared->mutex);
    shared->refreshing.erase(scope);
  });
  if (!queued) {
    Lock lock(shared->mutex);
    shared->refreshing.erase(scope);
  }
}

std::optional<Lease> HeadLeaseRecords::read(const std::string& scope, const std::string& name) const {
  refresh(scope);
  auto* space = _shared->spaces.find(_shared->spaces.id_of(space_name(scope)));
  if (!space) return std::nullopt;
  const auto view = space->current();
  if (!view || !view->state) return std::nullopt;
  const auto* entry = LeaseSpace::head_of(view->state).table.find(name);
  if (!entry) return std::nullopt;
  return standing_lease(*entry);
}

LeaseRecords::Joined HeadLeaseRecords::commit_join(Shared& shared, const std::string& scope, const std::string& name, const Lease& proposed) {
  Joined out;
  try {
    auto& space = open_space(shared, scope);
    auto joined = std::make_shared<LeaseJoin>();
    try {
      (void)space.mutate_delta(LeaseSpace::join(LeaseEntry{name, proposed, 0}, joined));
    } catch (const JoinChangesNothing&) {
      // The record already stands at or above the proposal: nothing committed.
    }
    // The record as it stands: what this node's head holds after the join, folded with
    // the newest head known, which may carry a peer's claim the order prefers. The
    // converged view can lag this node's own commit, so the two are joined.
    std::optional<LeaseEntry> standing = joined->entry;
    try {
      const auto view = space.converged();
      if (view.state)
        if (const auto* there = LeaseSpace::head_of(view.state).table.find(name)) standing = standing ? LeaseTable::merge(*standing, *there) : *there;
    } catch (const std::exception&) {
      // What this node committed still stands; the fold is the next read's.
    }
    if (standing) out.standing = standing_lease(*standing);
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
  const auto refused = [answer] {
    Joined out;
    out.failure = node_stopping;
    answer(std::move(out));
  };
  auto shared = _shared;
  if (!shared->spaces.submit([shared, scope, name, proposed, deadline_of, answer, refused] {
        if (deadline_of->answered()) return;
        if (shared->spaces.stopping()) {
          refused();
          return;
        }
        answer(commit_join(*shared, scope, name, proposed));
      })) {
    refused();
    return;
  }
  // At the deadline the wait has already answered for itself: `late` posts the failure directly.
  deadline_of->arm(_time, deadline, [shared_done, executor] {
    Joined out;
    out.failure = join_late;
    boost::asio::post(executor, [shared_done, out = std::move(out)] { (*shared_done)(out); });
  });
}

}  // namespace dagda::lease
