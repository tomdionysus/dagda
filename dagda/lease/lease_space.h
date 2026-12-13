//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "dagda/export.h"
#include "dagda/heads/codec.h"
#include "dagda/heads/record.h"
#include "dagda/heads/space.h"
#include "dagda/lease/lease.h"
#include "dagda/lease/lease_table.h"

namespace dagda::lease {

/// The head of a lease scope's space, as the codec decodes it: the whole table of the scope's
/// lease records, inline, with no tree.
struct DAGDA_EXPORT LeaseHead {
  /// The space's floor: 1 for every head but genesis, which alone has zero.
  uint32_t floor = 1;
  /// Per author, the highest commit sequence this head has seen.
  heads::HeadClock clock;
  /// The heads a merge folded in: the secondary's hash on a merge commit, empty on a commit of
  /// this node's own.
  std::vector<heads::Hash256> merge_parents;
  /// One entry per lease name, merged per name by lease::merge.
  LeaseTable table;
  /// Field-wise equality.
  bool operator==(const LeaseHead&) const = default;
};

/// What a join's attempt found: the entry as the join left it, or as it stood when the join
/// changed nothing. Filled on every attempt; the last is what is left. Hand one to
/// LeaseSpace::join and read it after the commit ends.
struct DAGDA_EXPORT LeaseJoin {
  /// The entry under the joined name after the attempt: the merge of the parent's entry with the
  /// proposal. Empty until an attempt has run.
  std::optional<LeaseEntry> entry;
};

/// A join that would change nothing: the record already stands at or above the proposal in the
/// lease order, so nothing is committed. Thrown from the mutation's edit, which ends the
/// mutation; the caller catches it and reads the record as it stands.
class DAGDA_EXPORT JoinChangesNothing final : public std::runtime_error {
 public:
  /// Constructs it with the message saying which lease already stood.
  using std::runtime_error::runtime_error;
};

/// What an entry reads as: its lease, or none for no lease or a release that stands. A release
/// (a tombstone, `removed_unix_ms`) stands over the claim it was made after (`removed_unix_ms >=
/// since_unix_ms`); a claim made after the release, which is a newer epoch, reads again. Pure;
/// thread-safe; waits on nothing.
DAGDA_EXPORT std::optional<Lease> standing_lease(const LeaseEntry& entry);

/// A lease scope's head space owner (D5, TODO/2026-11-23-head-backed-leases.md): its own owner,
/// not the register map's, because the lease order (the higher epoch, then the earlier claim,
/// then the lower node id) is not the register map's (stamp, node id). Under (stamp, node id) a
/// concurrent claim at a lower epoch with a later stamp would win, and a stale holder would
/// stand again.
///
/// The state is a LeaseTable, one entry per lease name, and the merge of two heads is the
/// table's merge per name by lease::merge: commutative, associative and idempotent, a pure
/// function of the two heads (H8), so every reconciler of a pair mints the same commit. No tree:
/// the head carries the whole table, and a delta carries the records that changed.
///
/// Stateless, so thread-safe; every call waits on nothing.
class DAGDA_EXPORT LeaseSpace {
 public:
  /// The space's spec under `name` (the node's lease records are in "lease"): the lease codec, the
  /// lease merge, `policy` for placement (every node by default), no tree, majority commits
  /// (SpaceSpec::majority: a claim outlives its holder), and the founding state, an empty table,
  /// so every founder builds the same commit.
  static heads::SpaceSpec spec(std::string name, heads::Policy policy = heads::Policy::every_node());
  /// The codec of a lease space's heads and deltas, one for the process.
  static const std::shared_ptr<const heads::Codec>& codec();
  /// The merge of two lease heads: per name, lease::merge of the two entries and nothing else
  /// (no base, no clock of the merging node's). One for the process.
  static const std::shared_ptr<const heads::Merge>& merge();
  /// A mutation that joins `entry` into the one held under its name by the table's merge; when
  /// `joined` is given, each attempt fills it with the entry as it then stands. Throws
  /// std::invalid_argument at once for an entry with no name or one past max_lease_name; the
  /// edit throws JoinChangesNothing when the join changes nothing, and nothing is committed.
  /// Tombstones past LeaseEntryTraits::retention are swept by the same commit.
  static heads::MutationFactory join(LeaseEntry entry, std::shared_ptr<LeaseJoin> joined = nullptr);
  /// The head in a lease space's `state`. The state must be one this owner's codec or merge
  /// made; any other is undefined.
  static const LeaseHead& head_of(const heads::State& state);
};

}  // namespace dagda::lease
