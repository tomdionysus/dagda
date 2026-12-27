//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "dagda/export.h"
#include "dagda/store/object_id.h"
#include "dannan/identity/crypto.h"
#include "dannan/identity/node_id.h"
#include "dannan/net/codec.h"

// A head's record and everything about it that is the same for any owner
// (requirements H1, H2, H3, H5, H12): its identity and hash, its history entry,
// its certificate, its dots, and the sections every owner's record frames alike.
// Byte for byte Macha's metadata/metadata at 9a08846. Pure; waits on nothing;
// thread-safe.
namespace dagda::heads {

using dannan::identity::Hash256;
using dannan::identity::NodeId;
using dannan::net::DecodeError;
using store::Bytes;

/// Every codec's bound on a commit's extra parents: encode, decode, frame and
/// import (H3). No live path of Macha's names more than one.
inline constexpr size_t merge_parents_limit = 64;

/// Immutable bytes with value semantics and shared storage, so copying a record
/// is cheap whatever its payload. Assigning takes new storage: an alias never
/// sees a change.
class DAGDA_EXPORT SharedBytes {
 public:
  /// No bytes.
  SharedBytes() = default;
  /// Takes `value` as its storage.
  SharedBytes(Bytes value) : _bytes(std::make_shared<const Bytes>(std::move(value))) {}

  /// Takes `value` as new storage; an alias of the old keeps the old.
  SharedBytes& operator=(Bytes value) {
    _bytes = std::make_shared<const Bytes>(std::move(value));
    return *this;
  }

  /// Takes a copy of [first, last) as new storage.
  template <class Iterator>
  void assign(Iterator first, Iterator last) {
    _bytes = std::make_shared<const Bytes>(first, last);
  }

  size_t size() const noexcept { return _bytes->size(); }                   ///< How many bytes.
  bool empty() const noexcept { return _bytes->empty(); }                   ///< Whether there are none.
  const uint8_t* data() const noexcept { return _bytes->data(); }           ///< The first byte.
  Bytes::const_iterator begin() const noexcept { return _bytes->begin(); }  ///< The first byte, as an iterator.
  Bytes::const_iterator end() const noexcept { return _bytes->end(); }      ///< Past the last byte.
  /// A contiguous range: std::span takes it as one. No conversion operator besides,
  /// or GCC sees two ways to make the span and warns at each.
  std::span<const uint8_t> span() const noexcept { return *_bytes; }

  /// Equal when the bytes are: shared storage is equal at once.
  friend bool operator==(const SharedBytes& a, const SharedBytes& b) { return a._bytes == b._bytes || *a._bytes == *b._bytes; }
  /// Equal when the bytes are.
  friend bool operator==(const SharedBytes& a, const Bytes& b) { return *a._bytes == b; }
  /// Equal when the bytes are.
  friend bool operator==(const Bytes& a, const SharedBytes& b) { return a == *b._bytes; }

 private:
  std::shared_ptr<const Bytes> _bytes{std::make_shared<const Bytes>()};
};

/// The highest sequence a head has incorporated, per author.
using HeadClock = std::map<NodeId, uint64_t>;
/// The most authors a clock, or a record's closed puts, may name.
inline constexpr uint32_t clock_authors_max = 65536;

/// A commit: immutable, and named by the hash of its generation, its primary
/// parent, its payload and the puts it closes.
struct DAGDA_EXPORT Record {
  uint64_t generation = 0;  ///< From 1, genesis; a merge is one past its highest parent.
  Hash256 previous{};       ///< The primary parent's hash; zero for genesis.
  Hash256 hash{};           ///< record_hash() of the rest.
  SharedBytes payload;      ///< The owner's bytes.
  /// Per author, the highest put number at or below which every one is closed. Dagda's own: no
  /// owner's codec sees it. Empty in a record made before any put was numbered.
  HeadClock closed_puts;
};

/// A head named without its payload: its generation and hash.
struct DAGDA_EXPORT HeadIdentity {
  uint64_t generation = 0;  ///< The record's generation.
  Hash256 hash{};           ///< The record's hash.
  /// Ordered by generation, then hash.
  auto operator<=>(const HeadIdentity&) const = default;
};

/// Evidence a commit reached this node's standing: `replicas` hold it. `required`
/// zero is genesis on a founder, which names nobody; otherwise it is how many held
/// the commit at acceptance. No vote.
struct DAGDA_EXPORT Acceptance {
  uint64_t generation = 0;       ///< The commit's generation.
  Hash256 hash{};                ///< The commit's hash.
  uint32_t required = 0;         ///< How many held it at acceptance; zero only for genesis on a founder.
  std::vector<NodeId> replicas;  ///< The nodes that held it, sorted and unique.
  /// Ordered field by field.
  auto operator<=>(const Acceptance&) const = default;
};

/// A record as history holds it: whole, or as a delta on its primary parent.
struct DAGDA_EXPORT HistoryEntry {
  /// How the payload is held.
  enum class Body : uint8_t {
    full = 1,  ///< The record's whole payload.
    delta = 2  ///< A delta on the primary parent's payload.
  };

  uint64_t generation = 0;             ///< The record's generation.
  Hash256 previous{};                  ///< The primary parent's hash.
  Hash256 hash{};                      ///< The record's hash.
  bool previous_known = false;         ///< Whether the primary parent is named (false at a history root).
  std::vector<Hash256> merge_parents;  ///< The parents beyond the primary, at most merge_parents_limit.
  Body body = Body::full;              ///< Whole or delta.
  Bytes payload;                       ///< The whole payload, or the delta.
  /// The record's; beside a delta, closed_puts_change() from the primary parent's.
  HeadClock closed_puts;
  /// Ordered field by field.
  auto operator<=>(const HistoryEntry&) const = default;
};

/// A history entry's links without its body: what an index keeps.
struct DAGDA_EXPORT HistoryLinks {
  uint64_t generation = 0;                             ///< The record's generation.
  Hash256 previous{};                                  ///< The primary parent's hash.
  bool previous_known = false;                         ///< Whether the primary parent is named.
  std::vector<Hash256> merge_parents;                  ///< The parents beyond the primary.
  HistoryEntry::Body body = HistoryEntry::Body::full;  ///< Whole or delta.
};

/// One mutation of one author. A sequence of zero is no dot.
struct DAGDA_EXPORT Dot {
  NodeId author{};        ///< The author id: a fresh random id per author chain, never a node id.
  uint64_t sequence = 0;  ///< From 1 within the author's chain; zero is no dot.
  /// Whether it names a mutation.
  explicit operator bool() const noexcept { return sequence != 0; }
  /// Ordered by author, then sequence.
  auto operator<=>(const Dot&) const = default;
};

/// Whether a head with this clock has incorporated the mutation.
DAGDA_EXPORT bool clock_covers(const HeadClock& clock, const Dot& dot);

/// SHA-256 of generation (u64be), previous, payload length (u32be), payload,
/// streamed so no payload-sized buffer is made; then, only when there are any, the
/// closed puts as encode_clock() writes them. Throws std::runtime_error for a
/// payload past 2^32 - 1 bytes or more closed puts than a clock may hold.
DAGDA_EXPORT Hash256 record_hash(uint64_t generation, const Hash256& previous, std::span<const uint8_t> payload, const HeadClock& closed_puts = {});
/// What makes `before` into `now`: each entry that differs, and 0 for an author `now` has not.
DAGDA_EXPORT HeadClock closed_puts_change(const HeadClock& before, const HeadClock& now);
/// `before` with a closed_puts_change() made to it.
DAGDA_EXPORT HeadClock closed_puts_after(HeadClock before, const HeadClock& change);
/// Whether the record's hash holds over its fields, and its closed puts are such as a record may
/// hold: at most clock_authors_max, none of them 0.
DAGDA_EXPORT bool valid_record(const Record& record);
/// generation 1, no parent: what a space begins at, given the owner's constant.
DAGDA_EXPORT Record genesis_record(std::span<const uint8_t> payload);

/// The record's wire and disk form: its closed puts follow the payload only when there are any.
/// Throws std::runtime_error for closed puts of 0, or more than clock_authors_max.
DAGDA_EXPORT Bytes encode_record(const Record& record);
/// Reads that form. Throws DecodeError for anything else, a record whose hash does not hold included.
DAGDA_EXPORT Record decode_record(std::span<const uint8_t> bytes);

/// Throws std::runtime_error for a certificate that does not hold. The replicas
/// are written sorted and unique.
DAGDA_EXPORT Bytes encode_acceptance(const Acceptance& acceptance);
/// Reads that form. Throws DecodeError for anything else.
DAGDA_EXPORT Acceptance decode_acceptance(std::span<const uint8_t> bytes);
/// Several certificates, as a peer's heads reply carries them.
DAGDA_EXPORT Bytes encode_acceptance_set(const std::vector<Acceptance>& values);
/// Reads that form. Throws DecodeError for anything else.
DAGDA_EXPORT std::vector<Acceptance> decode_acceptance_set(std::span<const uint8_t> bytes);

/// The entry's wire and journal form: its closed puts follow the payload only when there are any.
/// Throws std::runtime_error past merge_parents_limit or clock_authors_max, and for closed puts of 0
/// beside a whole body; beside a delta 0 is an author the record has not and its primary parent had.
DAGDA_EXPORT Bytes encode_history_entry(const HistoryEntry& entry);
/// Reads that form. Throws DecodeError for anything else, past merge_parents_limit included.
DAGDA_EXPORT HistoryEntry decode_history_entry(std::span<const uint8_t> bytes);

/// The links a body needs to be materialised, a subset of all its links: a whole
/// body needs none, however many parents it names, a delta its primary.
DAGDA_EXPORT std::vector<Hash256> materialization_dependencies(const HistoryEntry& entry);

/// The one rule for a delta over its primary parent, every reader's and writer's.
/// A merge is numbered max(parents) + 1, so a delta may sit many generations above
/// its primary; the hash binds the generation, so going up is enough.
constexpr bool delta_succession_valid(uint64_t parent_generation, uint64_t child_generation) noexcept { return parent_generation < child_generation; }

/// The sections an owner's record frames as every record does, for the owner's
/// codec to call. A clock: a u32 count, then each author and sequence. A zero
/// sequence, a repeated author or more than 65536 entries is a DecodeError; more
/// than 65536 entries is a std::runtime_error writing.
DAGDA_EXPORT void encode_clock(dannan::net::Writer& out, const HeadClock& clock);
/// Reads a clock written by encode_clock().
DAGDA_EXPORT HeadClock decode_clock(dannan::net::Reader& in);
/// Merge parents: a u32 count, then each hash. Past merge_parents_limit is a
/// std::runtime_error writing and a DecodeError reading.
DAGDA_EXPORT void encode_merge_parents(dannan::net::Writer& out, const std::vector<Hash256>& parents);
/// Reads merge parents written by encode_merge_parents().
DAGDA_EXPORT std::vector<Hash256> decode_merge_parents(dannan::net::Reader& in);

/// A form's number from its 8-byte magic: `prefix` then a digit from 1, or 'A' for
/// ten and 'B' for eleven. Zero for anything else. The owner names its prefix.
DAGDA_EXPORT int form_version(std::span<const uint8_t> bytes, std::string_view prefix);

}  // namespace dagda::heads
