//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/contract/time_budget.h"

#include <gtest/gtest.h>

#include <chrono>
#include <stdexcept>

#include "dannan/test/fixtures/stepped_time.h"

namespace dagda::contract {
namespace {

using namespace std::chrono_literals;

// The rule itself: over an hour of user access without a gap, the work gets its share, no less
// than it was promised and no more than one run over it.
TEST(TimeBudget, OverAnHourOfUserAccessTheWorkGetsItsShare) {
  for (const double share : {0.10, 0.50}) {
    dannan::test::SteppedTime time;
    TimeBudget budget(5s);
    TimeBudget::Duration used{};
    for (int pass = 0; pass < 3600; ++pass) {
      budget.earn(time.now(), share, true);
      if (budget.open()) {
        budget.spend(300ms);  // Longer than a tenth of the second a pass comes round in.
        used += 300ms;
      }
      time.advance(1s);
    }
    const auto promised = std::chrono::duration<double>(1h).count() * share;
    EXPECT_NEAR(std::chrono::duration<double>(used).count(), std::min(promised, 0.3 * 3600), 1.0) << share;
  }
}

TEST(TimeBudget, AnIdleNodeLimitsNothingAndLeavesNoDebt) {
  dannan::test::SteppedTime time;
  TimeBudget budget(5s);
  budget.earn(time.now(), 0.10, false);
  EXPECT_TRUE(budget.open());
  EXPECT_EQ(budget.slice(3), TimeBudget::Duration::max());
  budget.spend(1h);
  time.advance(1s);
  budget.earn(time.now(), 0.10, true);
  EXPECT_TRUE(budget.open()) << "what an idle node spent is not owed when a user comes";
  EXPECT_EQ(budget.slice(1), 100ms);
}

TEST(TimeBudget, ARunPastItIsADebtPaidBeforeTheNext) {
  dannan::test::SteppedTime time;
  TimeBudget budget(5s);
  budget.earn(time.now(), 0.10, true);
  time.advance(1s);
  budget.earn(time.now(), 0.10, true);
  budget.spend(300ms);
  time.advance(2s);
  budget.earn(time.now(), 0.10, true);
  EXPECT_FALSE(budget.open());
  EXPECT_EQ(budget.slice(1), 0ms);
  time.advance(1s);
  budget.earn(time.now(), 0.10, true);
  EXPECT_TRUE(budget.open());
}

TEST(TimeBudget, ALongWaitBanksNoMoreThanTheBurst) {
  dannan::test::SteppedTime time;
  TimeBudget budget(5s);
  budget.earn(time.now(), 0.50, true);
  time.advance(48h);
  budget.earn(time.now(), 0.50, true);
  EXPECT_EQ(budget.slice(1), 5s);
}

TEST(TimeBudget, EachStageGetsAPartAndWhatOneLeavesGoesOn) {
  dannan::test::SteppedTime time;
  TimeBudget budget(5s);
  budget.earn(time.now(), 0.10, true);
  time.advance(4s);
  budget.earn(time.now(), 0.10, true);
  EXPECT_EQ(budget.slice(4), 100ms);
  budget.spend(100ms);
  EXPECT_EQ(budget.slice(3), 100ms);  // The next used nothing.
  EXPECT_EQ(budget.slice(2), 150ms);
}

TEST(TimeBudget, ABurstOfNothingIsRefused) { EXPECT_THROW(TimeBudget(0ms), std::invalid_argument); }

}  // namespace
}  // namespace dagda::contract
