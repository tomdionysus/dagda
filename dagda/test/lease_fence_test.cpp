//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The epoch fence (plan, "Store: leases and claimed collections";
// requirement E9, new: Macha never checks one): every action under a lease
// carries its epoch and the receiver refuses a lower one.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

#include "dagda/lease/fence.h"
#include "dagda/test/fixtures/lease.h"

namespace dagda::lease {
namespace {

using dagda::test::node_of;

TEST(LeaseFence, ALowerEpochsActionIsRefused) {
  EpochFence fence;
  EXPECT_FALSE(fence.highest("shard/1").has_value());
  EXPECT_TRUE(fence.admit("shard/1", 1).admitted);
  EXPECT_TRUE(fence.admit("shard/1", 2).admitted);
  const auto stale = fence.admit("shard/1", 1);
  EXPECT_FALSE(stale.admitted);
  EXPECT_EQ(stale.highest, 2u);
  EXPECT_EQ(stale.why, "epoch 1 is below the lease's epoch 2");
  // The holder's own epoch, again: admitted.
  EXPECT_TRUE(fence.admit("shard/1", 2).admitted);
  // Each lease has its own floor.
  EXPECT_TRUE(fence.admit("shard/2", 1).admitted);
  EXPECT_EQ(fence.highest("shard/1"), 2u);
}

// A receiver that has merged a takeover refuses the old holder before the
// new one has acted at all.
TEST(LeaseFence, AMergedTakeoverRaisesTheFloor) {
  EpochFence fence;
  EXPECT_TRUE(fence.admit("sweep", 1).admitted);
  fence.observe("sweep", Lease{node_of(2), 2, 900});
  EXPECT_FALSE(fence.admit("sweep", 1).admitted);
  EXPECT_TRUE(fence.admit("sweep", 2).admitted);
  // Observing an older record lowers nothing.
  fence.observe("sweep", Lease{node_of(1), 1, 100});
  EXPECT_EQ(fence.highest("sweep"), 2u);
}

// Names can come from peers, so the fence keeps a bounded number: past the
// bound the least recently admitted or observed name goes, and is then known
// as nothing is (the audit, D9).
TEST(LeaseFence, PastItsBoundTheLeastRecentlySeenNameIsForgotten) {
  EXPECT_GE(EpochFenceOptions{}.max_names, 65536u);
  EpochFence fence(EpochFenceOptions{3});
  EXPECT_TRUE(fence.admit("a", 5).admitted);
  fence.observe("b", Lease{node_of(1), 6, 100});
  EXPECT_TRUE(fence.admit("c", 7).admitted);
  // "a" seen again: "b" is now the oldest.
  EXPECT_TRUE(fence.admit("a", 5).admitted);
  EXPECT_TRUE(fence.admit("d", 8).admitted);
  EXPECT_EQ(fence.size(), 3u);
  EXPECT_FALSE(fence.highest("b").has_value());
  EXPECT_EQ(fence.highest("a"), 5u);
  EXPECT_EQ(fence.highest("c"), 7u);
  EXPECT_EQ(fence.highest("d"), 8u);
  // The floors kept still refuse.
  EXPECT_FALSE(fence.admit("a", 4).admitted);
  fence.observe("e", Lease{node_of(1), 9, 100});
  EXPECT_EQ(fence.size(), 3u);
  EXPECT_FALSE(fence.highest("c").has_value());
  EXPECT_THROW(EpochFence(EpochFenceOptions{0}), std::invalid_argument);
}

TEST(LeaseFence, ThePureCheckAgainstARecord) {
  EXPECT_TRUE(lease::fence(std::nullopt, 1).admitted);
  EXPECT_TRUE(lease::fence(Lease{node_of(1), 2, 1}, 2).admitted);
  EXPECT_TRUE(lease::fence(Lease{node_of(1), 2, 1}, 3).admitted);
  const auto refused = lease::fence(Lease{node_of(1), 2, 1}, 1);
  EXPECT_FALSE(refused.admitted);
  EXPECT_EQ(refused.highest, 2u);
}

// Two sides of a split may each grant a name at one epoch. A receiver both reach
// admits the first holder it knows there and no other, whatever order they come in
// and however often, and the second once it is granted past that epoch.
TEST(LeaseFence, TwoHoldersAtOneEpochAreNeverBothAdmitted) {
  for (const bool observed : {false, true}) {
    SCOPED_TRACE(observed ? "first known by its record" : "first known by its action");
    EpochFence fence;
    if (observed) fence.observe("shard/1", Lease{node_of(1), 4, 100});
    EXPECT_TRUE(fence.admit("shard/1", 4, node_of(1)).admitted);
    const auto other = fence.admit("shard/1", 4, node_of(2));
    EXPECT_FALSE(other.admitted);
    EXPECT_EQ(other.highest, 4u);
    EXPECT_NE(other.why.find("another holder"), std::string::npos) << other.why;
    // A refusal changes nothing, and the fold's record of the other does not either.
    fence.observe("shard/1", Lease{node_of(2), 4, 900});
    EXPECT_FALSE(fence.admit("shard/1", 4, node_of(2)).admitted);
    EXPECT_TRUE(fence.admit("shard/1", 4, node_of(1)).admitted);
    // Granted past it, the second is the lease's and the first is stale.
    EXPECT_TRUE(fence.admit("shard/1", 5, node_of(2)).admitted);
    EXPECT_FALSE(fence.admit("shard/1", 4, node_of(1)).admitted);
    EXPECT_FALSE(fence.admit("shard/1", 5, node_of(1)).admitted);
  }
}

// What the check by epoch alone says it cannot do, and that it takes nothing from the other:
// an epoch first known without its holder goes to the first holder that brings it.
TEST(LeaseFence, AnEpochKnownWithoutItsHolderGoesToTheFirstThatBringsIt) {
  EpochFence fence;
  EXPECT_TRUE(fence.admit("sweep", 3).admitted);
  EXPECT_TRUE(fence.admit("sweep", 3, node_of(2)).admitted);
  EXPECT_FALSE(fence.admit("sweep", 3, node_of(1)).admitted);
  EXPECT_TRUE(fence.admit("sweep", 3).admitted) << "by epoch alone, whoever brings it";
  EXPECT_FALSE(fence.admit("sweep", 3, node_of(1)).admitted) << "and the holder known there stands";
}

// A release ends at the epoch after its lease's, so the holder that let go is refused by a
// receiver that has the release, and the next holder, granted past it, is not.
TEST(LeaseFence, AReleaseRefusesTheHolderThatLetGo) {
  EpochFence fence;
  EXPECT_TRUE(fence.admit("sweep", 1, node_of(1)).admitted);
  fence.observe("sweep", Lease{NodeId{}, 2, 100});
  EXPECT_FALSE(fence.admit("sweep", 1, node_of(1)).admitted);
  EXPECT_TRUE(fence.admit("sweep", 3, node_of(1)).admitted);
}

// Concurrent senders with mixed epochs: the floor only rises, it ends at the
// highest epoch sent, and every refusal names a floor above its epoch.
TEST(LeaseFence, ConcurrentActionsNeverLowerTheFloor) {
  EpochFence fence;
  std::atomic<uint64_t> highest_sent{0};
  std::atomic<int> violations{0};
  std::vector<std::thread> senders;
  for (int t = 0; t < 8; ++t) {
    senders.emplace_back([&, t] {
      std::mt19937_64 random(static_cast<uint64_t>(t));
      uint64_t floor_seen = 0;
      for (int i = 0; i < 2000; ++i) {
        const uint64_t epoch = 1 + random() % 50;
        uint64_t sent = highest_sent.load();
        while (epoch > sent && !highest_sent.compare_exchange_weak(sent, epoch)) {
        }
        const auto decision = fence.admit(t % 2 ? "a" : "b", epoch);
        if (t % 2) {
          if (decision.highest < floor_seen) ++violations;
          floor_seen = decision.highest;
        }
        if (!decision.admitted && decision.highest <= epoch) ++violations;
        if (decision.admitted && decision.highest < epoch) ++violations;
      }
    });
  }
  for (auto& sender : senders) sender.join();
  EXPECT_EQ(violations.load(), 0);
  EXPECT_EQ(std::max(*fence.highest("a"), *fence.highest("b")), highest_sent.load());
}

}  // namespace
}  // namespace dagda::lease
