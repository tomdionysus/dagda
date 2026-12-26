//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The hold of a running operation (design, "Space reachability", forced tests 7, 8 and 11f): what it
// put or read stays until it ends, a delete that checked first is told of, and nothing is kept after.

#include <gtest/gtest.h>

#include <optional>
#include <vector>

#include "dagda/ledger/holds.h"
#include "dagda/store/object_lock.h"

namespace dagda::ledger {
namespace {

using store::ObjectId;

ObjectId id_of(uint8_t n) {
  ObjectId out{};
  out.bytes[0] = n;
  return out;
}

TEST(LedgerHolds, AnIdIsHeldUntilTheLastHoldOnItEnds) {
  store::ClaimLocks locks;
  Holds holds(locks);
  const std::vector<ObjectId> one{id_of(1)};
  const std::vector<ObjectId> both{id_of(1), id_of(2)};
  EXPECT_FALSE(holds.held(id_of(1)));
  std::optional<Hold> first(std::in_place, holds);
  EXPECT_TRUE(first->add(one).empty());
  // Held once by one operation, however often it adds it.
  EXPECT_TRUE(first->add(one).empty());
  {
    Hold second(holds);
    EXPECT_TRUE(second.add(both).empty());
    EXPECT_TRUE(holds.held(id_of(2)));
  }
  EXPECT_TRUE(holds.held(id_of(1)));
  EXPECT_FALSE(holds.held(id_of(2)));
  EXPECT_EQ(holds.size(), 1u);
  first.reset();
  EXPECT_FALSE(holds.held(id_of(1)));
  // Nothing is kept of a hold that has ended.
  EXPECT_EQ(holds.size(), 0u);
}

TEST(LedgerHolds, AHoldThatComesAfterADeletesCheckIsToldTheObjectIsGoing) {
  store::ClaimLocks locks;
  Holds holds(locks);
  const std::vector<ObjectId> ids{id_of(1), id_of(2)};
  Hold hold(holds);
  {
    const auto going = locks.deletion(id_of(1), [&] { return holds.held(id_of(1)); });
    ASSERT_FALSE(going.claimed());
    EXPECT_EQ(hold.add(ids), std::vector<ObjectId>{id_of(1)});
  }
  // It is held all the same: the caller writes it again, and the next delete finds the hold.
  const auto next = locks.deletion(id_of(1), [&] { return holds.held(id_of(1)); });
  EXPECT_TRUE(next.claimed());
}

}  // namespace
}  // namespace dagda::ledger
