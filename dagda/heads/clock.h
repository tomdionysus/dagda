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
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

#include "dagda/store/object_id.h"
#include "dannan/identity/crypto.h"
#include "dannan/identity/node_id.h"

// What a head has incorporated, exactly, with one entry for each store however
// often it restarts (TODO/2026-12-10-authors.md).
//
// An author is one store's life. Each time the store opens and commits it draws
// a start: an ordinal one past the last it knows, and a random tag. A store put
// back from a copy may draw an ordinal twice, never a tag, so no dot is made
// twice and none is taken for another. An author's earlier starts are its
// chain, held in pieces apart from the clock. Pure; waits on nothing.
namespace dagda::heads {

/// 128 random bits drawn once for each start. All zero only in start zero, which
/// stands for what an author did before it had starts.
using StartTag = std::array<uint8_t, 16>;

/// One opening of a store, named.
struct Start {
  uint64_t ordinal = 0;  ///< One past the last start the store knew of.
  StartTag tag{};        ///< What tells two starts of one ordinal apart.
  /// Ordered by ordinal, then tag.
  auto operator<=>(const Start&) const = default;
};

/// One mutation: numbered from 1 within its start. A sequence of zero is no dot.
struct StartDot {
  dannan::identity::NodeId author{};  ///< The author id, random for each store.
  Start start;                        ///< The start it was made in.
  uint64_t sequence = 0;              ///< From 1 within the start.
  /// Ordered by author, start, then sequence.
  auto operator<=>(const StartDot&) const = default;
};

/// An earlier start, as a chain holds it at its ordinal's place.
struct PastStart {
  StartTag tag{};     ///< Its tag.
  uint64_t last = 0;  ///< The greatest of its numbers the store's head covered when the next start was drawn.
  /// Field-wise equality.
  bool operator==(const PastStart&) const = default;
};

/// A run of an author's earlier starts. Piece i of every chain holds the ordinals from
/// i * starts_per_piece, so two chains are compared piece by piece, and are the same from the first
/// pieces whose hashes agree.
struct ChainPiece {
  /// How many starts a piece holds before the next is begun.
  static constexpr size_t starts_per_piece = 1024;
  uint64_t first = 0;                  ///< The ordinal of starts.front(), a multiple of starts_per_piece.
  dannan::identity::Hash256 before{};  ///< The piece before it; zero when `first` is zero.
  std::vector<PastStart> starts;       ///< From 1 to starts_per_piece of them.
  /// Field-wise equality.
  bool operator==(const ChainPiece&) const = default;
};

/// The piece's one form, which its hash names. Throws std::invalid_argument for a piece that breaks
/// its fields' rules.
store::Bytes encode_chain_piece(const ChainPiece& piece);
/// Reads that form. Throws dannan::net::DecodeError for anything else.
ChainPiece decode_chain_piece(std::span<const uint8_t> bytes);
/// SHA-256 of the form: what an entry and the next piece name it by.
dannan::identity::Hash256 chain_piece_hash(const ChainPiece& piece);

/// A piece a comparison needs is not held here. It decides nothing: a head whose chains are not all
/// held is not ready, and is asked for again.
class ChainMissing final : public std::runtime_error {
 public:
  /// Names the piece.
  explicit ChainMissing(const dannan::identity::Hash256& piece);
  /// The piece that is not held.
  const dannan::identity::Hash256& piece() const noexcept { return _piece; }

 private:
  dannan::identity::Hash256 _piece;
};

/// Where the pieces are held.
class ChainPieces {
 public:
  virtual ~ChainPieces() = default;
  /// The piece of this hash; null when it is not held. Whether it waits on a disk is the holder's.
  virtual std::shared_ptr<const ChainPiece> piece(const dannan::identity::Hash256& hash) const = 0;
};

/// What a clock holds of one author: everything up to `sequence` in `start`, and in each earlier
/// start up to the number its chain gives.
struct ClockEntry {
  Start start;                        ///< The latest start covered.
  uint64_t sequence = 0;              ///< The greatest of its numbers covered.
  dannan::identity::Hash256 chain{};  ///< The newest piece of its earlier starts; zero in start zero, which has none.
  /// Ordered by start, then sequence, then chain.
  auto operator<=>(const ClockEntry&) const = default;
};

/// The entries of each author, sorted: one, or one for each branch when its store was copied and
/// both copies went on.
using StartClock = std::map<dannan::identity::NodeId, std::vector<ClockEntry>>;

/// Whether `entry` covers number `sequence` of `start`, both of its author. Throws ChainMissing.
bool entry_covers(const ClockEntry& entry, const Start& start, uint64_t sequence, const ChainPieces& pieces);
/// Whether the clock covers the mutation. No dot is covered by nothing. Throws ChainMissing.
bool clock_covers(const StartClock& clock, const StartDot& dot, const ChainPieces& pieces);
/// Whether `ahead` covers all that `behind` does, both of one author. Throws ChainMissing.
bool entry_within(const ClockEntry& behind, const ClockEntry& ahead, const ChainPieces& pieces);
/// The clock that covers what either does, whichever is given first: the entries of both, less those
/// within another. Throws ChainMissing.
StartClock join_clocks(const StartClock& a, const StartClock& b, const ChainPieces& pieces);
/// Whether `behind` adds nothing to `ahead`: the one ancestor rule between two heads' clocks. Throws
/// ChainMissing.
bool clock_within(const StartClock& behind, const StartClock& ahead, const ChainPieces& pieces);

/// A start drawn: the entry to count on from, and the piece it names, to be kept before any number
/// under the start is used.
struct DrawnStart {
  ClockEntry entry;                            ///< The new start, at sequence zero.
  std::shared_ptr<const ChainPiece> newest{};  ///< What entry.chain names.
};

/// The start after `last`, the latest the store knows of its own, with `tag` fresh and random.
///
/// `last.sequence` must be the greatest number of it that the head held covers (covered_of()), never
/// the number reserved: a store stopped or copied between reserving a number and keeping its commit
/// knows the number and has not the commit, and a chain with that number would say it has.
/// Throws ChainMissing, and std::invalid_argument for a zero tag.
DrawnStart draw_start(const ClockEntry& last, const StartTag& tag, const ChainPieces& pieces);
/// The greatest number of `start` the clock covers; zero for none. Throws ChainMissing.
uint64_t covered_of(const StartClock& clock, const dannan::identity::NodeId& author, const Start& start, const ChainPieces& pieces);

}  // namespace dagda::heads
