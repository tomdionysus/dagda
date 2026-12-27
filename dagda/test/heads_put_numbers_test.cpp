//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The numbers a node's holds put under (the collection rule, stage 2, points 2 and 4): each given once, and
// closed only when nothing that was put under it can still be named by a commit to come.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <utility>

#include "dagda/heads/put_numbers.h"
#include "dagda/heads/replica.h"
#include "dagda/test/fixtures/heads.h"

namespace dagda::heads {
namespace {

using test::ReplicaBed;

TEST(HeadsPutNumbers, EachHoldHasANumberOfItsOwn) {
  ReplicaBed bed;
  auto replica = bed.open();
  const auto node = NodeId::random();
  const auto first = replica->open_put(node, {}, {});
  const auto second = replica->open_put(node, {}, {});
  EXPECT_EQ(first->put().number, 1U);
  EXPECT_EQ(second->put().number, 2U);
  EXPECT_EQ(first->put().author, second->put().author);
  EXPECT_NE(first->put().author, node);
  EXPECT_EQ(first->put().author, replica->reserve_mutation_dot(node, {}).author) << "a commit's author is its puts' author";
}

TEST(HeadsPutNumbers, AnOpenNumberKeepsEveryLaterOneOpen) {
  ReplicaBed bed;
  auto replica = bed.open();
  const auto node = NodeId::random();
  auto first = replica->open_put(node, {}, {});
  auto second = replica->open_put(node, {}, {});
  auto third = replica->open_put(node, {}, {});
  const auto author = first->put().author;
  EXPECT_EQ(replica->own_closed_puts(), HeadClock{});
  second.reset();
  EXPECT_EQ(replica->own_closed_puts(), HeadClock{}) << "the first may still be named";
  first.reset();
  EXPECT_EQ(replica->own_closed_puts(), (HeadClock{{author, 2}}));
  third.reset();
  EXPECT_EQ(replica->own_closed_puts(), (HeadClock{{author, 3}}));
}

// The replica may be gone before the last share of a hold is.
TEST(HeadsPutNumbers, ANumberMayCloseAfterItsReplicaIsGone) {
  ReplicaBed bed;
  auto replica = bed.open();
  auto open = replica->open_put(NodeId::random(), {}, {});
  EXPECT_EQ(open->put().number, 1U);
  replica.reset();
  open.reset();
}

TEST(HeadsPutNumbers, ARestartGivesNoNumberAgainAndClosesAllBefore) {
  ReplicaBed bed;
  const auto node = NodeId::random();
  PutNumber last;
  {
    auto replica = bed.open();
    const auto first = replica->open_put(node, {}, {});
    const auto second = replica->open_put(node, {}, {});
    last = second->put();
  }
  ASSERT_EQ(last.number, 2U);
  auto reopened = bed.open();
  const auto closed = reopened->own_closed_puts();
  ASSERT_TRUE(closed.contains(last.author)) << "told before anything is put or committed";
  EXPECT_GE(closed.at(last.author), last.number);
  const auto next = reopened->open_put(node, {}, {});
  EXPECT_EQ(next->put().author, last.author);
  EXPECT_GT(next->put().number, closed.at(last.author)) << "a number told closed is never given";
}

// One write of the author's file serves a block, and the block after it is as durable.
TEST(HeadsPutNumbers, ABlockIsOneWriteAndTheNextIsAnother) {
  ReplicaBed bed;
  const auto node = NodeId::random();
  PutNumber last;
  {
    auto replica = bed.open();
    last = replica->open_put(node, {}, {})->put();
    ASSERT_EQ(last.number, 1U);
    const auto written = std::filesystem::last_write_time(bed.path() / "author.meta");
    for (uint64_t i = 1; i < Replica::put_numbers_block; ++i) last = replica->open_put(node, {}, {})->put();
    EXPECT_EQ(last.number, Replica::put_numbers_block);
    EXPECT_EQ(std::filesystem::last_write_time(bed.path() / "author.meta"), written);
    last = replica->open_put(node, {}, {})->put();
  }
  EXPECT_EQ(last.number, Replica::put_numbers_block + 1);
  EXPECT_GT(bed.open()->open_put(node, {}, {})->put().number, last.number);
}

// A mutation's reservation writes the same file, and loses nothing of the numbers.
TEST(HeadsPutNumbers, AMutationReservedBetweenKeepsTheBlock) {
  ReplicaBed bed;
  const auto node = NodeId::random();
  PutNumber last;
  {
    auto replica = bed.open();
    last = replica->open_put(node, {}, {})->put();
    (void)replica->reserve_mutation_dot(node, {});
  }
  ASSERT_EQ(last.number, 1U);
  EXPECT_GT(bed.open()->open_put(node, {}, {})->put().number, last.number);
}

TEST(HeadsPutNumbers, ANumberIsAboveWhatTheStandingHeadHasClosed) {
  ReplicaBed bed;
  auto replica = bed.open();
  const auto node = NodeId::random();
  const auto author = replica->open_put(node, {}, {})->put().author;
  const auto next = replica->open_put(node, {{author, 1}}, {{author, 5000}});
  EXPECT_GT(next->put().number, 5000U);
}

// The mark of an author that was left for ever: this store is an older copy of one that went on.
TEST(HeadsPutNumbers, AnAuthorTheHeadShowsLeftIsNotPutUnder) {
  ReplicaBed bed;
  auto replica = bed.open();
  const auto node = NodeId::random();
  const auto author = replica->open_put(node, {}, {})->put().author;
  const auto next = replica->open_put(node, {{author, 1}}, {{author, PutNumbers::every}});
  EXPECT_NE(next->put().author, author);
  EXPECT_EQ(next->put().number, 1U);
}

// Where the store can look for a restore, a closed number it never reserved tells of one, as a mutation's does.
TEST(HeadsPutNumbers, AClosedNumberPastTheBlockTellsOfARestore) {
  ReplicaBed bed;
  test::FakeBirths births;
  births.unknown = true;
  auto options = bed.options();
  options.file_identity = births.reader();
  Replica replica(std::move(options));
  const auto node = NodeId::random();
  const auto author = replica.open_put(node, {}, {})->put().author;
  const auto next = replica.open_put(node, {}, {{author, Replica::put_numbers_block + 1}});
  EXPECT_NE(next->put().author, author);
  EXPECT_EQ(next->put().number, 1U);
  EXPECT_EQ(replica.own_files().marks().size(), 1U);
}

TEST(HeadsPutNumbers, AStoreMarkedBrokenPutsUnderANewAuthor) {
  ReplicaBed bed;
  const auto node = NodeId::random();
  const auto before = bed.open()->open_put(node, {}, {})->put();
  const auto mark = bed.path() / "author-chain-broken";
  std::ofstream(mark).close();
  auto restored = bed.open();
  const auto next = restored->open_put(node, {}, {});
  EXPECT_NE(next->put().author, before.author);
  EXPECT_EQ(next->put().number, 1U);
  EXPECT_FALSE(std::filesystem::exists(mark));
}

// An author left has its puts closed for ever, but not before its last hold here has ended; a restart ends them all.
TEST(HeadsPutNumbers, AnAuthorLeftIsClosedForEverOnceItsLastHoldEnds) {
  ReplicaBed bed;
  const auto node = NodeId::random();
  NodeId left{};
  {
    auto replica = bed.open();
    auto first = replica->open_put(node, {}, {});
    auto second = replica->open_put(node, {}, {});
    left = first->put().author;
    const auto dot = replica->reserve_mutation_dot(node, {});
    replica->note_author_accepted(dot);
    ASSERT_NE(replica->reserve_mutation_dot(node, {}).author, left) << "the head lacks what was accepted";
    first.reset();
    EXPECT_EQ(replica->own_closed_puts(), (HeadClock{{left, 1}}));
    second.reset();
    EXPECT_EQ(replica->own_closed_puts(), (HeadClock{{left, PutNumbers::every}}));
  }
  EXPECT_EQ(bed.open()->own_closed_puts(), (HeadClock{{left, PutNumbers::every}}));
}

TEST(HeadsPutNumbers, ARecordClosesItsOwnHoldAndNothingStillOpen) {
  ReplicaBed bed;
  auto replica = bed.open();
  const auto node = NodeId::random();
  const auto other = NodeId::random();
  const auto first = replica->open_put(node, {}, {});
  const auto second = replica->open_put(node, {}, {});
  const auto author = first->put().author;
  const HeadClock parent{{other, 7}};
  const HeadClock clock{{author, 1}, {other, 3}};
  EXPECT_EQ(replica->closed_puts_after(parent, clock, {}), parent) << "both are open";
  EXPECT_EQ(replica->closed_puts_after(parent, clock, second->put()), parent) << "the first is open below it";
  EXPECT_EQ(replica->closed_puts_after(parent, clock, first->put()), (HeadClock{{author, 1}, {other, 7}}));
  EXPECT_EQ(replica->own_closed_puts(), HeadClock{}) << "a record made is not yet a commit that stands";
}

// Only an author the clock lists has an entry, and no entry goes back.
TEST(HeadsPutNumbers, ARecordNamesOnlyAuthorsOfItsClockAndLowersNone) {
  ReplicaBed bed;
  auto replica = bed.open();
  const auto author = replica->open_put(NodeId::random(), {}, {})->put().author;
  EXPECT_EQ(replica->closed_puts_after({}, {}, {}), HeadClock{});
  EXPECT_EQ(replica->closed_puts_after({}, {{author, 1}}, {}), (HeadClock{{author, 1}}));
  EXPECT_EQ(replica->closed_puts_after({{author, 9}}, {{author, 1}}, {}), (HeadClock{{author, 9}}));
}

}  // namespace
}  // namespace dagda::heads
