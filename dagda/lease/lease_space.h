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

// A lease scope's head space (D5, TODO/2026-11-23-head-backed-leases.md): its own
// owner, not the register map's, because the lease order is not (stamp, node id). The
// state is a LeaseTable, one entry per lease name, and the merge of two heads is the
// table's merge per name by lease::merge: a pure function of the two heads (H8). No
// tree: the head carries the whole table, and a delta carries the records that changed.
namespace dagda::lease {

// The head as the codec decodes it.
struct LeaseHead {
  // Zero only on genesis.
  uint32_t floor = 1;
  heads::HeadClock clock;
  std::vector<heads::Hash256> merge_parents;
  LeaseTable table;
  bool operator==(const LeaseHead&) const = default;
};

// What a join's attempt found: the entry as the join left it, or as it stood when the
// join changed nothing. Filled on every attempt; the last is what is left.
struct LeaseJoin {
  std::optional<LeaseEntry> entry;
};

// A join that would change nothing: the record already stands at or above the proposal,
// so nothing is committed. Thrown from the mutation's edit, which ends the mutation.
class JoinChangesNothing final : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// What an entry reads as: its lease, or none for no lease or a release that stands. A
// release (a tombstone) stands over the claim it was made after; a claim made after the
// release, which is a newer epoch, reads again. Pure.
std::optional<Lease> standing_lease(const LeaseEntry& entry);

// The owner. Stateless, so thread-safe; every call waits on nothing.
class LeaseSpace {
 public:
  // The codec, the merge and the founding (an empty table), under `name`.
  static heads::SpaceSpec spec(std::string name, heads::Policy policy = heads::Policy::every_node());
  static const std::shared_ptr<const heads::Codec>& codec();
  static const std::shared_ptr<const heads::Merge>& merge();
  // Joins `entry` into the one held under its name by the table's merge. Throws
  // std::invalid_argument at once for an entry with no name or one past
  // max_lease_name; the edit throws JoinChangesNothing when the join changes nothing.
  // Tombstones past LeaseEntryTraits::retention are swept by the same commit.
  static heads::MutationFactory join(LeaseEntry entry, std::shared_ptr<LeaseJoin> joined = nullptr);
  static const LeaseHead& head_of(const heads::State& state);
};

}  // namespace dagda::lease
