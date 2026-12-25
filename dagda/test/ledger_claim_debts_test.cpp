//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The members that may lack claims made here (LDC's ruling, 2026-12-25): a mark is durable once owe()
// returns and written once however many commits follow; it goes when every attempt landed, or a walk of
// this node's claims has ended; a restart resumes a walk where it stopped; a commit made while one runs
// is not lost and does not begin it again; and nothing owed is ever dropped.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "dagda/ledger/claim_debts.h"
#include "dagda/test/fixtures/full_disk.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/root.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::ledger {
namespace {

using Stage = WalkCursor::Stage;

NodeId member(uint8_t n) {
  NodeId out{};
  out.bytes[0] = n;
  return out;
}

store::ObjectId id(uint32_t n) {
  store::ObjectId out{};
  out.bytes[0] = static_cast<uint8_t>(n);
  out.bytes[1] = static_cast<uint8_t>(n >> 8);
  return out;
}

ElsewhereClaim claim(uint32_t n, uint64_t sequence = 1) { return {contract::RetentionClass::data, id(n), {member(0x77), sequence}}; }

const NodeId b = member(2);
const NodeId c = member(3);

// Each test's root and directory.
class LedgerClaimDebts : public ::testing::Test {
 protected:
  std::filesystem::path path() const { return _dir.path() / "claim-debts.bin"; }
  std::unique_ptr<ClaimDebts> open(uint8_t key = 0x0e, size_t elsewhere_max = ClaimDebts::max_elsewhere) {
    return std::make_unique<ClaimDebts>(path(), test::key_of(key), test::quiet_logger(), _ports.files(), elsewhere_max);
  }

 private:
  test::TestPorts _ports;
  dannan::test::TempDir _dir;
};

TEST_F(LedgerClaimDebts, AMarkIsDurableBeforeOweReturnsAndTheNextCommitWritesNothing) {
  {
    auto debts = open();
    EXPECT_FALSE(std::filesystem::exists(path())) << "nothing is created before the first mark";
    EXPECT_EQ(debts->owe({}), 0u);
    EXPECT_FALSE(std::filesystem::exists(path())) << "a cluster of one owes nobody";
    EXPECT_NE(debts->owe({b, c}), 0u);
    EXPECT_EQ(debts->frames(), 2u);
    for (int commit = 0; commit < 100; ++commit) (void)debts->owe({b, c});
    EXPECT_EQ(debts->frames(), 2u) << "a member already marked was written again";
  }
  auto debts = open();
  EXPECT_EQ(debts->behind(), (std::vector<NodeId>{b, c}));
}

TEST_F(LedgerClaimDebts, AMarkThatCannotBeWrittenIsRefusedAndNoneIsLost) {
  {
    auto debts = open();
    (void)debts->owe({b});
    {
      const test::FullAt full(path(), 10);
      EXPECT_THROW(debts->owe({c}), std::runtime_error);
    }
    EXPECT_EQ(debts->behind(), std::vector<NodeId>{b});
    (void)debts->owe({c});
  }
  EXPECT_EQ(open()->behind(), (std::vector<NodeId>{b, c}));
}

TEST_F(LedgerClaimDebts, AMemberWhoseAttemptsAllLandedIsNotWalked) {
  auto debts = open();
  const auto first = debts->owe({b});
  const auto second = debts->owe({b});
  debts->landed(b, first);
  EXPECT_FALSE(debts->next(b));
  EXPECT_EQ(debts->behind(), std::vector<NodeId>{b}) << "cleared with an attempt outstanding";
  debts->landed(b, second);
  EXPECT_FALSE(debts->next(b));
  EXPECT_TRUE(debts->behind().empty());
  EXPECT_TRUE(open()->behind().empty()) << "the mark came back";
}

TEST_F(LedgerClaimDebts, AMemberThatMissedOneIsWalkedAndThenOwedNothing) {
  auto debts = open();
  const auto first = debts->owe({b, c});
  const auto second = debts->owe({b, c});
  debts->failed(b, first);
  debts->landed(b, second);
  debts->landed(c, first);
  debts->landed(c, second);
  EXPECT_FALSE(debts->next(c));
  EXPECT_EQ(debts->next(b), WalkCursor{}) << "from the start";
  debts->advanced(b, {Stage::control, id(4)});
  EXPECT_EQ(debts->next(b), (WalkCursor{Stage::control, id(4)}));
  debts->finished(b);
  EXPECT_FALSE(debts->next(b));
  EXPECT_TRUE(debts->behind().empty());
}

TEST_F(LedgerClaimDebts, AWalkResumesAfterARestartWhereItStopped) {
  {
    auto debts = open();
    debts->failed(b, debts->owe({b}));
    ASSERT_TRUE(debts->next(b));
    debts->advanced(b, {Stage::data, id(9)});
  }
  auto debts = open();
  EXPECT_EQ(debts->next(b), (WalkCursor{Stage::data, id(9)}));
  debts->finished(b);
  EXPECT_TRUE(debts->behind().empty()) << "walked again though nothing was marked since";
}

TEST_F(LedgerClaimDebts, AMarkFoundAtTheOpenIsWalked) {
  (void)open()->owe({b});
  EXPECT_EQ(open()->next(b), WalkCursor{}) << "whether its attempt landed is not known";
}

// Condition 3: neither lost nor a new beginning.
TEST_F(LedgerClaimDebts, ACommitMadeWhileAMemberIsWalkedNeitherIsLostNorBeginsTheWalkAgain) {
  auto debts = open();
  debts->failed(b, debts->owe({b}));
  ASSERT_TRUE(debts->next(b));
  debts->advanced(b, {Stage::data, id(5)});
  const auto frames = debts->frames();
  const auto landed = debts->owe({b});
  const auto missed = debts->owe({b});
  EXPECT_EQ(debts->frames(), frames + 1) << "marked again once";
  EXPECT_EQ(debts->next(b), (WalkCursor{Stage::data, id(5)})) << "the walk began again";
  debts->landed(b, landed);
  debts->finished(b);
  EXPECT_EQ(debts->behind(), std::vector<NodeId>{b}) << "the commit made meanwhile was lost";
  EXPECT_FALSE(debts->next(b)) << "its attempt may still land";
  debts->failed(b, missed);
  EXPECT_EQ(debts->next(b), WalkCursor{});
  debts->finished(b);
  EXPECT_TRUE(debts->behind().empty());
}

TEST_F(LedgerClaimDebts, ACommitMadeWhileAMemberIsWalkedAndClaimedDirectlyNeedsNoSecondWalk) {
  auto debts = open();
  debts->failed(b, debts->owe({b}));
  ASSERT_TRUE(debts->next(b));
  debts->landed(b, debts->owe({b}));
  debts->finished(b);
  EXPECT_FALSE(debts->next(b));
  EXPECT_TRUE(debts->behind().empty());
}

TEST_F(LedgerClaimDebts, ACommitMadeWhileAMemberIsWalkedIsWalkedForAfterARestart) {
  {
    auto debts = open();
    debts->failed(b, debts->owe({b}));
    ASSERT_TRUE(debts->next(b));
    debts->advanced(b, {Stage::data, id(5)});
    (void)debts->owe({b});
  }
  auto debts = open();
  EXPECT_EQ(debts->next(b), (WalkCursor{Stage::data, id(5)}));
  debts->finished(b);
  EXPECT_EQ(debts->next(b), WalkCursor{}) << "its attempt was lost with the restart";
}

TEST_F(LedgerClaimDebts, AnAttemptAWalkHasCoveredSaysNothingMore) {
  auto debts = open();
  const auto first = debts->owe({b});
  const auto slow = debts->owe({b});
  debts->failed(b, first);
  ASSERT_TRUE(debts->next(b));
  debts->failed(b, slow);
  debts->finished(b);
  EXPECT_TRUE(debts->behind().empty()) << "walked again for a commit the walk covered";
}

TEST_F(LedgerClaimDebts, ARetiredMembersMarkGoes) {
  {
    auto debts = open();
    const auto ticket = debts->owe({b, c}, {claim(1)});
    EXPECT_TRUE(debts->retired(b));
    EXPECT_FALSE(debts->retired(b));
    debts->failed(b, ticket);
    EXPECT_FALSE(debts->next(b));
    EXPECT_EQ(debts->elsewhere_size(), 1u) << "another member is still marked";
  }
  auto debts = open();
  EXPECT_EQ(debts->behind(), std::vector<NodeId>{c});
  EXPECT_TRUE(debts->retired(c));
  EXPECT_EQ(debts->elsewhere_size(), 0u);
}

TEST_F(LedgerClaimDebts, ClaimsOnObjectsNotHeldHereStayUntilNoMemberIsMarked) {
  {
    auto debts = open();
    debts->failed(b, debts->owe({b}, {claim(2), claim(1), claim(1, 2)}));
    EXPECT_EQ(debts->frames(), 4u);
    (void)debts->owe({b}, {claim(1)});
    EXPECT_EQ(debts->frames(), 4u) << "one already kept was written again";
  }
  {
    auto debts = open();
    EXPECT_EQ(debts->elsewhere(), (std::vector<ElsewhereClaim>{claim(1), claim(1, 2), claim(2)}));
    ASSERT_TRUE(debts->next(b));
    debts->finished(b);
    EXPECT_EQ(debts->elsewhere_size(), 0u);
    (void)debts->owe({c}, {claim(3)});
  }
  EXPECT_EQ(open()->elsewhere(), std::vector<ElsewhereClaim>{claim(3)}) << "those dropped with the last mark came back";
}

TEST_F(LedgerClaimDebts, AnAttemptThatIsOverFailsForEveryMemberItIsOutstandingOn) {
  auto debts = open();
  const auto over = debts->owe({b, c});
  const auto other = debts->owe({b, c});
  debts->landed(b, over);
  debts->failed(over);
  debts->landed(b, other);
  debts->landed(c, other);
  EXPECT_FALSE(debts->next(b)) << "it had landed there";
  EXPECT_EQ(debts->next(c), WalkCursor{});
  EXPECT_EQ(debts->behind(), std::vector<NodeId>{c});
}

// A writer that is never without an attempt outstanding clears no mark: with every member present, what
// it keeps by object must go all the same, or its record fills and refuses its commits.
TEST_F(LedgerClaimDebts, AWriterNeverIdleKeepsOnlyTheClaimsAMemberMayLack) {
  auto debts = open(0x0e, 4);
  auto outstanding = debts->owe({b, c}, {claim(1)});
  for (uint32_t n = 2; n < 40; ++n) {
    const auto next = debts->owe({b, c}, {claim(n)});
    debts->landed(b, outstanding);
    debts->landed(c, outstanding);
    outstanding = next;
    EXPECT_FALSE(debts->next(b));
    EXPECT_EQ(debts->drop_covered(), 1u);
    EXPECT_EQ(debts->elsewhere(), std::vector<ElsewhereClaim>{claim(n)}) << "the one whose attempt is outstanding";
  }
  EXPECT_EQ(debts->behind(), (std::vector<NodeId>{b, c}));
}

TEST_F(LedgerClaimDebts, AClaimOneMemberMissedStaysUntilItsWalkEnds) {
  auto debts = open();
  const auto missed = debts->owe({b, c}, {claim(1)});
  debts->landed(b, missed);
  debts->failed(c, missed);
  EXPECT_EQ(debts->drop_covered(), 0u);
  ASSERT_TRUE(debts->next(c));
  const auto during = debts->owe({b, c}, {claim(2)});
  debts->landed(b, during);
  EXPECT_EQ(debts->drop_covered(), 0u) << "the walk has not reached them";
  debts->finished(c);
  EXPECT_EQ(debts->drop_covered(), 1u);
  EXPECT_EQ(debts->elsewhere(), std::vector<ElsewhereClaim>{claim(2)}) << "made since the walk began, and not landed on every member";
}

TEST_F(LedgerClaimDebts, ClaimsFoundAtTheOpenGoOnceEveryMemberIsWalkedThoughAnAttemptIsOutstanding) {
  {
    auto debts = open();
    const auto first = debts->owe({b, c}, {claim(1)});
    debts->landed(b, first);
    debts->landed(c, first);
    (void)debts->owe({b, c}, {claim(2)});
    EXPECT_EQ(debts->drop_covered(), 1u);
  }
  auto debts = open();
  EXPECT_EQ(debts->elsewhere(), (std::vector<ElsewhereClaim>{claim(1), claim(2)})) << "one let go is only made again";
  (void)debts->owe({b, c}, {claim(3)});
  for (const auto& behind : {b, c}) {
    EXPECT_EQ(debts->drop_covered(), 0u);
    ASSERT_TRUE(debts->next(behind));
    (void)debts->owe({b, c});
    debts->finished(behind);
  }
  EXPECT_EQ(debts->drop_covered(), 3u) << "each walk began after the third was made";
  EXPECT_EQ(debts->behind(), (std::vector<NodeId>{b, c})) << "each has an attempt outstanding";
}

TEST_F(LedgerClaimDebts, AMemberThatRunsNoStoreKeepsNoClaimBackAndStaysMarked) {
  auto debts = open();
  const auto ticket = debts->owe({b, c}, {claim(1)});
  debts->landed(b, ticket);
  debts->failed(c, ticket);
  EXPECT_FALSE(debts->next(b));
  EXPECT_EQ(debts->drop_covered(), 0u);
  EXPECT_EQ(debts->drop_covered({c}), 1u);
  EXPECT_EQ(debts->behind(), std::vector<NodeId>{c}) << "it is walked once it runs a store";
  EXPECT_EQ(debts->next(c), WalkCursor{});
}

TEST_F(LedgerClaimDebts, PastTheirBoundACommitIsRefusedAndNoneIsDropped) {
  auto debts = open(0x0e, 2);
  (void)debts->owe({b}, {claim(1), claim(2)});
  EXPECT_THROW((void)debts->owe({b, c}, {claim(3)}), ClaimDebtsFull);
  EXPECT_EQ(debts->elsewhere(), (std::vector<ElsewhereClaim>{claim(1), claim(2)}));
  EXPECT_EQ(debts->behind(), std::vector<NodeId>{b}) << "a refused commit marked a member";
  EXPECT_NE(debts->owe({b}, {claim(2)}), 0u) << "one already kept takes no room";
  EXPECT_NE(debts->owe({b, c}), 0u) << "a commit of objects held here is never refused";
}

TEST_F(LedgerClaimDebts, ALongWalkIsCompactedAndKeepsItsPlace) {
  {
    auto debts = open();
    debts->failed(b, debts->owe({b, c}, {claim(1)}));
    ASSERT_TRUE(debts->next(b));
    for (uint32_t n = 1; n <= 3000; ++n) debts->advanced(b, {Stage::data, id(n)});
    EXPECT_LT(debts->frames(), 1100u) << "compacted";
    EXPECT_FALSE(std::filesystem::exists(path().string() + ".next"));
  }
  auto debts = open();
  EXPECT_EQ(debts->next(b), (WalkCursor{Stage::data, id(3000)}));
  EXPECT_EQ(debts->behind(), (std::vector<NodeId>{b, c}));
  EXPECT_EQ(debts->elsewhere(), std::vector<ElsewhereClaim>{claim(1)});
}

// The claims of a store from before this record: which of them the peers lack, nobody knows.
TEST_F(LedgerClaimDebts, ARecordBegunMarksEveryMemberOnceAndNeverAgain) {
  {
    auto debts = open();
    EXPECT_TRUE(debts->begin({b, c}));
    EXPECT_EQ(debts->next(b), WalkCursor{}) << "walked, with no attempt made";
    debts->finished(b);
    EXPECT_FALSE(debts->begin({b, c}));
    EXPECT_EQ(debts->behind(), std::vector<NodeId>{c});
  }
  auto debts = open();
  EXPECT_FALSE(debts->begin({b, c})) << "the second open began it again";
  EXPECT_EQ(debts->behind(), std::vector<NodeId>{c});
}

TEST_F(LedgerClaimDebts, ACommitLandedBeforeTheRecordIsBegunDoesNotStandForTheClaimsBefore) {
  auto debts = open();
  const auto ticket = debts->owe({b});
  EXPECT_TRUE(debts->begin({b}));
  debts->landed(b, ticket);
  EXPECT_EQ(debts->next(b), WalkCursor{});
}

TEST_F(LedgerClaimDebts, ABeginningThatCannotBeWrittenIsMadeAtTheNextOpen) {
  {
    auto debts = open();
    (void)debts->owe({b});
    const test::FullAt full(path(), 10);
    EXPECT_THROW((void)debts->begin({b, c}), std::runtime_error);
  }
  auto debts = open();
  EXPECT_TRUE(debts->begin({b, c}));
  EXPECT_EQ(debts->behind(), (std::vector<NodeId>{b, c}));
}

TEST_F(LedgerClaimDebts, ACompactionKeepsThatTheRecordWasBegun) {
  {
    auto debts = open();
    EXPECT_TRUE(debts->begin({b}));
    for (uint32_t n = 1; n <= 600; ++n) {
      ASSERT_TRUE(debts->next(b)) << n;
      debts->finished(b);
      debts->failed(b, debts->owe({b}));
    }
    ASSERT_TRUE(debts->next(b));
    debts->finished(b);
    EXPECT_TRUE(debts->behind().empty());
    EXPECT_LT(debts->frames(), 1100u) << "compacted";
  }
  EXPECT_FALSE(open()->begin({b, c}));
}

TEST_F(LedgerClaimDebts, ACompactionThatNeverRenamedIsIgnored) {
  (void)open()->owe({b});
  std::ofstream(path().string() + ".next") << "a crash's half-written compaction";
  EXPECT_EQ(open()->behind(), std::vector<NodeId>{b});
  EXPECT_FALSE(std::filesystem::exists(path().string() + ".next"));
}

TEST_F(LedgerClaimDebts, AnotherKeyReadsNoMark) {
  (void)open()->owe({b});
  EXPECT_TRUE(open(0x0f)->behind().empty());
}

}  // namespace
}  // namespace dagda::ledger
