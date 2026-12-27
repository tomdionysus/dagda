//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// What a node holds that nothing names (store/unreferenced.h). From the design: a page lists only
// what the published inventory does not refer to, no claim holds and nobody touched within the age
// asked, which is never less than the retry window; it deletes nothing; an inventory that is
// missing, incomplete or behind refuses it; pages cover everything once; and what it lists, the
// instant delete frees.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "dagda/context.h"
#include "dagda/store/unreferenced.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/reachability.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace dagda::store {
namespace {

using namespace std::chrono_literals;
using contract::RetentionClass;
using dannan::sched::Stop;
using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;

constexpr auto deadline = std::chrono::milliseconds(15000);

// One node on a stepped wall clock, with an owner whose state a case sets.
class StoreUnreferenced : public ::testing::Test {
 protected:
  StoreUnreferenced() : wall(ports.wall().unix_ms()), node(cluster.add("a", options())) {}
  ~StoreUnreferenced() override {
    if (registered) node.dagda_node().unregister_reachability(domain::domain_v1);
  }

  void SetUp() override {
    cluster.start_all();
    ASSERT_TRUE(cluster.converged());
  }

  ClusterNodeOptions options() {
    ClusterNodeOptions out;
    out.store.replication = 1;
    out.store.write_copies = 1;
    out.wall = &wall;
    out.garbage_grace = 4h;
    out.maintenance.collector.retry_window = 1h;
    return out;
  }

  ObjectId write(uint64_t n) {
    WriteOptions options;
    options.ack_level = Durability::durable;
    const auto evidence = node.api().objects().write(test::numbered(n), options, deadline);
    EXPECT_TRUE(evidence.met);
    return evidence.id;
  }

  // The owner's state refers to `data`, and the inventory saying so is published.
  void refer_to(std::vector<ObjectId> data) {
    provider.answer.complete = true;
    provider.answer.data = std::move(data);
    if (!registered) node.dagda_node().register_reachability(domain::domain_v1, provider);
    registered = true;
    ASSERT_TRUE(node.dagda_node().publish_inventory());
  }

  UnreferencedEvidence list(UnreferencedQuery query = {}) { return node.api().objects().unreferenced(std::move(query), deadline); }

  static std::vector<ObjectId> ids(const UnreferencedEvidence& evidence) {
    std::vector<ObjectId> out;
    for (const auto& object : evidence.page.items) out.push_back(object.id);
    return out;
  }

  test::TestProvider provider;
  test::TestPorts ports;
  dannan::test::SteppedWall wall;
  Cluster cluster;
  ClusterNode& node;
  bool registered = false;
};

// Asked as the pool's own half, with a currency a case scripts.
class ScriptedCurrency final : public InventoryCurrency {
 public:
  ScriptedCurrency(std::function<std::optional<std::string>(int)> answer, bool owned) : _answer(std::move(answer)), _owned(owned) {}
  std::optional<std::string> behind(const contract::InventoryHorizon&) const override { return _answer(++asked); }
  bool owned() const override { return _owned; }
  mutable int asked = 0;

 private:
  const std::function<std::optional<std::string>(int)> _answer;
  const bool _owned;
};

TEST_F(StoreUnreferenced, OnlyWhatNothingNamesAndNoClaimHoldsIsListedWithItsSizeAndAge) {
  const auto named = write(1), claimed = write(2), dropped = write(3);
  node.claims().retain(RetentionClass::data, claimed, {node.id(), 1});
  refer_to({named});
  wall.advance(5h);

  const auto found = list();
  ASSERT_TRUE(found.finished) << found.why;
  EXPECT_TRUE(found.page.complete());
  EXPECT_EQ(found.older_than, 4h) << "the orphan grace, when the caller names no age";
  ASSERT_EQ(ids(found), std::vector<ObjectId>{dropped});
  EXPECT_EQ(found.page.items.front().bytes, test::numbered(3).size());
  EXPECT_GE(found.page.items.front().age, 5h);
  for (const auto& id : {named, claimed, dropped}) EXPECT_TRUE(node.data().has(id)) << "a list deletes nothing";
}

TEST_F(StoreUnreferenced, WhatAReplacedRecordDroppedIsListedAndTheInstantDeleteFreesIt) {
  const auto old_body = write(1), new_body = write(2);
  refer_to({old_body});
  wall.advance(5h);
  ASSERT_EQ(ids(list()), std::vector<ObjectId>{new_body});

  provider.current_generation = provider.known = 2;
  refer_to({new_body});
  const auto found = list();
  ASSERT_TRUE(found.finished) << found.why;
  ASSERT_EQ(ids(found), std::vector<ObjectId>{old_body});

  const auto removed = node.api().objects().remove(ids(found), {}, {}, deadline);
  EXPECT_EQ(removed.state(node.id(), old_body), RemoveState::removed) << removed.why;
  EXPECT_FALSE(node.data().has(old_body));
  EXPECT_TRUE(node.data().has(new_body));
  EXPECT_TRUE(list().page.items.empty());
}

TEST_F(StoreUnreferenced, AYoungObjectIsSparedAndNoAgeAskedGoesBelowTheRetryWindow) {
  const auto id = write(1);
  refer_to({});
  UnreferencedQuery now;
  now.older_than = 0ms;

  wall.advance(59min);
  const auto young = list(now);
  ASSERT_TRUE(young.finished) << young.why;
  EXPECT_EQ(young.older_than, 1h) << "held to the retry window";
  EXPECT_TRUE(young.page.items.empty());

  wall.advance(2min);
  EXPECT_EQ(ids(list(now)), std::vector<ObjectId>{id});
  EXPECT_TRUE(list().page.items.empty()) << "the default is the longer grace";
}

// Its retirement says when it goes, so it is the collector's.
TEST_F(StoreUnreferenced, AnObjectWithARetirementPendingIsLeftToIt) {
  const auto retired = write(1), dropped = write(2);
  provider.answer.garbage = {{retired, 0, {}}};
  refer_to({});
  wall.advance(5h);
  EXPECT_EQ(ids(list()), std::vector<ObjectId>{dropped});
}

TEST_F(StoreUnreferenced, PagesCoverEverythingOnceInIdOrder) {
  std::vector<ObjectId> all;
  for (uint64_t n = 1; n <= 7; ++n) all.push_back(write(n));
  std::sort(all.begin(), all.end());
  refer_to({});
  wall.advance(5h);

  std::vector<ObjectId> seen;
  std::vector<size_t> sizes;
  UnreferencedQuery query;
  query.limit = 3;
  for (int page = 0; page < 5; ++page) {
    const auto found = list(query);
    ASSERT_TRUE(found.finished) << found.why;
    sizes.push_back(found.page.items.size());
    for (const auto& id : ids(found)) seen.push_back(id);
    if (found.page.complete()) break;
    EXPECT_EQ(found.page.stopped, Stop::budget);
    query.after = found.page.next.after;
  }
  EXPECT_EQ(seen, all);
  EXPECT_EQ(sizes, (std::vector<size_t>{3, 3, 1}));

  // A page that ends on the last object says nothing is left.
  query.after = all[3];
  const auto last = list(query);
  EXPECT_EQ(last.page.items.size(), 3u);
  EXPECT_TRUE(last.page.complete());
}

TEST_F(StoreUnreferenced, AnInventoryMissingIncompleteOrBehindRefusesTheList) {
  (void)write(1);
  wall.advance(5h);
  const auto refused = [&](const char* when) {
    const auto found = list();
    EXPECT_FALSE(found.finished) << when;
    EXPECT_FALSE(found.why.empty()) << when;
    EXPECT_TRUE(found.page.items.empty()) << when;
    EXPECT_FALSE(found.page.complete()) << when;
  };
  refused("none published");
  refer_to({});
  ASSERT_TRUE(list().finished);
  provider.current_generation = provider.known = 2;
  refused("the owner's state moved on");
  provider.answer.complete = false;
  (void)node.dagda_node().publish_inventory();
  refused("the inventory could not be read whole");
}

// The forced interleaving: the state moves while the walk runs, so what it decided is stale.
TEST_F(StoreUnreferenced, AStateThatMovesDuringTheWalkRefusesThePage) {
  (void)write(1);
  refer_to({});
  wall.advance(5h);
  const ScriptedCurrency moves([](int asked) { return asked == 1 ? std::nullopt : std::optional<std::string>("moved"); }, true);
  const auto found = unreferenced_here({node.data(), node.claims(), &node.ledger(), nullptr, &moves}, {});
  EXPECT_EQ(moves.asked, 2);
  EXPECT_FALSE(found.finished);
  EXPECT_EQ(found.why, "moved");
  EXPECT_TRUE(found.page.items.empty());
}

TEST_F(StoreUnreferenced, WithNoOwnerOnlyWhatWasClaimedHereAndReleasedIsListed) {
  const auto never = write(1), released = write(2), held = write(3);
  const contract::RetentionDot first{node.id(), 1}, second{node.id(), 2};
  node.claims().retain(RetentionClass::data, released, first);
  node.claims().retain(RetentionClass::data, held, second);
  (void)node.claims().release_observed(RetentionClass::data, {released}, {{node.id(), 1}});
  refer_to({});
  const ScriptedCurrency unowned([](int) { return std::nullopt; }, false);
  const auto found = unreferenced_here({node.data(), node.claims(), &node.ledger(), nullptr, &unowned}, {});
  ASSERT_TRUE(found.finished) << found.why;
  EXPECT_EQ(ids(found), std::vector<ObjectId>{released});
  EXPECT_TRUE(node.data().has(never));
}

TEST_F(StoreUnreferenced, WithNoOwnerAClaimThatNamesItsSpaceCountsAsAnyOther) {
  const auto released = write(1), held = write(2);
  const contract::SpaceId space{{7}};
  const contract::NamedClaim put{space, contract::ClaimKind::put, node.id(), 1}, commit{space, contract::ClaimKind::commit, node.id(), 1};
  node.claims().retain(RetentionClass::data, held, {node.id(), 1});
  ASSERT_TRUE(node.claims().retain_named(RetentionClass::data, {{put, {released}}, {commit, {held}}}).empty());
  (void)node.claims().release_observed(RetentionClass::data, {held}, {{node.id(), 1}});
  ASSERT_EQ(node.claims().release_named(RetentionClass::data, {released, held}, {space, {}, {{node.id(), 1}}}), 1u);
  refer_to({});
  const ScriptedCurrency unowned([](int) { return std::nullopt; }, false);
  const auto found = unreferenced_here({node.data(), node.claims(), &node.ledger(), nullptr, &unowned}, {});
  ASSERT_TRUE(found.finished) << found.why;
  EXPECT_EQ(ids(found), std::vector<ObjectId>{released});
}

TEST_F(StoreUnreferenced, AWalkToldToStopEndsUnfinishedWithTheReason) {
  for (uint64_t n = 1; n <= 3; ++n) (void)write(n);
  refer_to({});
  int asked = 0;
  const auto found = unreferenced_here({node.data(), node.claims(), &node.ledger()}, {}, [&]() -> std::optional<std::string> {
    if (++asked < 3) return std::nullopt;
    return "enough";
  });
  EXPECT_EQ(asked, 3);
  EXPECT_FALSE(found.finished);
  EXPECT_EQ(found.why, "enough");
  EXPECT_TRUE(found.page.items.empty());
  EXPECT_FALSE(found.page.complete());
}

TEST_F(StoreUnreferenced, ADeadlineThatIsNotPositiveIsRefusedAtTheCall) {
  EXPECT_THROW((void)node.api().objects().unreferenced({}, 0ms), std::invalid_argument);
}

}  // namespace
}  // namespace dagda::store
