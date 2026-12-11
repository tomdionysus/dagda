//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <boost/asio/any_io_executor.hpp>
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "dagda/heads/space.h"
#include "dagda/heads/spaces.h"
#include "dagda/lease/keeper.h"
#include "dagda/lease/lease_space.h"
#include "dannan/context.h"
#include "dannan/contract/thread_safety.h"

namespace dagda::lease {

/// Lease records in a head space (D5): one space, "lease", that every node opens when it starts,
/// under `policy`, a record per scope and name merged by the lease order, so what a node reads is
/// cluster-wide once the heads have folded, and survives a restart. One per node; the node's
/// Context::Leases takes its records from here whenever the node has heads.
///
/// Why one space opened at start, not one per scope opened on first use: a space is held only by
/// the nodes that open it, so a node that had never touched a scope held none of its records, and
/// once the holder went no node had the lease; the next taker began again at epoch 1, beside the
/// old holder's epoch 1, and a fence could not tell them apart (the fenced-write example,
/// 2026-11-24). Per-scope placement (Lir's N5) waits for the replicas policy.
///
/// read() answers the space's current view and asks, without waiting, for the space to be
/// brought to the newest head known, so a later read sees what the peers committed.
/// join() commits on the spaces' thread, as every space's work runs, and answers on the caller's
/// executor, never inline, by its deadline. Thread-safe.
class HeadLeaseRecords final : public LeaseRecords {
 public:
  /// Records over the node's `spaces`, the lease space opened under `policy` (every node by
  /// default) by a job queued now on the spaces' thread. `spaces` and `time` (the node's timer,
  /// which bounds a join's deadline) outlive this, and every job it queued runs before `spaces`
  /// goes: Spaces::stop() runs what is queued.
  HeadLeaseRecords(heads::Spaces& spaces, dannan::Time& time, heads::Policy policy = heads::Policy::every_node());

  /// The lease `name` in `scope` as this node's current view of the lease space holds it: empty
  /// when the space is not open here yet, or the name has no record and nothing was ever released.
  /// A name with no record otherwise reads as released at the table's epoch floor
  /// (LeaseSpace::standing). Queues, at most one at a time, the space's open and a converged read
  /// on the spaces' thread, so a later read sees the newest head the peers hold; a refresh that
  /// fails leaves the view where it was. Waits on nothing; thread-safe.
  std::optional<Lease> read(const std::string& scope, const std::string& name) const override;
  /// The epoch the fold marked the record of `name` in `scope` with, or zero: LeaseEntry::passed as
  /// this node's current view holds it. Waits on nothing; thread-safe.
  uint64_t passed(const std::string& scope, const std::string& name) const override;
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

  /// How many of this node's claims stand here short of a majority: read() hides each until it is
  /// confirmed, and it is counted no longer once it is confirmed, or lost to another holder and this
  /// node has seen that. Waits on nothing; thread-safe.
  size_t unconfirmed() const;

  /// The name of the head space every lease record lives in: "lease".
  static std::string space_name() { return "lease"; }
  /// The key a lease's record has in the space: the scope, a NUL, then the name. A scope holds no
  /// NUL, so no two (scope, name) pairs share a key.
  static std::string record_name(const std::string& scope, const std::string& name) { return scope + std::string(1, '\0') + name; }

 private:
  // A claim of this node's short of a majority: its holder, and the commit that granted it (none
  // for a record in the form before dots).
  struct Unconfirmed {
    NodeId holder;
    std::optional<heads::Dot> dot;
  };

  // What the queued jobs hold, so none reaches this object after it goes.
  struct Shared {
    Shared(heads::Spaces& spaces_in, heads::Policy policy_in) : spaces(spaces_in), policy(policy_in) {}
    heads::Spaces& spaces;
    const heads::Policy policy;
    dannan::contract::Mutex mutex;
    // Whether an open-and-refresh is queued: one at a time.
    bool refreshing DANNAN_GUARDED_BY(mutex) = false;
    // Keys whose claim by this node stands here but did not reach a majority: read() hides this
    // node's own claim on them, so the keeper proposes again and the join confirms it, rather
    // than answering `held` for a record no other node may hold. Memory alone: a restart
    // forgets it, and the replicator will have offered the claim by then. A key goes when its
    // claim is confirmed or no longer stands (forget_lost), so the leases held bound the rest.
    std::map<std::string, Unconfirmed> unconfirmed DANNAN_GUARDED_BY(mutex);
  };

  // The lease space, opened if it is not. On the spaces' thread. Throws what open throws.
  static heads::Space& open_space(Shared& shared);
  // Drops every unconfirmed key whose claim `head` has seen and no longer holds.
  static void forget_lost(Shared& shared, const LeaseHead& head);
  static Joined commit_join(Shared& shared, const std::string& key, const Lease& proposed);
  void refresh() const;

  const std::shared_ptr<Shared> _shared;
  dannan::Time& _time;
};

}  // namespace dagda::lease
