//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/heads/clock.h"

#include <algorithm>
#include <limits>
#include <string>
#include <utility>

#include "dannan/encoding/base.h"
#include "dannan/net/codec.h"

namespace dagda::heads {
namespace {

using dannan::identity::Hash256;
using dannan::identity::NodeId;
using dannan::net::DecodeError;
using dannan::net::Reader;
using dannan::net::Writer;

constexpr uint64_t per_piece = ChainPiece::starts_per_piece;
constexpr uint8_t piece_form = 1;

// Why a piece breaks its rules; null when it keeps them.
const char* fault_of(const ChainPiece& piece) {
  if (piece.first % per_piece != 0) return "chain piece begins off its place";
  if ((piece.first == 0) != (piece.before == Hash256{})) return "chain piece names its predecessor wrongly";
  if (piece.starts.empty() || piece.starts.size() > per_piece) return "chain piece holds a bad count of starts";
  for (size_t i = 0; i < piece.starts.size(); ++i)
    if ((piece.starts[i].tag == StartTag{}) != (piece.first + i == 0)) return "chain piece holds a bad tag";
  return nullptr;
}

std::shared_ptr<const ChainPiece> required(const Hash256& hash, const ChainPieces& pieces) {
  auto held = pieces.piece(hash);
  if (!held) throw ChainMissing(hash);
  return held;
}

// The newest piece of an entry past start zero. It must end one start before the entry's.
std::shared_ptr<const ChainPiece> newest_of(const ClockEntry& entry, const ChainPieces& pieces) {
  auto piece = required(entry.chain, pieces);
  if (piece->first + piece->starts.size() != entry.start.ordinal) throw DecodeError("a clock entry's chain is of another length");
  return piece;
}

// The piece before, which must be full and end where this one begins.
std::shared_ptr<const ChainPiece> before(const ChainPiece& piece, const ChainPieces& pieces) {
  auto older = required(piece.before, pieces);
  if (older->starts.size() != per_piece || older->first + per_piece != piece.first) throw DecodeError("a clock chain's pieces do not join");
  return older;
}

// What the entry's chain holds at an ordinal before its own.
PastStart past_at(const ClockEntry& entry, uint64_t ordinal, const ChainPieces& pieces) {
  auto piece = newest_of(entry, pieces);
  while (ordinal < piece->first) piece = before(*piece, pieces);
  return piece->starts[static_cast<size_t>(ordinal - piece->first)];
}

}  // namespace

ChainMissing::ChainMissing(const Hash256& piece)
    : std::runtime_error("a piece of a clock's chain is not held here: " + dannan::encoding::hex(piece.bytes)), _piece(piece) {}

store::Bytes encode_chain_piece(const ChainPiece& piece) {
  if (const auto* fault = fault_of(piece)) throw std::invalid_argument(fault);
  Writer out;
  out.u8(piece_form);
  out.u64(piece.first);
  out.fixed(piece.before.bytes);
  out.u32(static_cast<uint32_t>(piece.starts.size()));
  for (const auto& start : piece.starts) {
    out.fixed(start.tag);
    out.u64(start.last);
  }
  return out.take();
}

ChainPiece decode_chain_piece(std::span<const uint8_t> bytes) {
  Reader in(bytes);
  if (in.u8() != piece_form) throw DecodeError("unknown chain piece form");
  ChainPiece piece;
  piece.first = in.u64();
  piece.before.bytes = in.fixed<32>();
  const auto count = in.u32();
  if (count > per_piece) throw DecodeError("chain piece holds a bad count of starts");
  piece.starts.reserve(std::min<size_t>(count, in.remaining() / 24));
  for (uint32_t i = 0; i < count; ++i) {
    PastStart start;
    start.tag = in.fixed<16>();
    start.last = in.u64();
    piece.starts.push_back(start);
  }
  in.finish();
  if (const auto* fault = fault_of(piece)) throw DecodeError(fault);
  return piece;
}

Hash256 chain_piece_hash(const ChainPiece& piece) { return dannan::identity::sha256(encode_chain_piece(piece)); }

bool entry_covers(const ClockEntry& entry, const Start& start, uint64_t sequence, const ChainPieces& pieces) {
  if (sequence == 0) return false;
  if (start.ordinal > entry.start.ordinal) return false;
  if (start.ordinal == entry.start.ordinal) return start.tag == entry.start.tag && sequence <= entry.sequence;
  const auto past = past_at(entry, start.ordinal, pieces);
  return past.tag == start.tag && sequence <= past.last;
}

bool clock_covers(const StartClock& clock, const StartDot& dot, const ChainPieces& pieces) {
  const auto found = clock.find(dot.author);
  if (found == clock.end()) return false;
  return std::any_of(found->second.begin(), found->second.end(), [&](const ClockEntry& entry) { return entry_covers(entry, dot.start, dot.sequence, pieces); });
}

bool entry_within(const ClockEntry& behind, const ClockEntry& ahead, const ChainPieces& pieces) {
  if (behind == ahead) return true;
  if (behind.start.ordinal > ahead.start.ordinal) return false;
  if (behind.sequence != 0 && !entry_covers(ahead, behind.start, behind.sequence, pieces)) return false;
  if (behind.start.ordinal == 0 || behind.chain == ahead.chain) return true;

  // Every earlier start of `behind` against the same ordinal of `ahead`, from the newest piece both
  // have. The chain of `ahead` is as long or longer, so it holds each of those ordinals.
  auto mine = newest_of(behind, pieces);
  auto theirs = newest_of(ahead, pieces);
  while (theirs->first > mine->first) theirs = before(*theirs, pieces);
  for (;;) {
    for (size_t i = 0; i < mine->starts.size(); ++i) {
      const auto& past = mine->starts[i];
      if (past.last == 0) continue;
      if (theirs->starts[i].tag != past.tag || theirs->starts[i].last < past.last) return false;
    }
    if (mine->first == 0 || mine->before == theirs->before) return true;
    mine = before(*mine, pieces);
    theirs = before(*theirs, pieces);
  }
}

StartClock join_clocks(const StartClock& a, const StartClock& b, const ChainPieces& pieces) {
  auto out = a;
  for (const auto& [author, entries] : b) {
    auto& all = out[author];
    all.insert(all.end(), entries.begin(), entries.end());
  }
  for (auto& [author, all] : out) {
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    if (all.size() < 2) continue;
    std::vector<ClockEntry> kept;
    for (size_t i = 0; i < all.size(); ++i) {
      bool stands = true;
      for (size_t j = 0; stands && j < all.size(); ++j) {
        if (i == j || !entry_within(all[i], all[j], pieces)) continue;
        // Two entries that cover the same: the lower in order is kept, so both sides keep one.
        stands = i < j && entry_within(all[j], all[i], pieces);
      }
      if (stands) kept.push_back(all[i]);
    }
    all = std::move(kept);
  }
  return out;
}

bool clock_within(const StartClock& behind, const StartClock& ahead, const ChainPieces& pieces) {
  return std::all_of(behind.begin(), behind.end(), [&](const auto& author) {
    const auto found = ahead.find(author.first);
    if (found == ahead.end()) return false;
    return std::all_of(author.second.begin(), author.second.end(), [&](const ClockEntry& mine) {
      return std::any_of(found->second.begin(), found->second.end(), [&](const ClockEntry& theirs) { return entry_within(mine, theirs, pieces); });
    });
  });
}

DrawnStart draw_start(const ClockEntry& last, const StartTag& tag, const ChainPieces& pieces) {
  if (tag == StartTag{}) throw std::invalid_argument("a start's tag is random, not zero");
  if (last.start.ordinal == std::numeric_limits<uint64_t>::max()) throw std::invalid_argument("a store's starts are exhausted");
  ChainPiece next;
  if (last.start.ordinal != 0) {
    const auto newest = newest_of(last, pieces);
    if (newest->starts.size() < per_piece) {
      next = *newest;
    } else {
      next.first = newest->first + per_piece;
      next.before = last.chain;
    }
  }
  next.starts.push_back(PastStart{last.start.tag, last.sequence});
  DrawnStart drawn;
  drawn.entry.start = Start{last.start.ordinal + 1, tag};
  drawn.entry.chain = chain_piece_hash(next);
  drawn.newest = std::make_shared<const ChainPiece>(std::move(next));
  return drawn;
}

uint64_t covered_of(const StartClock& clock, const NodeId& author, const Start& start, const ChainPieces& pieces) {
  const auto found = clock.find(author);
  if (found == clock.end()) return 0;
  uint64_t greatest = 0;
  for (const auto& entry : found->second) {
    if (entry.start == start) {
      greatest = std::max(greatest, entry.sequence);
    } else if (entry.start.ordinal > start.ordinal) {
      const auto past = past_at(entry, start.ordinal, pieces);
      if (past.tag == start.tag) greatest = std::max(greatest, past.last);
    }
  }
  return greatest;
}

}  // namespace dagda::heads
