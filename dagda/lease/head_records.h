//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <boost/asio/any_io_executor.hpp>
#include <chrono>
#include <memory>
#include <optional>
#include <set>
#include <string>

#include "dagda/heads/space.h"
#include "dagda/heads/spaces.h"
#include "dagda/lease/keeper.h"
#include "dagda/lease/lease_space.h"
#include "dannan/context.h"
#include "dannan/contract/thread_safety.h"

namespace dagda::lease {

/// Lease records in head spaces (D5): one space per scope, named "lease/" and the scope, opened on first use
/// under `policy`, its records merged by the lease order on every node that holds it, so what a
/// node reads is cluster-wide once the heads have folded, and survives a restart. One per node;
/// the node's Context::Leases takes its records from here whenever the node has heads.
///
/// read() answers the space's current view and asks, without waiting, for the space to be
/// opened and brought to the newest head known, so a later read sees what the peers committed.
/// join() commits on the spaces' thread, as every space's work runs, and answers on the caller's
/// executor, never inline, by its deadline. Thread-safe.
class HeadLeaseRecords final : public LeaseRecords {
 public:
  /// Records over the node's `spaces`, each scope's space opened under `policy` (every node by
  /// default). `spaces` and `time` (the node's timer, which bounds a join's deadline) outlive
  /// this, and every job it queued runs before `spaces` goes: Spaces::stop() runs what is queued.
  HeadLeaseRecords(heads::Spaces& spaces, dannan::Time& time, heads::Policy policy = heads::Policy::every_node());

  /// The lease `name` in `scope` as this node's current view of the scope's space holds it:
  /// empty when the space is not open here yet, the name has no record, or a release stands
  /// over its claim (standing_lease). Queues, at most one at a time per scope, the space's open
  /// and a converged read on the spaces' thread, so a later read sees the newest head the peers
  /// hold; a refresh that fails leaves the view where it was. Waits on nothing; thread-safe.
  std::optional<Lease> read(const std::string& scope, const std::string& name) const override;
  /// Joins `proposed` into the record of `name` in `scope` by the lease order, committing on
  /// the spaces' thread (the space opened first if it is not), and answers on `executor`, never
  /// inline. Joined::standing is the record as it then stands: this node's head after the join
  /// folded with the newest head known, which may carry a peer's claim the order prefers. A join
  /// the record already stands at or above commits nothing and answers the record. `failure` is
  /// set, and nothing is known to be written, when the node is stopping, the commit threw, or
  /// `deadline` (on the node's timer) passed first; in the last case the join may yet land, and
  /// reading the record will tell. Thread-safe.
  void join(const std::string& scope, const std::string& name, const Lease& proposed, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
            JoinDone done) override;

  /// The name of the head space a scope's records live in: "lease/" and the scope ("lease/test" for "test").
  static std::string space_name(const std::string& scope) { return "lease/" + scope; }

 private:
  // What the queued jobs hold, so none reaches this object after it goes.
  struct Shared {
    Shared(heads::Spaces& spaces_in, heads::Policy policy_in) : spaces(spaces_in), policy(policy_in) {}
    heads::Spaces& spaces;
    const heads::Policy policy;
    dannan::contract::Mutex mutex;
    // Scopes whose open-and-refresh is queued: one at a time each.
    std::set<std::string> refreshing DANNAN_GUARDED_BY(mutex);
  };

  // The scope's space, opened if it is not. On the spaces' thread. Throws what open throws.
  static heads::Space& open_space(Shared& shared, const std::string& scope);
  static Joined commit_join(Shared& shared, const std::string& scope, const std::string& name, const Lease& proposed);
  void refresh(const std::string& scope) const;

  const std::shared_ptr<Shared> _shared;
  dannan::Time& _time;
};

}  // namespace dagda::lease
