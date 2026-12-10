//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>

#include "dagda/heads/record.h"
#include "dagda/lease/claimed_collection.h"
#include "dagda/lease/lease.h"
#include "dannan/net/codec.h"

// Named leases, one record per lease held: the table a lease space's head
// carries. How two heads' tables fold is the lease space's (lease_space.h),
// which judges a missing record by the heads' clocks; the collection's own
// merge knows no clock and is not used for it.
//
// An entry's bytes open with a format byte. Format 2: the name, the lease, a
// flag and the dot, then `passed`. Format 1, with no dot: the name, the
// optional lease, the tombstone; read so that a head written before format 2
// replays byte for byte.
namespace dagda::lease {

/// The longest lease name read, in bytes.
inline constexpr size_t max_lease_name = 4096;

/// One lease held: its name, the lease, and the commit that granted it.
struct LeaseEntry {
  /// The lease's name, the table's key.
  std::string name;
  /// The lease; none only in a record of format 1.
  std::optional<Lease> lease;
  /// Format 1's tombstone; nothing writes one now.
  uint64_t removed_unix_ms = 0;
  /// The commit that granted the lease. None in a record of format 1, which keeps none until its
  /// lease is next granted: two nodes giving it one each would undo a release at their fold.
  std::optional<heads::Dot> dot = std::nullopt;
  /// An epoch another holder may have had the name at, at or past this lease's own, on the other side
  /// of a split; zero for none. The holder's next acquire is granted past it.
  uint64_t passed = 0;
  /// Every field, in order.
  auto operator<=>(const LeaseEntry&) const = default;
};

/// What a ClaimedCollection asks of its record, for LeaseEntry.
struct LeaseEntryTraits {
  /// The record.
  using Record = LeaseEntry;
  /// Its key, the lease's name.
  using Key = std::string;
  /// The type of a second unique key, which a lease has none of.
  using DuplicateKey = std::string;

  /// The record's key.
  static const std::string& key_of(const LeaseEntry& entry) { return entry.name; }
  /// No fields beside the lease that the collection merges in groups.
  static constexpr std::tuple<> groups{};
  /// The record's lease.
  static const std::optional<Lease>& lease_of(const LeaseEntry& entry) { return entry.lease; }
  /// Puts the lease in the record.
  static void set_lease(LeaseEntry& entry, std::optional<Lease> lease) { entry.lease = lease; }
  /// The record's tombstone; zero for none.
  static uint64_t removed_unix_ms(const LeaseEntry& entry) { return entry.removed_unix_ms; }
  /// Sets the record's tombstone.
  static void set_removed_unix_ms(LeaseEntry& entry, uint64_t ms) { entry.removed_unix_ms = ms; }
  /// Names are the keys: there is nothing else to be unique.
  static std::optional<std::string> duplicate_key(const LeaseEntry&) { return std::nullopt; }
  /// Never asked: no two records are duplicates.
  static bool keeps(const LeaseEntry&, const LeaseEntry&) { return false; }
  /// Never asked: no two records are duplicates.
  static void lose(LeaseEntry&, const LeaseEntry&) {}
  /// Writes the record: in format 2 when it has a dot or `passed`, else in format 1. Throws
  /// std::invalid_argument for one of format 2 with no lease or with a tombstone.
  static void encode(dannan::net::Writer& writer, const LeaseEntry& entry);
  /// Throws dannan::net::DecodeError for another format, a bad flag, or a format 2 record that
  /// format 1 would have held.
  static LeaseEntry decode(dannan::net::Reader& reader);
  /// Writes a key.
  static void encode_key(dannan::net::Writer& writer, const std::string& name) { writer.string(name); }
  /// Reads a key; throws dannan::net::DecodeError past max_lease_name.
  static std::string decode_key(dannan::net::Reader& reader) { return reader.string(max_lease_name); }
  /// What a count may say, not what a table may hold: LeaseSpace::max_leases bounds the taking of a
  /// new name, and a decoder is bounded by the bytes it is given. A bound here would fail the fold
  /// of two sides that each kept to theirs.
  static constexpr uint32_t max_records = 1u << 31;
  /// How long ClaimedCollection::expired() leaves a tombstone of format 1.
  static constexpr std::chrono::milliseconds retention = std::chrono::hours(24 * 7);
};

/// The leases held, by name.
using LeaseTable = ClaimedCollection<LeaseEntryTraits>;

}  // namespace dagda::lease
