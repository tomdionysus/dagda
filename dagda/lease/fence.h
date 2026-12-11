//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <optional>
#include <string>

#include "dagda/heads/clock.h"
#include "dagda/lease/lease.h"
#include "dannan/contract/thread_safety.h"

// The epoch fence (plan, "Store: leases and claimed collections"; requirement
// E9, new: Macha never checks one). Every action taken under a lease carries
// the lease's epoch, and the receiver refuses one lower than the highest it
// knows for that lease. Two holders can coexist for one absence window; the
// fence is what keeps the stale one from acting.
//
// An epoch with its GrantId names one grant. An epoch alone does not: two nodes
// that cannot reach each other may each be granted a name at the same one. Nor
// does an epoch with its holder: a node whose store was emptied or put back from
// a copy may grant itself an epoch again. So a receiver is given the grant where
// it has it, and admits one grant at an epoch. The checks by epoch alone admit
// an equal epoch whoever brings it.
namespace dagda::lease {

/// Who made a grant, beside its epoch: the store that committed it and the start it was committed
/// in. Both are drawn at random, so no two stores share one, nor two copies of one store.
struct GrantId {
  /// The author of the commit that granted the lease. Nil: not known.
  NodeId author{};
  /// The tag of the start it was committed in.
  heads::StartTag tag{};
  /// Field-wise equality.
  bool operator==(const GrantId&) const = default;
};

/// A receiver's answer to an action, as evidence: admitted or not, the
/// highest epoch the receiver knows for the lease, and why.
struct FenceDecision {
  /// Whether the action may go ahead.
  bool admitted = false;
  /// The highest epoch known once it was decided: the action's own when that is admitted.
  uint64_t highest = 0;
  /// Why, in words, admitted or not.
  std::string why;
};

/// The pure check: an action under `epoch` against the lease record the
/// receiver holds (none: anything is admitted).
FenceDecision fence(const std::optional<Lease>& known, uint64_t epoch);

/// An EpochFence's bound.
struct EpochFenceOptions {
  /// The lease names kept: names can come from peers, so past this the least
  /// recently admitted or observed is forgotten. Non-zero.
  size_t max_names = 1 << 20;
};

/// A receiver's fence over many leases: the highest epoch it has admitted or
/// seen in a record, per lease name. It forgets on restart; a receiver that
/// restarts raises it again from the records it holds (observe). A name evicted
/// past the bound is forgotten the same way, as a restart forgets it.
/// Thread-safe; waits on nothing.
class EpochFence {
 public:
  /// With the default bound on names.
  EpochFence() = default;
  /// Throws std::invalid_argument for a zero bound.
  explicit EpochFence(EpochFenceOptions options);

  /// Admits an action under `epoch` unless a higher one is known; an admitted
  /// epoch raises the floor.
  FenceDecision admit(const std::string& name, uint64_t epoch);
  /// Admits an action under the lease `grant` made at `epoch` unless a higher
  /// epoch is known, or the same one of another grant: the first grant known at an
  /// epoch, admitted or observed, is the only one admitted at it. A holder refused
  /// this way after a split is granted past that epoch at its next acquire().
  FenceDecision admit(const std::string& name, uint64_t epoch, const GrantId& grant);
  /// Raises the floor from a lease record this node holds (a takeover it has
  /// merged), before any action under it arrives. Give the record's grant where it
  /// is known; without it only the epoch is learnt. A release has none.
  void observe(const std::string& name, const Lease& lease, const GrantId& grant = {});
  /// The floor: empty for a lease nothing is known of.
  std::optional<uint64_t> highest(const std::string& name) const;
  /// The names kept, at most the bound.
  size_t size() const;

 private:
  struct Entry {
    uint64_t highest = 0;
    // The grant first known at `highest`; its author is nil when only the epoch was given.
    GrantId grant;
    std::list<std::string>::iterator recent;
  };

  // The entry for `name`, made the most recent, evicting the least recent past the bound.
  Entry& touch_locked(const std::string& name) DANNAN_REQUIRES(_mutex);

  const size_t _max_names = EpochFenceOptions{}.max_names;
  mutable dannan::contract::Mutex _mutex;
  std::map<std::string, Entry, std::less<>> _highest DANNAN_GUARDED_BY(_mutex);
  // Most recent first.
  std::list<std::string> _recent DANNAN_GUARDED_BY(_mutex);
};

}  // namespace dagda::lease
