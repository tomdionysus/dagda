//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/contract/turn_order.h"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <stdexcept>

#include "dagda/contract/time_budget.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace dagda::contract {
namespace {

using namespace std::chrono_literals;

constexpr std::array groups{BackgroundGroup::inventory, BackgroundGroup::collector, BackgroundGroup::repair, BackgroundGroup::local};

// Every group's runs are longer than a pass earns, so each puts the budget in debt: all four
// still run, and as often as each other, over an hour of user access without a gap. The inventory is
// asked for in every pass by an owner that commits before each one.
TEST(TurnOrder, NoGroupIsStarvedByTheOneThatAsksFirst) {
  dannan::test::SteppedTime time;
  TimeBudget budget(5s);
  TurnOrder order(10s);
  std::array<int, groups.size()> ran{};
  for (int pass = 0; pass < 3600; ++pass) {
    budget.earn(time.now(), 0.10, true);
    for (size_t at = 0; at < groups.size(); ++at) {
      if (!order.take(groups.at(at), time.now(), true, budget.open())) continue;
      ++ran.at(at);
      budget.spend(300ms);
    }
    time.advance(1s);
  }
  for (const int count : ran) EXPECT_NEAR(count, 300, 2);
}

TEST(TurnOrder, WithTheBudgetOpenAllRunInOnePass) {
  dannan::test::SteppedTime time;
  TurnOrder order(10s);
  for (const auto group : groups) EXPECT_TRUE(order.take(group, time.now(), true, true));
}

TEST(TurnOrder, TheOneRefusedLongestGoesFirst) {
  dannan::test::SteppedTime time;
  TurnOrder order(10s);
  EXPECT_FALSE(order.take(BackgroundGroup::repair, time.now(), true, false));
  EXPECT_FALSE(order.take(BackgroundGroup::local, time.now(), true, false));
  time.advance(1s);
  EXPECT_FALSE(order.take(BackgroundGroup::collector, time.now(), true, true)) << "repair has waited longer";
  EXPECT_TRUE(order.take(BackgroundGroup::repair, time.now(), true, true));
  EXPECT_TRUE(order.take(BackgroundGroup::local, time.now(), true, true));
  EXPECT_TRUE(order.take(BackgroundGroup::collector, time.now(), true, true));
}

// An owner that drives only some stages, or a collector that has settled, stops asking: the others
// do not wait for it.
TEST(TurnOrder, AGroupThatStopsAskingHoldsNobodyBack) {
  dannan::test::SteppedTime time;
  TurnOrder order(10s);
  EXPECT_FALSE(order.take(BackgroundGroup::repair, time.now(), true, false));
  time.advance(10s);
  EXPECT_FALSE(order.take(BackgroundGroup::local, time.now(), true, true));
  time.advance(1s);
  EXPECT_TRUE(order.take(BackgroundGroup::local, time.now(), true, true));
}

TEST(TurnOrder, WithNoUserPresentNobodyWaits) {
  dannan::test::SteppedTime time;
  TurnOrder order(10s);
  EXPECT_FALSE(order.take(BackgroundGroup::repair, time.now(), true, false));
  EXPECT_TRUE(order.take(BackgroundGroup::local, time.now(), false, false));
  EXPECT_TRUE(order.take(BackgroundGroup::repair, time.now(), false, false));
}

TEST(TurnOrder, ALapseOfNothingIsRefused) { EXPECT_THROW(TurnOrder(0ms), std::invalid_argument); }

}  // namespace
}  // namespace dagda::contract
