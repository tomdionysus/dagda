//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The clock with one entry for each store (TODO/2026-12-10-authors.md): what an entry covers, how
// two clocks join, and random runs of stores that stop, are copied and are put back, checked against
// what each store has truly taken.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

#include "dagda/heads/clock.h"
#include "dannan/net/codec.h"

namespace dagda::heads {
namespace {

using dannan::identity::Hash256;
using dannan::identity::NodeId;

constexpr uint64_t per_piece = ChainPiece::starts_per_piece;

class Pieces final : public ChainPieces {
 public:
  std::shared_ptr<const ChainPiece> piece(const Hash256& hash) const override {
    const auto found = _held.find(hash.bytes);
    return found == _held.end() ? nullptr : found->second;
  }
  Hash256 keep(ChainPiece piece) {
    const auto hash = chain_piece_hash(piece);
    _held[hash.bytes] = std::make_shared<const ChainPiece>(std::move(piece));
    return hash;
  }
  void drop(const Hash256& hash) { _held.erase(hash.bytes); }

 private:
  std::map<decltype(Hash256{}.bytes), std::shared_ptr<const ChainPiece>> _held;
};

StartTag tag_of(uint64_t number) {
  StartTag tag{};
  for (size_t i = 0; i < 8; ++i) tag[i] = static_cast<uint8_t>(number >> (8 * i));
  tag[15] = 1;
  return tag;
}

NodeId author_of(uint64_t number) {
  NodeId id;
  for (size_t i = 0; i < 8; ++i) id.bytes[i] = static_cast<uint8_t>(number >> (8 * i));
  return id;
}

// The start after `last`, its piece kept, counted up to `sequence`.
ClockEntry next(const ClockEntry& last, uint64_t tag, uint64_t sequence, Pieces& pieces) {
  auto drawn = draw_start(last, tag_of(tag), pieces);
  EXPECT_EQ(pieces.keep(*drawn.newest), drawn.entry.chain);
  drawn.entry.sequence = sequence;
  return drawn.entry;
}

// An entry `starts` starts on, each counted to `sequence`; tags run from first_tag.
ClockEntry after(uint64_t starts, uint64_t first_tag, uint64_t sequence, Pieces& pieces) {
  ClockEntry entry;
  for (uint64_t i = 0; i < starts; ++i) entry = next(entry, first_tag + i, sequence, pieces);
  return entry;
}

TEST(HeadsClock, AnEntryCoversItsOwnStartUpToItsNumberAndNoOtherTag) {
  Pieces pieces;
  const auto entry = next(ClockEntry{}, 1, 5, pieces);
  EXPECT_TRUE(entry_covers(entry, entry.start, 1, pieces));
  EXPECT_TRUE(entry_covers(entry, entry.start, 5, pieces));
  EXPECT_FALSE(entry_covers(entry, entry.start, 6, pieces));
  EXPECT_FALSE(entry_covers(entry, entry.start, 0, pieces)) << "a sequence of zero is no dot";
  EXPECT_FALSE(entry_covers(entry, Start{1, tag_of(2)}, 1, pieces)) << "another start of the same ordinal";
  EXPECT_FALSE(entry_covers(entry, Start{2, tag_of(2)}, 1, pieces)) << "a later start";
}

TEST(HeadsClock, AnEntryCoversAnEarlierStartUpToWhatItsChainGives) {
  Pieces pieces;
  const auto first = next(ClockEntry{}, 1, 5, pieces);
  const auto second = next(first, 2, 3, pieces);
  const auto third = next(second, 3, 1, pieces);
  EXPECT_TRUE(entry_covers(third, first.start, 5, pieces));
  EXPECT_FALSE(entry_covers(third, first.start, 6, pieces));
  EXPECT_TRUE(entry_covers(third, second.start, 3, pieces));
  EXPECT_FALSE(entry_covers(third, second.start, 4, pieces));
  EXPECT_FALSE(entry_covers(third, Start{1, tag_of(9)}, 1, pieces)) << "a start of that ordinal that the chain does not name";
}

TEST(HeadsClock, WhatAnAuthorDidBeforeItHadStartsIsStartZero) {
  Pieces pieces;
  const ClockEntry old{Start{}, 70, {}};
  EXPECT_TRUE(entry_covers(old, Start{}, 70, pieces));
  EXPECT_FALSE(entry_covers(old, Start{}, 71, pieces));
  const auto now = next(old, 1, 1, pieces);
  EXPECT_EQ(now.start.ordinal, 1u);
  EXPECT_TRUE(entry_covers(now, Start{}, 70, pieces));
  EXPECT_FALSE(entry_covers(now, Start{}, 71, pieces));
  EXPECT_TRUE(entry_within(old, now, pieces));
  EXPECT_FALSE(entry_within(now, old, pieces));
}

TEST(HeadsClock, ManyStartsOfOneStoreJoinToOneEntry) {
  Pieces pieces;
  const auto author = author_of(7);
  StartClock head;
  ClockEntry entry;
  for (uint64_t i = 1; i <= 200; ++i) {
    entry = next(entry, i, 2, pieces);
    head = join_clocks(head, {{author, {entry}}}, pieces);
    ASSERT_EQ(head.at(author).size(), 1u) << "after start " << i;
  }
  EXPECT_TRUE(clock_covers(head, {author, Start{1, tag_of(1)}, 2}, pieces));
  EXPECT_TRUE(clock_covers(head, {author, entry.start, 2}, pieces));
  EXPECT_FALSE(clock_covers(head, {author_of(8), entry.start, 1}, pieces));
}

TEST(HeadsClock, TwoCopiesOfOneStoreKeepAnEntryEach) {
  Pieces pieces;
  const auto author = author_of(7);
  const auto common = next(ClockEntry{}, 1, 4, pieces);
  const auto left = next(common, 2, 1, pieces);
  const auto right = next(common, 3, 6, pieces);
  const auto joined = join_clocks({{author, {left}}}, {{author, {right}}}, pieces);
  EXPECT_EQ(joined, join_clocks({{author, {right}}}, {{author, {left}}}, pieces));
  ASSERT_EQ(joined.at(author).size(), 2u);
  EXPECT_TRUE(clock_covers(joined, {author, left.start, 1}, pieces));
  EXPECT_FALSE(clock_covers(joined, {author, left.start, 2}, pieces)) << "the other copy's numbers are not this one's";
  EXPECT_TRUE(clock_covers(joined, {author, right.start, 6}, pieces));

  // One copy goes on: its own earlier entry folds away and the other's stays.
  const auto on = join_clocks(joined, {{author, {next(left, 4, 1, pieces)}}}, pieces);
  EXPECT_EQ(on.at(author).size(), 2u);
  EXPECT_TRUE(clock_within(joined, on, pieces));
  EXPECT_FALSE(clock_within(on, joined, pieces));
}

TEST(HeadsClock, AnEntryOfALowerLastNumberDoesNotHideAHigherOne) {
  Pieces pieces;
  const auto author = author_of(7);
  // A copy taken at number 2 went on to a new start; the store itself reached 9.
  const auto at_two = next(ClockEntry{}, 1, 2, pieces);
  auto at_nine = at_two;
  at_nine.sequence = 9;
  const auto copy = next(at_two, 2, 1, pieces);
  EXPECT_FALSE(entry_within(at_nine, copy, pieces));
  const auto joined = join_clocks({{author, {at_nine}}}, {{author, {copy}}}, pieces);
  EXPECT_EQ(joined.at(author).size(), 2u);
  EXPECT_TRUE(clock_covers(joined, {author, at_two.start, 9}, pieces));
  EXPECT_EQ(covered_of(joined, author, at_two.start, pieces), 9u);
  EXPECT_EQ(covered_of({{author, {copy}}}, author, at_two.start, pieces), 2u);
  EXPECT_EQ(covered_of(joined, author_of(8), at_two.start, pieces), 0u);
}

// A start that has numbered nothing yet says nothing of its own, so only its chain tells what it
// covers: two such starts drawn by copies of one store.
TEST(HeadsClock, StartsThatNumberedNothingAreComparedByTheirChains) {
  Pieces pieces;
  const auto author = author_of(7);
  const auto at_three = next(ClockEntry{}, 1, 3, pieces);
  auto at_five = at_three;
  at_five.sequence = 5;
  const auto low = next(at_three, 2, 0, pieces);
  const auto high = next(at_five, 3, 0, pieces);
  EXPECT_TRUE(entry_within(low, high, pieces));
  EXPECT_FALSE(entry_within(high, low, pieces)) << "the other's chain stops at three";
  const auto stranger = next(next(ClockEntry{}, 4, 9, pieces), 5, 0, pieces);
  EXPECT_FALSE(entry_within(high, stranger, pieces)) << "the other's start of that ordinal is another one";

  const auto joined = join_clocks({{author, {low}}}, {{author, {high}}}, pieces);
  EXPECT_EQ(joined, (StartClock{{author, {high}}}));

  // Two that cover the same: one is kept, the same whichever side is first.
  const auto twin = next(at_five, 6, 0, pieces);
  const auto one = join_clocks({{author, {high}}}, {{author, {twin}}}, pieces);
  EXPECT_EQ(one, join_clocks({{author, {twin}}}, {{author, {high}}}, pieces));
  ASSERT_EQ(one.at(author).size(), 1u);
  EXPECT_TRUE(clock_covers(one, {author, at_five.start, 5}, pieces));
}

TEST(HeadsClock, AChainGoesOnPastAPieceAndIsComparedAcrossThem) {
  Pieces pieces;
  // Ordinals 0 to 1023 fill the first piece, so start 1024 is the last to name it.
  const auto full = after(per_piece, 1, 2, pieces);
  ASSERT_EQ(pieces.piece(full.chain)->starts.size(), per_piece);
  const auto past = next(full, 9000, 1, pieces);
  const auto newest = pieces.piece(past.chain);
  EXPECT_EQ(newest->first, per_piece);
  EXPECT_EQ(newest->before, full.chain);
  ASSERT_EQ(newest->starts.size(), 1u);

  EXPECT_TRUE(entry_covers(past, Start{1, tag_of(1)}, 2, pieces));
  EXPECT_FALSE(entry_covers(past, Start{1, tag_of(1)}, 3, pieces));
  EXPECT_TRUE(entry_covers(past, full.start, 2, pieces));
  EXPECT_TRUE(entry_within(full, past, pieces));
  EXPECT_FALSE(entry_within(past, full, pieces));

  // Another line of starts as long: the same ordinals, none of the same tags.
  const auto other = next(after(per_piece, 5000, 2, pieces), 9001, 1, pieces);
  EXPECT_FALSE(entry_within(full, other, pieces));
  EXPECT_FALSE(entry_within(past, other, pieces));

  // Two lines that part in the second piece share the first by its hash.
  const auto left = next(past, 9002, 1, pieces);
  const auto right = next(past, 9003, 1, pieces);
  EXPECT_EQ(pieces.piece(left.chain)->before, pieces.piece(right.chain)->before);
  EXPECT_FALSE(entry_within(left, right, pieces));
  EXPECT_TRUE(entry_within(past, left, pieces));
  EXPECT_TRUE(entry_within(past, right, pieces));
}

TEST(HeadsClock, AMissingPieceIsSaidAndNeverAnAnswer) {
  Pieces pieces;
  const auto first = next(ClockEntry{}, 1, 5, pieces);
  const auto second = next(first, 2, 1, pieces);
  pieces.drop(second.chain);
  EXPECT_TRUE(entry_covers(second, second.start, 1, pieces)) << "its own start needs no piece";
  try {
    (void)entry_covers(second, first.start, 1, pieces);
    FAIL() << "an answer with the chain missing";
  } catch (const ChainMissing& missing) {
    EXPECT_EQ(missing.piece(), second.chain);
  }
  const auto author = author_of(7);
  EXPECT_THROW((void)join_clocks({{author, {first}}}, {{author, {second}}}, pieces), ChainMissing);
  EXPECT_THROW((void)clock_within({{author, {first}}}, {{author, {second}}}, pieces), ChainMissing);
  EXPECT_THROW((void)draw_start(second, tag_of(3), pieces), ChainMissing);
}

TEST(HeadsClock, AChainThatDoesNotFitItsEntryIsRefused) {
  Pieces pieces;
  const auto first = next(ClockEntry{}, 1, 5, pieces);
  auto second = next(first, 2, 1, pieces);
  second.chain = first.chain;
  EXPECT_THROW((void)entry_covers(second, first.start, 1, pieces), dannan::net::DecodeError);
  EXPECT_THROW((void)draw_start(first, StartTag{}, pieces), std::invalid_argument);
}

TEST(HeadsClock, APieceHasOneFormAndRefusesTheRest) {
  Pieces pieces;
  const auto past = next(after(per_piece, 1, 2, pieces), 9000, 1, pieces);
  const auto newest = *pieces.piece(past.chain);
  const auto oldest = *pieces.piece(newest.before);
  for (const auto& piece : {newest, oldest}) {
    const auto bytes = encode_chain_piece(piece);
    EXPECT_EQ(decode_chain_piece(bytes), piece);
    EXPECT_LE(bytes.size(), 24u * per_piece + 64u);
    for (const size_t cut : {size_t{0}, size_t{1}, bytes.size() / 2, bytes.size() - 1})
      EXPECT_THROW((void)decode_chain_piece(std::span(bytes).first(cut)), dannan::net::DecodeError) << cut;
    auto longer = bytes;
    longer.push_back(0);
    EXPECT_THROW((void)decode_chain_piece(longer), dannan::net::DecodeError);
    auto other_form = bytes;
    other_form[0] ^= 0xff;
    EXPECT_THROW((void)decode_chain_piece(other_form), dannan::net::DecodeError);
  }

  auto off = newest;
  off.first += 1;
  EXPECT_THROW((void)encode_chain_piece(off), std::invalid_argument);
  auto orphan = newest;
  orphan.before = {};
  EXPECT_THROW((void)encode_chain_piece(orphan), std::invalid_argument);
  auto untagged = newest;
  untagged.starts[0].tag = {};
  EXPECT_THROW((void)encode_chain_piece(untagged), std::invalid_argument);
  auto empty = newest;
  empty.starts.clear();
  EXPECT_THROW((void)encode_chain_piece(empty), std::invalid_argument);
  auto over = oldest;
  over.starts.push_back(PastStart{tag_of(1), 1});
  EXPECT_THROW((void)encode_chain_piece(over), std::invalid_argument);
}

// What a store has on its disk, and beside it what it has truly taken: the numbers of the dots.
struct Disk {
  StartClock head;
  std::set<size_t> truth;
  NodeId author;
  ClockEntry start;       // The start in use and the number reserved.
  size_t copies_of = 0;   // Which store it is, for putting a copy back.
};

struct Store {
  Disk disk;
  bool open = false;
};

enum class LastNumber { of_the_head, reserved };

// Three stores commit, stop between reserving a number and keeping its commit, are copied, put back
// and fold each other's heads. Returns how many answers were not the truth.
size_t wrong_answers(uint64_t seed, const ClockEntry& begin, Pieces& pieces, LastNumber last) {
  std::mt19937_64 random(seed);
  std::vector<StartDot> made;
  std::vector<Store> stores(3);
  for (size_t i = 0; i < stores.size(); ++i) {
    auto& disk = stores[i].disk;
    disk.author = author_of(random());
    disk.start = begin;
    disk.copies_of = i;
    if (begin.sequence != 0) {
      made.push_back({disk.author, begin.start, begin.sequence});
      disk.head[disk.author] = {begin};
      disk.truth.insert(made.size() - 1);
    }
  }
  std::vector<Disk> copies;
  size_t put_back = 0;
  size_t wrong = 0;
  for (size_t step = 0; step < 60; ++step) {
    auto& store = stores[random() % stores.size()];
    auto& disk = store.disk;
    const auto chance = random() % 100;
    if (chance < 45) {
      if (!store.open) {
        auto before = disk.start;
        if (last == LastNumber::of_the_head) before.sequence = covered_of(disk.head, disk.author, before.start, pieces);
        disk.start = next(before, random(), 0, pieces);
        store.open = true;
      }
      ++disk.start.sequence;
      made.push_back({disk.author, disk.start.start, disk.start.sequence});
      if (random() % 5 == 0) {
        // The number is on the disk and the commit is not.
        if (random() % 2 == 0) copies.push_back(disk);
        store.open = false;
      } else {
        disk.head = join_clocks(disk.head, {{disk.author, {disk.start}}}, pieces);
        disk.truth.insert(made.size() - 1);
      }
    } else if (chance < 60) {
      store.open = false;
    } else if (chance < 67) {
      copies.push_back(disk);
    } else if (chance < 72 && !copies.empty()) {
      const auto& copy = copies[random() % copies.size()];
      stores[copy.copies_of] = Store{copy, false};
      ++put_back;
    } else {
      const auto& other = stores[random() % stores.size()].disk;
      disk.head = join_clocks(disk.head, other.head, pieces);
      disk.truth.insert(other.truth.begin(), other.truth.end());
    }
    for (const auto& each : stores) {
      for (size_t i = 0; i < made.size(); ++i)
        if (clock_covers(each.disk.head, made[i], pieces) != each.disk.truth.contains(i)) ++wrong;
      size_t entries = 0;
      for (const auto& [author, held] : each.disk.head) entries += held.size();
      EXPECT_LE(entries, stores.size() + 2 * put_back) << "seed " << seed << " step " << step;
      for (const auto& other : stores) {
        // The ancestor rule agrees with the join, both ways round.
        const bool within = clock_within(each.disk.head, other.disk.head, pieces);
        EXPECT_EQ(within, join_clocks(each.disk.head, other.disk.head, pieces) == other.disk.head) << "seed " << seed << " step " << step;
        if (within) {
          EXPECT_TRUE(std::includes(other.disk.truth.begin(), other.disk.truth.end(), each.disk.truth.begin(), each.disk.truth.end()));
        }
      }
    }
    if (wrong != 0) return wrong;
  }
  return 0;
}

TEST(HeadsClock, EveryAnswerIsTheTruthHoweverStoresStopAndAreCopied) {
  Pieces pieces;
  for (uint64_t seed = 0; seed < 300; ++seed) ASSERT_EQ(wrong_answers(seed, ClockEntry{}, pieces, LastNumber::of_the_head), 0u) << "seed " << seed;
}

TEST(HeadsClock, EveryAnswerIsTheTruthWhereAChainPassesItsPiece) {
  Pieces pieces;
  const auto begin = after(per_piece - 2, 1, 1, pieces);
  for (uint64_t seed = 0; seed < 60; ++seed) ASSERT_EQ(wrong_answers(seed, begin, pieces, LastNumber::of_the_head), 0u) << "seed " << seed;
}

// Why draw_start asks for the number the head covers: with the number reserved, a chain claims a
// commit that was never kept. Were this to find nothing, the runs above would show nothing either.
TEST(HeadsClock, TheNumberReservedInAChainClaimsWhatWasNeverKept) {
  Pieces pieces;
  size_t runs = 0;
  for (uint64_t seed = 0; seed < 300; ++seed) runs += wrong_answers(seed, ClockEntry{}, pieces, LastNumber::reserved) != 0 ? 1 : 0;
  EXPECT_GT(runs, 0u);
}

}  // namespace
}  // namespace dagda::heads
