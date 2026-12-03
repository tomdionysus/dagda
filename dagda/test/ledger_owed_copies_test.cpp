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

TEST(LedgerOwedCopies, RefusesToRunWithoutAKey) { EXPECT_THROW(OwedCopies(std::filesystem::path("x"), nullptr, quiet()), std::invalid_argument); }

}  // namespace
}  // namespace dagda::ledger
