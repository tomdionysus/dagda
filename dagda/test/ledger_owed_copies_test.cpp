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
#include <vector>

#include "dagda/ledger/owed_copies.h"
#include "dagda/test/fixtures/ledger.h"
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

TEST(LedgerOwedCopies, ADebtSurvivesARestartUntilItIsPaid) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  {
    OwedCopies owed(path, key(), quiet());
    EXPECT_EQ(owed.size(), 0u);
    EXPECT_FALSE(std::filesystem::exists(path)) << "nothing is created before the first debt";
    EXPECT_TRUE(owed.owe(id(1)));
    EXPECT_TRUE(owed.owe(id(2)));
    EXPECT_FALSE(owed.owe(id(1))) << "a debt already recorded is not written again";
    EXPECT_EQ(owed.frames(), 2u);
  }
  {
    OwedCopies owed(path, key(), quiet());
    EXPECT_EQ(owed.owed(), (std::vector<store::ObjectId>{id(1), id(2)}));
    EXPECT_TRUE(owed.paid(id(1)));
    EXPECT_FALSE(owed.paid(id(1))) << "paid once";
    EXPECT_FALSE(owed.paid(id(9))) << "never owed";
  }
  OwedCopies owed(path, key(), quiet());
  EXPECT_EQ(owed.owed(), std::vector<store::ObjectId>{id(2)});
  EXPECT_TRUE(owed.contains(id(2)));
  EXPECT_FALSE(owed.contains(id(1)));
}

TEST(LedgerOwedCopies, AJournalFullOfPaidDebtsIsCompactedAndKeepsWhatIsOwed) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  {
    OwedCopies owed(path, key(), quiet());
    for (uint32_t n = 0; n < 2000; ++n) ASSERT_TRUE(owed.owe(id(n)));
    // Every one paid but the last three: the journal shrinks to what is held.
    for (uint32_t n = 0; n < 1997; ++n) ASSERT_TRUE(owed.paid(id(n)));
    EXPECT_EQ(owed.size(), 3u);
    EXPECT_LT(owed.frames(), 1100u) << "compacted";
    EXPECT_FALSE(std::filesystem::exists(path.string() + ".next"));
    // Appends follow the compacted frames.
    ASSERT_TRUE(owed.owe(id(5000)));
  }
  OwedCopies owed(path, key(), quiet());
  // In id order: 5000's first byte, 0x88, sorts before 1997's, 0xcd.
  EXPECT_EQ(owed.owed(), (std::vector<store::ObjectId>{id(5000), id(1997), id(1998), id(1999)}));
}

TEST(LedgerOwedCopies, ACompactionThatNeverRenamedIsIgnored) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  {
    OwedCopies owed(path, key(), quiet());
    ASSERT_TRUE(owed.owe(id(7)));
  }
  std::ofstream(path.string() + ".next") << "a crash's half-written compaction";
  OwedCopies owed(path, key(), quiet());
  EXPECT_EQ(owed.owed(), std::vector<store::ObjectId>{id(7)});
  EXPECT_FALSE(std::filesystem::exists(path.string() + ".next"));
}

TEST(LedgerOwedCopies, AnotherKeyReadsNoDebt) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  {
    OwedCopies owed(path, key(), quiet());
    ASSERT_TRUE(owed.owe(id(3)));
  }
  OwedCopies other(path, test::key_of(0x0f), quiet());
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

TEST(LedgerOwedCopies, AControlDebtSurvivesARestartUntilItIsPaidApartFromTheDataDebts) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  // The longest writer the wire carries: an id and a prefix of 4096 bytes each.
  const auto long_claim = claim(1, 9, 1 + 4 + 4096 + 4 + 4096);
  {
    OwedCopies owed(path, key(), quiet());
    EXPECT_EQ(owed.owe_control({offer(1), long_claim, claim(1, 10, 3)}), 3u);
    EXPECT_EQ(owed.owe_control({offer(1)}), 0u) << "a debt already recorded is not written again";
    EXPECT_EQ(owed.control_size(), 3u);
    EXPECT_TRUE(owed.control_contains(id(1)));
    EXPECT_FALSE(owed.contains(id(1))) << "a CONTROL debt is not a DATA debt";
    EXPECT_EQ(owed.size(), 0u);
    ASSERT_TRUE(owed.owe(id(1)));
  }
  {
    OwedCopies owed(path, key(), quiet());
    const auto held = owed.owed_control();
    ASSERT_EQ(held.size(), 3u);
    EXPECT_NE(std::find(held.begin(), held.end(), long_claim), held.end()) << "the claim's dot, sought and writer came back";
    EXPECT_TRUE(owed.paid_control(long_claim));
    EXPECT_FALSE(owed.paid_control(long_claim)) << "paid once";
    EXPECT_FALSE(owed.paid_control(offer(2))) << "never owed";
    EXPECT_TRUE(owed.contains(id(1))) << "the DATA debt stands";
  }
  OwedCopies owed(path, key(), quiet());
  EXPECT_EQ(owed.owed_control(), (std::vector<ControlDebt>{offer(1), claim(1, 10, 3)}));
  ASSERT_TRUE(owed.paid_control(offer(1)));
  ASSERT_TRUE(owed.paid_control(claim(1, 10, 3)));
  EXPECT_FALSE(owed.control_contains(id(1)));
  EXPECT_TRUE(owed.contains(id(1)));
}

TEST(LedgerOwedCopies, ACompactionKeepsTheControlDebts) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  {
    OwedCopies owed(path, key(), quiet());
    ASSERT_EQ(owed.owe_control({offer(70000), claim(70001, 4, 40)}), 2u);
    for (uint32_t n = 0; n < 2000; ++n) ASSERT_TRUE(owed.owe(id(n)));
    for (uint32_t n = 0; n < 2000; ++n) ASSERT_TRUE(owed.paid(id(n)));
    EXPECT_LT(owed.frames(), 1100u) << "compacted";
  }
  OwedCopies owed(path, key(), quiet());
  EXPECT_EQ(owed.size(), 0u);
  EXPECT_EQ(owed.owed_control(), (std::vector<ControlDebt>{offer(70000), claim(70001, 4, 40)}));
}

TEST(LedgerOwedCopies, RefusesToRunWithoutAKey) { EXPECT_THROW(OwedCopies(std::filesystem::path("x"), nullptr, quiet()), std::invalid_argument); }

}  // namespace
}  // namespace dagda::ledger
