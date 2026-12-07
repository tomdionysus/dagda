//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <compare>
#include <cstdint>
#include <optional>

#include "dagda/export.h"
#include "dannan/identity/node_id.h"
#include "dannan/net/codec.h"

// "Who is doing this", answered without consensus (plan, "Store: leases and
// claimed collections"; requirements E2, E7, E9). A lease is a record any
// node may write and every node merges the same way; it is a soft claim, not
// a lock: two holders can coexist for one absence window, and the epoch
// fence (fence.h) is what keeps the stale one from acting.
namespace dagda::lease {

/// Dannan's node id, which names a lease's holder.
using NodeId = dannan::identity::NodeId;

/// acquire(name, scope) -> {holder, epoch, since}.
struct DAGDA_EXPORT Lease {
  /// The node that claimed it; the zero id for a release.
  NodeId holder{};
  /// From 1. A takeover, or a holder's own re-claim, is epoch + 1.
  uint64_t epoch = 0;
  /// When the holder claimed it, on the holder's wall clock (unix ms).
  uint64_t since_unix_ms = 0;
  /// Field-wise comparison; the lease order is beats(), not this.
  auto operator<=>(const Lease&) const = default;
};

/// Whether a record says its holder let the lease go (a release): the zero node id, at the epoch
/// after the holder's, so it beats the holder's record and the next taker goes one past it. Its
/// form is any record's.
inline bool released(const Lease& lease) noexcept { return lease.holder == NodeId{}; }

/// The lease order: the higher epoch; within an epoch the earlier claim; then
/// the lower node id. A strict order on distinct leases.
DAGDA_EXPORT bool beats(const Lease& x, const Lease& y) noexcept;

/// The join of two replicas' records: the one that beats the other.
/// Commutative, associative and idempotent; an absent record is the bottom.
DAGDA_EXPORT Lease merge(const Lease& a, const Lease& b) noexcept;
/// As merge() above, where either record may be absent.
DAGDA_EXPORT std::optional<Lease> merge(const std::optional<Lease>& a, const std::optional<Lease>& b) noexcept;

/// The record's bytes: holder (16 bytes), epoch (u64), since (u64), as Macha's
/// claim is written; an optional one is a flag byte (0 or 1) before it.
DAGDA_EXPORT void encode(dannan::net::Writer& writer, const Lease& lease);
/// Reads a record encode() wrote.
DAGDA_EXPORT Lease decode_lease(dannan::net::Reader& reader);
/// Writes an optional record: the flag byte, then the record when there is one.
DAGDA_EXPORT void encode(dannan::net::Writer& writer, const std::optional<Lease>& lease);
/// Reads an optional record encode() wrote. Throws dannan::net::DecodeError for a flag other than 0 or 1.
DAGDA_EXPORT std::optional<Lease> decode_optional_lease(dannan::net::Reader& reader);

}  // namespace dagda::lease
