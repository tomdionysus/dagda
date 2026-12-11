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
#include <string>
#include <thread>
#include <vector>

#include "dagda/lease/fence.h"
#include "dagda/test/fixtures/lease.h"

namespace dagda::lease {
namespace {

using dagda::test::node_of;

// A grant made by store `author` in the start tagged `tag`.
GrantId grant_of(uint8_t author, uint8_t tag) {
  GrantId grant{node_of(author), {}};
  grant.tag.fill(tag);
  return grant;
}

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
// admits the first grant it knows there and no other, whatever order they come in
// and however often, and the second once it is granted past that epoch. The two are
// told apart by the store's author, and two copies of one store by the start's tag.
TEST(LeaseFence, TwoGrantsAtOneEpochAreNeverBothAdmitted) {
  struct Case {
    const char* what;
    GrantId first;
    GrantId second;
  };
  for (const auto& [what, first, second] :
       {Case{"two stores", grant_of(1, 7), grant_of(2, 7)}, Case{"two copies of one store", grant_of(1, 7), grant_of(1, 8)}}) {
    for (const bool observed : {false, true}) {
      SCOPED_TRACE(std::string(what) + (observed ? ", first known by its record" : ", first known by its action"));
      EpochFence fence;
      if (observed) fence.observe("shard/1", Lease{node_of(1), 4, 100}, first);
      EXPECT_TRUE(fence.admit("shard/1", 4, first).admitted);
      const auto other = fence.admit("shard/1", 4, second);
      EXPECT_FALSE(other.admitted);
      EXPECT_EQ(other.highest, 4u);
      EXPECT_NE(other.why.find("another grant"), std::string::npos) << other.why;
      // A refusal changes nothing, and the fold's record of the other does not either.
      fence.observe("shard/1", Lease{node_of(2), 4, 900}, second);
      EXPECT_FALSE(fence.admit("shard/1", 4, second).admitted);
      EXPECT_TRUE(fence.admit("shard/1", 4, first).admitted);
      // Granted past it, the second is the lease's and the first is stale.
      EXPECT_TRUE(fence.admit("shard/1", 5, second).admitted);
      EXPECT_FALSE(fence.admit("shard/1", 4, first).admitted);
      EXPECT_FALSE(fence.admit("shard/1", 5, first).admitted);
    }
  }
}

// The record of a takeover binds the grant that made it before any action under it comes in.
TEST(LeaseFence, ARecordHoldsItsEpochForItsOwnGrant) {
  for (const bool earlier : {false, true}) {
    SCOPED_TRACE(earlier ? "the name known at an earlier epoch" : "the name never seen");
    EpochFence fence;
    if (earlier) EXPECT_TRUE(fence.admit("shard/1", 3, grant_of(1, 7)).admitted);
    fence.observe("shard/1", Lease{node_of(2), 4, 100}, grant_of(2, 7));
    EXPECT_FALSE(fence.admit("shard/1", 4, grant_of(3, 7)).admitted);
    EXPECT_TRUE(fence.admit("shard/1", 4, grant_of(2, 7)).admitted);
  }
}

// A store emptied or put back from a copy may grant its own node an epoch it granted before. Both
// leases name one holder, and only the grant tells them apart.
TEST(LeaseFence, ANodeThatLostItsStoreIsNotTakenForItsOwnEarlierGrant) {
  EpochFence fence;
  const auto before = grant_of(1, 7);
  const auto after = grant_of(3, 9);
  fence.observe("sweep", Lease{node_of(1), 1, 100}, before);
  fence.observe("sweep", Lease{node_of(1), 1, 900}, after);
  EXPECT_TRUE(fence.admit("sweep", 1, before).admitted);
  EXPECT_FALSE(fence.admit("sweep", 1, after).admitted);
  EXPECT_TRUE(fence.admit("sweep", 2, after).admitted);
}

// What the check by epoch alone says it cannot do, and that it takes nothing from the other:
// an epoch first known without its grant goes to the first grant that brings it.
TEST(LeaseFence, AnEpochKnownWithoutItsGrantGoesToTheFirstThatBringsIt) {
  for (const bool observed : {false, true}) {
    SCOPED_TRACE(observed ? "known by a record without its grant" : "known by an action without its grant");
    EpochFence fence;
    if (observed) fence.observe("sweep", Lease{node_of(1), 3, 100});
    EXPECT_TRUE(fence.admit("sweep", 3).admitted);
    EXPECT_TRUE(fence.admit("sweep", 3, grant_of(2, 7)).admitted);
    EXPECT_FALSE(fence.admit("sweep", 3, grant_of(1, 7)).admitted);
    EXPECT_TRUE(fence.admit("sweep", 3).admitted) << "by epoch alone, whoever brings it";
    EXPECT_FALSE(fence.admit("sweep", 3, grant_of(1, 7)).admitted) << "and the grant known there stands";
  }
}

// An action that brings a higher epoch without its grant forgets the grant known below it: that
// one is refused by its epoch, and the new epoch goes to the first grant that brings it.
TEST(LeaseFence, AHigherEpochWithoutItsGrantDoesNotKeepTheLowerOnes) {
  EpochFence fence;
  EXPECT_TRUE(fence.admit("sweep", 3, grant_of(1, 7)).admitted);
  EXPECT_TRUE(fence.admit("sweep", 4).admitted);
  EXPECT_TRUE(fence.admit("sweep", 4, grant_of(2, 7)).admitted);
  EXPECT_FALSE(fence.admit("sweep", 4, grant_of(1, 7)).admitted);
}

// A grant that names no author is none: it never holds an epoch, and is refused one another holds.
TEST(LeaseFence, AGrantThatNamesNoAuthorHoldsNoEpoch) {
  EpochFence fence;
  EXPECT_TRUE(fence.admit("sweep", 3, GrantId{}).admitted);
  EXPECT_TRUE(fence.admit("sweep", 3, grant_of(1, 7)).admitted);
  EXPECT_FALSE(fence.admit("sweep", 3, GrantId{}).admitted);
  EXPECT_FALSE(fence.admit("sweep", 2, GrantId{}).admitted);
}

// A release ends at the epoch after its lease's, so the holder that let go is refused by a
// receiver that has the release, and the next holder, granted past it, is not.
TEST(LeaseFence, AReleaseRefusesTheHolderThatLetGo) {
  EpochFence fence;
  EXPECT_TRUE(fence.admit("sweep", 1, grant_of(1, 7)).admitted);
  fence.observe("sweep", Lease{NodeId{}, 2, 100});
  EXPECT_FALSE(fence.admit("sweep", 1, grant_of(1, 7)).admitted);
  EXPECT_TRUE(fence.admit("sweep", 3, grant_of(1, 7)).admitted);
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
