//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The owed copies' record (the maintainer's decision, 2026-12-03, on Ilmarinen's live cluster):
// a debt is durable once owe() returns, survives a restart, is forgotten once paid, and the
// journal is compacted without losing one. Sealed under the node-local key: another key reads
// nothing.

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "dagda/ledger/owed_copies.h"
#include "dagda/ledger/sealed_journal.h"
#include "dagda/test/fixtures/full_disk.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/root.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::ledger {
namespace {

store::ObjectId id(uint32_t n) {
  store::ObjectId out{};
  out.bytes[0] = static_cast<uint8_t>(n);
  out.bytes[1] = static_cast<uint8_t>(n >> 8);
  out.bytes[2] = static_cast<uint8_t>(n >> 16);
  return out;
}

dannan::status::ScopedLogger quiet() { return test::quiet_logger(); }
std::shared_ptr<const domain::StorageKey> key() { return test::key_of(0x0e); }

// Each test's root: the file system the record is written through.
class LedgerOwedCopies : public ::testing::Test {
 protected:
  dannan::storage::FileSystem& files() { return _ports.files(); }

 private:
  test::TestPorts _ports;
};

TEST_F(LedgerOwedCopies, ADebtSurvivesARestartUntilItIsPaid) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  {
    OwedCopies owed(path, key(), quiet(), files());
    EXPECT_EQ(owed.size(), 0u);
    EXPECT_FALSE(std::filesystem::exists(path)) << "nothing is created before the first debt";
    EXPECT_TRUE(owed.owe(id(1)));
    EXPECT_TRUE(owed.owe(id(2)));
    EXPECT_FALSE(owed.owe(id(1))) << "a debt already recorded is not written again";
    EXPECT_EQ(owed.frames(), 2u);
  }
  {
    OwedCopies owed(path, key(), quiet(), files());
    EXPECT_EQ(owed.owed(), (std::vector<store::ObjectId>{id(1), id(2)}));
    EXPECT_TRUE(owed.paid(id(1)));
    EXPECT_FALSE(owed.paid(id(1))) << "paid once";
    EXPECT_FALSE(owed.paid(id(9))) << "never owed";
  }
  OwedCopies owed(path, key(), quiet(), files());
  EXPECT_EQ(owed.owed(), std::vector<store::ObjectId>{id(2)});
  EXPECT_TRUE(owed.contains(id(2)));
  EXPECT_FALSE(owed.contains(id(1)));
}

TEST_F(LedgerOwedCopies, ADebtOwedAfterTheDiskWasFullOutlivesARestart) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  {
    OwedCopies owed(path, key(), quiet(), files());
    EXPECT_TRUE(owed.owe(id(1)));
    {
      const test::FullAt full(path, 10);
      EXPECT_THROW(owed.owe(id(2)), std::runtime_error);
    }
    EXPECT_TRUE(owed.owe(id(3)));
  }
  OwedCopies owed(path, key(), quiet(), files());
  EXPECT_EQ(owed.owed(), (std::vector<store::ObjectId>{id(1), id(3)}));
}

TEST_F(LedgerOwedCopies, AJournalFullOfPaidDebtsIsCompactedAndKeepsWhatIsOwed) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  {
    OwedCopies owed(path, key(), quiet(), files());
    for (uint32_t n = 0; n < 2000; ++n) ASSERT_TRUE(owed.owe(id(n)));
    // Every one paid but the last three: the journal shrinks to what is held.
    for (uint32_t n = 0; n < 1997; ++n) ASSERT_TRUE(owed.paid(id(n)));
    EXPECT_EQ(owed.size(), 3u);
    EXPECT_LT(owed.frames(), 1100u) << "compacted";
    EXPECT_FALSE(std::filesystem::exists(path.string() + ".next"));
    // Appends follow the compacted frames.
    ASSERT_TRUE(owed.owe(id(5000)));
  }
  OwedCopies owed(path, key(), quiet(), files());
  // In id order: 5000's first byte, 0x88, sorts before 1997's, 0xcd.
  EXPECT_EQ(owed.owed(), (std::vector<store::ObjectId>{id(5000), id(1997), id(1998), id(1999)}));
}

TEST_F(LedgerOwedCopies, ACompactionThatNeverRenamedIsIgnored) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  {
    OwedCopies owed(path, key(), quiet(), files());
    ASSERT_TRUE(owed.owe(id(7)));
  }
  std::ofstream(path.string() + ".next") << "a crash's half-written compaction";
  OwedCopies owed(path, key(), quiet(), files());
  EXPECT_EQ(owed.owed(), std::vector<store::ObjectId>{id(7)});
  EXPECT_FALSE(std::filesystem::exists(path.string() + ".next"));
}

TEST_F(LedgerOwedCopies, AnotherKeyReadsNoDebt) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  {
    OwedCopies owed(path, key(), quiet(), files());
    ASSERT_TRUE(owed.owe(id(3)));
  }
  OwedCopies other(path, test::key_of(0x0f), quiet(), files());
  EXPECT_EQ(other.size(), 0u);
}

// CONTROL debts (the maintainer's decision, 2026-12-06, Ilmarinen's check 7): an offer owed to
// every node known, and a claim owed under its dot and writer, kept apart from the DATA debts of
// the same id, durable once recorded, forgotten once paid.
ControlDebt offer(uint32_t n) {
  ControlDebt out;
  out.id = id(n);
  out.kind = ControlDebt::Kind::offer;
  return out;
}

ControlDebt claim(uint32_t n, uint64_t sequence, size_t writer_bytes) {
  ControlDebt out;
  out.id = id(n);
  out.kind = ControlDebt::Kind::claim;
  out.dot.origin.bytes.fill(0x5a);
  out.dot.sequence = sequence;
  out.sought = 2;
  out.writer.assign(writer_bytes, 0x77);
  return out;
}

TEST_F(LedgerOwedCopies, AControlDebtSurvivesARestartUntilItIsPaidApartFromTheDataDebts) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  // The longest writer the wire carries: an id and a prefix of 4096 bytes each.
  const auto long_claim = claim(1, 9, 1 + 4 + 4096 + 4 + 4096);
  {
    OwedCopies owed(path, key(), quiet(), files());
    EXPECT_EQ(owed.owe_control({offer(1), long_claim, claim(1, 10, 3)}), 3u);
    EXPECT_EQ(owed.owe_control({offer(1)}), 0u) << "a debt already recorded is not written again";
    EXPECT_EQ(owed.control_size(), 3u);
    EXPECT_TRUE(owed.control_contains(id(1)));
    EXPECT_FALSE(owed.contains(id(1))) << "a CONTROL debt is not a DATA debt";
    EXPECT_EQ(owed.size(), 0u);
    ASSERT_TRUE(owed.owe(id(1)));
  }
  {
    OwedCopies owed(path, key(), quiet(), files());
    const auto held = owed.owed_control();
    ASSERT_EQ(held.size(), 3u);
    EXPECT_NE(std::find(held.begin(), held.end(), long_claim), held.end()) << "the claim's dot, sought and writer came back";
    EXPECT_TRUE(owed.paid_control(long_claim));
    EXPECT_FALSE(owed.paid_control(long_claim)) << "paid once";
    EXPECT_FALSE(owed.paid_control(offer(2))) << "never owed";
    EXPECT_TRUE(owed.contains(id(1))) << "the DATA debt stands";
  }
  OwedCopies owed(path, key(), quiet(), files());
  EXPECT_EQ(owed.owed_control(), (std::vector<ControlDebt>{offer(1), claim(1, 10, 3)}));
  ASSERT_TRUE(owed.paid_control(offer(1)));
  ASSERT_TRUE(owed.paid_control(claim(1, 10, 3)));
  EXPECT_FALSE(owed.control_contains(id(1)));
  EXPECT_TRUE(owed.contains(id(1)));
}

// A collected object owes nothing (2026-12-16): every debt of its id goes at once, durably, and
// one whose object is back keeps its debts.
TEST_F(LedgerOwedCopies, WhatIsOwedOfAGoneObjectIsForgottenWholeAndOneStillHeldKeepsItsDebts) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  {
    OwedCopies owed(path, key(), quiet(), files());
    ASSERT_EQ(owed.owe_control({offer(1), claim(1, 9, 3), claim(1, 10, 3), offer(2), claim(3, 4, 3)}), 5u);
    ASSERT_TRUE(owed.owe(id(1)));
    EXPECT_EQ(owed.forget_control({id(1), id(2), id(7)}, [](const store::ObjectId& one) { return one != id(2); }), 3u);
    EXPECT_FALSE(owed.control_contains(id(1)));
    EXPECT_TRUE(owed.contains(id(1))) << "the DATA debt stands";
    EXPECT_EQ(owed.forget_control({id(1)}, [](const store::ObjectId&) { return true; }), 0u);
  }
  OwedCopies owed(path, key(), quiet(), files());
  EXPECT_EQ(owed.owed_control(), (std::vector<ControlDebt>{offer(2), claim(3, 4, 3)}));
}

TEST_F(LedgerOwedCopies, ACompactionKeepsTheControlDebts) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  {
    OwedCopies owed(path, key(), quiet(), files());
    ASSERT_EQ(owed.owe_control({offer(70000), claim(70001, 4, 40)}), 2u);
    for (uint32_t n = 0; n < 2000; ++n) ASSERT_TRUE(owed.owe(id(n)));
    for (uint32_t n = 0; n < 2000; ++n) ASSERT_TRUE(owed.paid(id(n)));
    EXPECT_LT(owed.frames(), 1100u) << "compacted";
  }
  OwedCopies owed(path, key(), quiet(), files());
  EXPECT_EQ(owed.size(), 0u);
  EXPECT_EQ(owed.owed_control(), (std::vector<ControlDebt>{offer(70000), claim(70001, 4, 40)}));
}

// Copies owed under a put's claim (2026-12-27): a member has to hold the claim beside the bytes, so
// an object's plain debt and each claimed one stand and are paid apart.
contract::PutClaim put(uint8_t space, uint8_t author, uint64_t number) {
  contract::PutClaim out;
  out.space.bytes.fill(space);
  out.author.bytes.fill(author);
  out.number = number;
  return out;
}

TEST_F(LedgerOwedCopies, TheDebtsOfOneObjectUnderEachClaimAreKeptAndPaidApart) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  const auto first = put(0x11, 0x22, 5);
  const auto later = put(0x11, 0x22, 7);
  const auto other = put(0x12, 0x22, 5);
  {
    OwedCopies owed(path, key(), quiet(), files());
    EXPECT_TRUE(owed.owe(id(1), later));
    EXPECT_TRUE(owed.owe(id(1)));
    EXPECT_TRUE(owed.owe(id(1), first)) << "an older put may still be open";
    EXPECT_TRUE(owed.owe(id(1), other));
    EXPECT_FALSE(owed.owe(id(1), later)) << "a debt already recorded is not written again";
    EXPECT_EQ(owed.frames(), 4u);
    EXPECT_EQ(owed.size(), 1u) << "one object";
    EXPECT_THROW(owed.owe(id(2), put(0, 0x22, 5)), std::invalid_argument);
    EXPECT_THROW(owed.owe(id(2), put(0x11, 0, 5)), std::invalid_argument);
    EXPECT_THROW(owed.owe(id(2), put(0x11, 0x22, 0)), std::invalid_argument);
  }
  {
    OwedCopies owed(path, key(), quiet(), files());
    EXPECT_EQ(owed.debts(), (std::vector<DataDebt>{{id(1), std::nullopt}, {id(1), first}, {id(1), later}, {id(1), other}}));
    EXPECT_TRUE(owed.paid(id(1)));
    EXPECT_TRUE(owed.paid(id(1), first));
    EXPECT_FALSE(owed.paid(id(1), first)) << "paid once";
    EXPECT_TRUE(owed.contains(id(1))) << "two claimed debts stand";
  }
  OwedCopies owed(path, key(), quiet(), files());
  EXPECT_EQ(owed.debts(), (std::vector<DataDebt>{{id(1), later}, {id(1), other}}));
  EXPECT_TRUE(owed.paid(id(1), later));
  EXPECT_TRUE(owed.paid(id(1), other));
  EXPECT_FALSE(owed.contains(id(1)));
  EXPECT_EQ(owed.size(), 0u);
}

// What a member said before a debt was recorded says nothing of it: an object deleted and written
// again while a pass is out owes its copies again, and the pass's older answers do not pay them.
TEST_F(LedgerOwedCopies, ADebtRecordedAgainAfterTheMarkIsNotPaidByOlderAnswers) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  const auto under = put(0x11, 0x22, 5);
  {
    OwedCopies owed(path, key(), quiet(), files());
    ASSERT_TRUE(owed.owe(id(1)));
    ASSERT_TRUE(owed.owe(id(1), under));
    ASSERT_TRUE(owed.owe(id(2)));
    const auto since = owed.mark();
    EXPECT_FALSE(owed.owe(id(1))) << "held already, so nothing is written";
    ASSERT_TRUE(owed.owe(id(3)));
    EXPECT_EQ(owed.frames(), 4u);
    EXPECT_FALSE(owed.paid(id(1), std::nullopt, since)) << "recorded again since";
    EXPECT_FALSE(owed.paid(id(3), std::nullopt, since)) << "recorded since";
    EXPECT_TRUE(owed.paid(id(1), under, since)) << "its debt under the claim is another";
    EXPECT_TRUE(owed.paid(id(2), std::nullopt, since));
    EXPECT_FALSE(owed.paid(id(2), std::nullopt, since)) << "paid once";
    EXPECT_EQ(owed.owed(), (std::vector<store::ObjectId>{id(1), id(3)}));
    EXPECT_TRUE(owed.paid(id(1), std::nullopt, owed.mark())) << "a later pass's answers pay it";
  }
  OwedCopies owed(path, key(), quiet(), files());
  EXPECT_EQ(owed.owed(), std::vector<store::ObjectId>{id(3)});
  EXPECT_TRUE(owed.paid(id(3), std::nullopt, owed.mark())) << "a debt kept from before a restart is older than any mark";
}

TEST_F(LedgerOwedCopies, AControlDebtRecordedAgainAfterTheMarkIsNotPaidByOlderAnswers) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  {
    OwedCopies owed(path, key(), quiet(), files());
    ASSERT_EQ(owed.owe_control({offer(1), claim(1, 10, 3), offer(2)}), 3u);
    const auto since = owed.mark();
    EXPECT_EQ(owed.owe_control({offer(1), offer(3)}), 1u);
    EXPECT_FALSE(owed.paid_control(offer(1), since)) << "recorded again since";
    EXPECT_FALSE(owed.paid_control(offer(3), since)) << "recorded since";
    EXPECT_TRUE(owed.paid_control(claim(1, 10, 3), since)) << "the claim's debt is another";
    EXPECT_TRUE(owed.paid_control(offer(2), since));
    EXPECT_EQ(owed.owed_control(), (std::vector<ControlDebt>{offer(1), offer(3)}));
    EXPECT_TRUE(owed.paid_control(offer(1), owed.mark())) << "a later pass's answers pay it";
  }
  OwedCopies owed(path, key(), quiet(), files());
  EXPECT_TRUE(owed.paid_control(offer(3), owed.mark())) << "a debt kept from before a restart is older than any mark";
}

TEST_F(LedgerOwedCopies, ACompactionKeepsTheClaimsCopiesAreOwedUnder) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  auto under = offer(70001);
  under.put = put(0x11, 0x22, 9);
  {
    OwedCopies owed(path, key(), quiet(), files());
    ASSERT_TRUE(owed.owe(id(70000), put(0x11, 0x22, 5)));
    ASSERT_EQ(owed.owe_control({under}), 1u);
    for (uint32_t n = 0; n < 2000; ++n) ASSERT_TRUE(owed.owe(id(n)));
    for (uint32_t n = 0; n < 2000; ++n) ASSERT_TRUE(owed.paid(id(n)));
    EXPECT_LT(owed.frames(), 1100u) << "compacted";
  }
  OwedCopies owed(path, key(), quiet(), files());
  EXPECT_EQ(owed.debts(), (std::vector<DataDebt>{{id(70000), put(0x11, 0x22, 5)}}));
  EXPECT_EQ(owed.owed_control(), std::vector<ControlDebt>{under});
}

TEST_F(LedgerOwedCopies, AnOfferUnderAClaimIsOwedApartFromAPlainOne) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  auto under = offer(1);
  under.put = put(0x11, 0x22, 9);
  auto wrong = claim(1, 4, 3);
  wrong.put = under.put;
  {
    OwedCopies owed(path, key(), quiet(), files());
    EXPECT_EQ(owed.owe_control({offer(1), under, under}), 2u);
    EXPECT_THROW(owed.owe_control({wrong}), std::invalid_argument) << "a commit's claim is under no put";
    EXPECT_TRUE(owed.paid_control(offer(1)));
  }
  OwedCopies owed(path, key(), quiet(), files());
  EXPECT_EQ(owed.owed_control(), std::vector<ControlDebt>{under});
  EXPECT_EQ(owed.forget_control({id(1)}, [](const store::ObjectId&) { return true; }), 1u) << "a gone object owes nothing under a claim either";
  EXPECT_FALSE(owed.control_contains(id(1)));
}

// What 0.7.0 makes of a journal: its own replay, which knows the two DATA operations and refuses
// every other frame, and the store with it. The journal under it has not changed since.
std::vector<store::ObjectId> read_by_0_7_0(dannan::storage::FileSystem& files, const std::filesystem::path& path) {
  std::set<store::ObjectId> owed;
  SealedJournal journal(path, key(), OwedCopies::aad, 256, quiet(), files);
  journal.replay(
      [&](std::span<const uint8_t> frame) {
        if (frame.size() != 33) throw SealedJournal::Refused("an owed-copies frame of " + std::to_string(frame.size()) + " bytes");
        store::ObjectId id;
        std::copy(frame.begin() + 1, frame.end(), id.bytes.begin());
        if (frame[0] == 1)
          owed.insert(id);
        else if (frame[0] == 2)
          owed.erase(id);
        else
          throw SealedJournal::Refused("an owed-copies operation " + std::to_string(frame[0]));
      },
      9216, "owed copies");
  return {owed.begin(), owed.end()};
}

// The last CONTROL debt paid takes every CONTROL frame with it, so the version before them opens
// the store again (Macha's finding, 2026-12-11).
TEST_F(LedgerOwedCopies, TheLastControlDebtPaidLeavesAJournalAnOlderVersionReads) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  OwedCopies owed(path, key(), quiet(), files());
  ASSERT_TRUE(owed.owe(id(7)));
  ASSERT_EQ(owed.owe_control({offer(1), claim(2, 9, 40)}), 2u);
  ASSERT_TRUE(owed.paid_control(offer(1)));
  EXPECT_THROW((void)read_by_0_7_0(files(), path), SealedJournal::Refused) << "one is still owed";
  ASSERT_TRUE(owed.paid_control(claim(2, 9, 40)));
  EXPECT_EQ(read_by_0_7_0(files(), path), std::vector<store::ObjectId>{id(7)});
  ASSERT_TRUE(owed.paid(id(7)));
  EXPECT_TRUE(read_by_0_7_0(files(), path).empty());
  // And with nothing else held.
  ASSERT_EQ(owed.owe_control({offer(3)}), 1u);
  ASSERT_TRUE(owed.paid_control(offer(3)));
  EXPECT_TRUE(read_by_0_7_0(files(), path).empty());
  EXPECT_EQ(owed.frames(), 0u);
}

// Versions 0.8.0 to 0.8.4 left the frames of paid CONTROL debts. The next open takes them out. With
// many DATA debts held this version leaves them too until then, so that a payment never rewrites a
// long journal: that is how the case makes one.
TEST_F(LedgerOwedCopies, AnOpenTakesOutThePaidControlFramesAnEarlierRunLeft) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  std::vector<store::ObjectId> held;
  {
    OwedCopies owed(path, key(), quiet(), files());
    for (uint32_t n = 0; n < 1100; ++n) {
      ASSERT_TRUE(owed.owe(id(n)));
      held.push_back(id(n));
    }
    ASSERT_EQ(owed.owe_control({offer(1)}), 1u);
    ASSERT_TRUE(owed.paid_control(offer(1)));
    EXPECT_EQ(owed.frames(), 1102u);
  }
  EXPECT_THROW((void)read_by_0_7_0(files(), path), SealedJournal::Refused);
  std::sort(held.begin(), held.end());
  {
    OwedCopies owed(path, key(), quiet(), files());
    EXPECT_EQ(owed.frames(), 1100u);
    EXPECT_EQ(owed.owed(), held);
  }
  EXPECT_EQ(read_by_0_7_0(files(), path), held);
}

// Debts that come and go one at a time leave nothing held when the journal is due its compaction:
// it stays small on the disk, nothing warns, and an older version reads it.
TEST_F(LedgerOwedCopies, AJournalWithNothingOwedDoesNotGrow) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  const auto sink = std::make_shared<test::RecordingSink>();
  {
    OwedCopies owed(path, key(), test::logger_into(sink), files());
    uintmax_t largest = 0;
    for (uint32_t n = 0; n < 3000; ++n) {
      ASSERT_TRUE(owed.owe(id(n)));
      // The journal at its fullest before the first compaction is the bound for ever after.
      const auto size = std::filesystem::file_size(path);
      if (n <= 512) largest = std::max(largest, size);
      ASSERT_LE(size, largest) << "after " << n;
      ASSERT_TRUE(owed.paid(id(n)));
      ASSERT_LE(owed.frames(), 1026u) << "after " << n;
    }
    EXPECT_TRUE(read_by_0_7_0(files(), path).empty());
    ASSERT_TRUE(owed.owe(id(5000)));
  }
  EXPECT_FALSE(test::saw(*sink, "compaction failed"));
  EXPECT_EQ(read_by_0_7_0(files(), path), std::vector<store::ObjectId>{id(5000)});
  OwedCopies owed(path, key(), quiet(), files());
  EXPECT_EQ(owed.owed(), std::vector<store::ObjectId>{id(5000)});
}

TEST_F(LedgerOwedCopies, RefusesToRunWithoutAKey) { EXPECT_THROW(OwedCopies(std::filesystem::path("x"), nullptr, quiet(), files()), std::invalid_argument); }

// Debts recorded together are owed together: where the disk has room for the first alone, none is, here or after a
// restart, and the same call goes through once there is room.
TEST_F(LedgerOwedCopies, DebtsTheDiskCutShortAreNoneOfThemOwed) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  const std::vector<ControlDebt> debts{offer(1), offer(2)};
  {
    OwedCopies owed(path, key(), quiet(), files());
    ASSERT_EQ(owed.owe_control({offer(9)}), 1u);
    const auto one = std::filesystem::file_size(path);
    {
      const test::FullAt full(path, one + 10);
      EXPECT_THROW(owed.owe_control(debts), std::runtime_error);
    }
    EXPECT_EQ(owed.control_size(), 1u);
    EXPECT_EQ(owed.frames(), 1u);
    EXPECT_EQ(OwedCopies(path, key(), quiet(), files()).control_size(), 1u);
    EXPECT_EQ(owed.owe_control(debts), 2u);
  }
  EXPECT_EQ(OwedCopies(path, key(), quiet(), files()).control_size(), 3u);
}

}  // namespace
}  // namespace dagda::ledger
