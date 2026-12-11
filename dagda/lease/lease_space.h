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

#include "dagda/heads/codec.h"
#include "dagda/heads/record.h"
#include "dagda/heads/space.h"
#include "dagda/lease/lease.h"
#include "dagda/lease/lease_table.h"

namespace dagda::lease {

/// The head of a lease scope's space, as the codec decodes it: the whole table of the scope's
/// lease records, inline, with no tree.
struct LeaseHead {
  /// The space's floor: 1 for every head but genesis, which alone has zero.
  uint32_t floor = 1;
  /// Per author, the highest commit sequence this head has seen.
  heads::HeadClock clock;
  /// The heads a merge folded in: the secondary's hash on a merge commit, empty on a commit of
  /// this node's own.
  std::vector<heads::Hash256> merge_parents;
  /// One entry per lease held. A release takes its entry out.
  LeaseTable table;
  /// The highest epoch any release ended at, whatever its name; it only rises. A name with no entry
  /// reads as released here, and the next grant of it goes past.
  uint64_t epoch_floor = 0;
  /// Whether the head was read in the form before dots, whose table keeps releases and which has no
  /// epoch floor. It is written back in that form, as replay is by hash; every commit and every
  /// fold writes the new one.
  bool old_form = false;
  /// Field-wise equality.
  bool operator==(const LeaseHead&) const = default;
};

/// What a join's attempt found: the head as the join left it, or as it stood when the join changed
/// nothing. Filled on every attempt; the last is what is left. Hand one to LeaseSpace::join and
/// read it after the commit ends.
struct LeaseJoin {
  /// The head after the attempt. Null until an attempt has run.
  std::shared_ptr<const LeaseHead> head;
};

/// A join that would change nothing: the record already stands at or above the proposal in the
/// lease order, so nothing is committed. Thrown from the mutation's edit, which ends the
/// mutation; the caller catches it and reads the record as it stands.
class JoinChangesNothing final : public std::runtime_error {
 public:
  /// Constructs it with the message saying which lease already stood.
  using std::runtime_error::runtime_error;
};

/// A name with no record, proposed for while the table has no room for it (LeaseSpace::has_room):
/// nothing is committed. Taking over, releasing and reading a lease the table holds still work. Thrown from
/// the mutation's edit.
class LeaseTableFull final : public std::runtime_error {
 public:
  /// Constructs it with the message naming the bound.
  using std::runtime_error::runtime_error;
};

/// A lease scope's head space owner (D5, TODO/2026-11-23-head-backed-leases.md): its own owner,
/// not the register map's, because the lease order (the higher epoch, then the earlier claim,
/// then the lower node id) is not the register map's (stamp, node id). Under (stamp, node id) a
/// concurrent claim at a lower epoch with a later stamp would win, and a stale holder would
/// stand again.
///
/// The state is a LeaseTable, one entry per lease held, and the merge of two heads is fold(): a
/// pure function of the two (H8), so every reconciler of a pair mints the same commit. No tree:
/// the head carries the whole table, and a delta carries the records that changed.
///
/// An entry carries the dot of the commit that granted it. One side's entry that the other lacks
/// survives unless the other's clock covers that dot: that side saw the grant and let it go. So a
/// release takes its entry out at once, and the table's size follows the leases held.
///
/// Stateless, so thread-safe; every call waits on nothing.
class LeaseSpace {
 public:
  /// The space's spec under `name` (the node's lease records are in "lease"): the lease codec, the
  /// lease merge, `policy` for placement (every node by default), no tree, majority commits
  /// (SpaceSpec::majority: a claim outlives its holder), and the founding state, an empty table,
  /// so every founder builds the same commit.
  static heads::SpaceSpec spec(std::string name, heads::Policy policy = heads::Policy::every_node());
  /// The codec of a lease space's heads and deltas, one for the process.
  static const std::shared_ptr<const heads::Codec>& codec();
  /// The merge of two lease heads: fold(), and nothing else (no base, no clock of the merging
  /// node's). One for the process.
  static const std::shared_ptr<const heads::Merge>& merge();
  /// The leases one table may hold when a new name is taken. A fold may pass it, as each side of a
  /// split kept to its own; no new name is then taken until enough are released.
  static constexpr size_t max_leases = 65536;
  /// The bytes of entries one table may hold when a new name is taken: 16 MiB. A head carries the
  /// whole table in one message of at most 128 MiB, and the count alone would let the longest names
  /// pass that. A fold holds at most the sum of its sides, so the sides of a split up to seven ways
  /// fold into a head that can still be sent.
  static constexpr size_t max_table_bytes = size_t{16} << 20;
  /// What an entry counts for against max_table_bytes beside its name: no less than it encodes to.
  static constexpr size_t entry_bytes = 96;
  /// Whether `table` may take `name`, which it does not hold: within max_leases and max_table_bytes
  /// with the name added. Walks the table.
  static bool has_room(const LeaseTable& table, const std::string& name);
  /// A mutation that writes `proposed` under `name`; when `joined` is given, each attempt fills it
  /// with the head as it then stands.
  ///
  /// A claim (a holder named) is granted when no entry of the name stands at the proposal's epoch or
  /// above. The grant's epoch is the greatest of the proposal's, one past the entry's, one past what
  /// the entry's `passed` says, and one past the epoch floor: past every epoch this head has seen the
  /// name at. So one store never grants itself an epoch twice. Two nodes that have not seen each
  /// other's grants may grant the same epoch, and so may a node whose store was lost or put back
  /// from a copy; a fence tells the grants apart by GrantId (EpochFence).
  ///
  /// A release (no holder) takes the entry out when it stands below the proposal's epoch, and raises
  /// the epoch floor to at least one past it.
  ///
  /// Throws std::invalid_argument at once for an empty name or one past max_lease_name. The edit
  /// throws JoinChangesNothing when neither applies and LeaseTableFull for a new name in a full
  /// table; nothing is then committed.
  static heads::MutationFactory join(std::string name, const Lease& proposed, std::shared_ptr<LeaseJoin> joined = nullptr);
  /// The fold of two heads, whichever is given first. Per name: one entry of one grant is kept; else
  /// an entry survives when the other side's clock does not cover its dot (one with no dot, when its
  /// epoch is past the other side's floor), and of two survivors the lease order's is kept. The
  /// kept entry is marked (`passed`) when the other side knows the name to have reached its epoch or
  /// past it: by its own entry there, or by its floor when it holds none. No
  /// entry's epoch changes. merge_parents is left empty.
  static LeaseHead fold(const LeaseHead& a, const LeaseHead& b);
  /// What `name` reads as in `head`: its lease; a release at the epoch floor when there is no entry;
  /// none when nothing was ever released either.
  static std::optional<Lease> standing(const LeaseHead& head, const std::string& name);
  /// What `name` reads as in the fold of two heads, without folding the rest.
  static std::optional<Lease> standing(const LeaseHead& a, const LeaseHead& b, const std::string& name);
  /// The head in a lease space's `state`. The state must be one this owner's codec or merge
  /// made; any other is undefined.
  static const LeaseHead& head_of(const heads::State& state);
};

}  // namespace dagda::lease
