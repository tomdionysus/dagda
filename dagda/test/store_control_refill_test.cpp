//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Repair's CONTROL refill: a node that lacks a CONTROL object its heads name counts it for the operator
// and brings it from the members, with no read, a bounded part at a time. What nobody can send is asked
// for again, less and less often, and at once when a member comes.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <vector>

#include "dagda/store/messages.h"
#include "dagda/store/repair.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/reachability.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace dagda::store {
namespace {

using namespace std::chrono_literals;
using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;
using test::numbered;
using test::wait_until;

// A node and a peer, repair on a clock the case steps, and its steps made by hand.
struct Refill {
  dannan::test::SteppedTime time;
  Cluster cluster;
  ClusterNode* node = nullptr;
  ClusterNode* peer = nullptr;
  test::TestProvider provider;

  explicit Refill(bool with_peer = true) {
    ClusterNodeOptions options;
    options.repair.time = &time;
    node = &cluster.add("node", options);
    if (with_peer) peer = &cluster.add("peer");
    cluster.start_all();
    provider.answer.complete = true;
  }
  uint64_t members_changed() const { return node->context().events().count(dannan::status::NodeEvents::membership); }
  // The peer is known a moment before the event that says so, and the event is what the refill goes by.
  bool ready() {
    return cluster.converged() && wait_until([&] { return node->control().held_view().identity.complete && (!peer || members_changed() > 0); });
  }
  // The heads name `count` objects, held by the peer when `held`.
  std::vector<ObjectId> named(int count, bool held) {
    std::vector<ObjectId> ids;
    for (int n = 0; n < count; ++n) {
      const auto bytes = numbered(n);
      ids.push_back(object_id(bytes));
      if (held) {
        EXPECT_TRUE(peer->control().put(ids.back(), bytes));
      }
    }
    provider.answer.control = ids;
    node->publish_inventory(provider);
    return ids;
  }
  // One pass's part of it: the list, then a step on a full credit.
  RepairRefill step() {
    auto& repair = node->repair();
    repair.list_control({});
    (void)repair.earn_credit(time.now(), 60s);
    auto turn = repair.begin_turn(time.now(), 0);
    return repair.refill_control(turn);
  }
  size_t asked() const { return peer->calls_of(message::get_control_object); }
};

// Each comes once, a bounded part a step, and the count follows what is held.
TEST(StoreControlRefill, WhatTheHeadsNameComesInBoundedParts) {
  Refill rig;
  ASSERT_TRUE(rig.ready());
  auto& repair = rig.node->repair();
  EXPECT_EQ(repair.control_missing().basis, ControlBasis::none);
  const auto count = static_cast<int>(Repair::refill_bound) + 4;
  const auto ids = rig.named(count, true);

  const auto first = rig.step();
  EXPECT_EQ(repair.control_missing().objects, ids.size());
  EXPECT_EQ(repair.control_missing().basis, ControlBasis::complete);
  EXPECT_EQ(first.asked, Repair::refill_bound);
  EXPECT_EQ(first.fetched, Repair::refill_bound);
  EXPECT_GT(first.bytes, 0u);
  EXPECT_TRUE(first.unfinished);

  const auto second = rig.step();
  EXPECT_EQ(second.asked, 4u);
  EXPECT_EQ(second.fetched, 4u);
  EXPECT_FALSE(second.unfinished);
  EXPECT_FALSE(second.retry_in);
  for (const auto& id : ids) EXPECT_TRUE(rig.node->control().valid(id));
  EXPECT_EQ(rig.asked(), ids.size());

  // Past the list's rest, whatever listing it cost.
  rig.time.advance(1min);
  EXPECT_EQ(rig.step().asked, 0u);
  EXPECT_EQ(repair.control_missing().objects, 0u);
  EXPECT_EQ(repair.control_missing().basis, ControlBasis::complete);
}

// What the peers do not hold is asked for again after a second, then two, not at every pass; it stays
// counted meanwhile, and is named in the log.
TEST(StoreControlRefill, WhatNobodyHoldsIsAskedForAgainLessAndLessOften) {
  Refill rig;
  ASSERT_TRUE(rig.ready());
  auto& repair = rig.node->repair();
  // The members' coming resets the back-off: taken before anything is missing.
  (void)rig.step();
  const auto ids = rig.named(1, false);

  const auto first = rig.step();
  EXPECT_EQ(first.asked, 1u);
  EXPECT_EQ(first.fetched, 0u);
  ASSERT_TRUE(first.retry_in);
  EXPECT_EQ(repair.control_missing().objects, 1u);
  EXPECT_GE(rig.node->log().count(dannan::status::LogLevel::warn, to_string(ids[0])), 1u);

  const auto again = rig.step();
  EXPECT_EQ(again.asked, 0u);
  EXPECT_TRUE(again.retry_in);
  EXPECT_EQ(rig.asked(), 1u);

  rig.time.advance(*first.retry_in);
  const auto second = rig.step();
  EXPECT_EQ(second.asked, 1u);
  ASSERT_TRUE(second.retry_in);
  EXPECT_GT(*second.retry_in, *first.retry_in);

  // The peer has it by the next try.
  ASSERT_TRUE(rig.peer->control().put(ids[0], numbered(0)));
  rig.time.advance(*second.retry_in);
  EXPECT_EQ(rig.step().fetched, 1u);
  rig.time.advance(1min);
  const auto last = rig.step();
  EXPECT_FALSE(last.retry_in);
  EXPECT_EQ(repair.control_missing().objects, 0u);
}

// A member that comes may hold what nobody had: asked at once, with no wait run out.
TEST(StoreControlRefill, AMemberThatComesIsAskedAtOnce) {
  Refill rig;
  ASSERT_TRUE(rig.ready());
  (void)rig.step();
  const auto ids = rig.named(1, false);
  ASSERT_TRUE(rig.step().retry_in);
  ASSERT_EQ(rig.step().asked, 0u);

  const auto before = rig.members_changed();
  auto& late = rig.cluster.add("late");
  late.start();
  ASSERT_TRUE(rig.cluster.converged());
  ASSERT_TRUE(wait_until([&] { return rig.members_changed() > before; }));
  ASSERT_TRUE(late.control().put(ids[0], numbered(0)));
  EXPECT_EQ(rig.step().fetched, 1u);
}

// With no credit nothing is asked, and the turn says what it waits for.
TEST(StoreControlRefill, WithNoCreditNothingIsAsked) {
  Refill rig;
  ASSERT_TRUE(rig.ready());
  (void)rig.named(1, true);
  auto& repair = rig.node->repair();
  repair.list_control({});
  ASSERT_EQ(repair.credit(), 0u);
  auto turn = repair.begin_turn(rig.time.now(), 0);
  const auto out = repair.refill_control(turn);
  EXPECT_TRUE(out.waiting_for_credit);
  EXPECT_EQ(out.asked, 0u);
  EXPECT_EQ(rig.asked(), 0u);
}

// Cut off, a node still says what it lacks; and a count from heads that could not all be read says so,
// so that its 0 is not taken for nothing missing.
TEST(StoreControlRefill, ANodeAloneStillCountsAndSaysWhatTheCountRestsOn) {
  Refill rig(false);
  ASSERT_TRUE(rig.ready());
  auto& repair = rig.node->repair();
  (void)rig.named(3, false);
  const auto out = rig.step();
  EXPECT_EQ(out.asked, 0u);
  EXPECT_TRUE(out.retry_in);
  EXPECT_EQ(repair.control_missing().objects, 3u);
  EXPECT_EQ(repair.control_missing().basis, ControlBasis::complete);

  rig.provider.answer.complete = false;
  (void)rig.named(0, false);
  rig.time.advance(1min);
  (void)rig.step();
  EXPECT_EQ(repair.control_missing().basis, ControlBasis::incomplete);
}

}  // namespace
}  // namespace dagda::store
