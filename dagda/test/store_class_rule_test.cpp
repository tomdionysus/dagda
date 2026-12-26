//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

#include "dagda/store/class_rule.h"
#include "dagda/store/placement.h"

using namespace dagda::store;
using dagda::ledger::HeldClasses;
using dannan::identity::NodeId;
using dannan::membership::NodeRecord;

namespace {

HeldClasses of(bool unknown, bool stored_kind, std::set<std::string> names) {
  return {.unknown = unknown, .stored_kind = stored_kind, .names = std::move(names)};
}

const std::vector<PlacedClass> classes{{"bulk", 2, ""}, {"meta", 5, ""}, {"single", 1, ""}, {"film", 3, "film"}, {"short", 1, "film"}};

using Sets = std::vector<CopiesWanted>;

std::vector<NodeRecord> nodes(size_t count) {
  std::vector<NodeRecord> out;
  for (size_t i = 0; i < count; ++i) {
    NodeId id{};
    id.bytes[0] = static_cast<uint8_t>(i + 1);
    out.push_back(placement_candidate(id, 1000));
  }
  return out;
}

std::vector<NodeId> ids(const std::vector<NodeRecord>& records) {
  std::vector<NodeId> out;
  for (const auto& record : records) out.push_back(record.id);
  return out;
}

// The even-numbered nodes hold film.
bool film_on_even(const NodeRecord& node, const std::string& capability) { return capability == "film" && node.id.bytes[0] % 2 == 0; }

}  // namespace

// Design 4.1: each class has its count, and an object keeps the count of the class it was written under.
TEST(StoreClassRule, AnObjectWantsTheCountOfItsClass) {
  const ClassRule rule(3, classes, "bulk");
  EXPECT_EQ(rule.of(of(false, false, {"single"})).sets, (Sets{{1, ""}}));
  EXPECT_EQ(rule.of(of(false, false, {"meta"})).sets, (Sets{{5, ""}}));
  EXPECT_EQ(rule.of(of(false, false, {"film"})).sets, (Sets{{3, "film"}}));
  // Written with no class named: its stored kind's.
  EXPECT_EQ(rule.of(of(false, true, {})).sets, (Sets{{2, ""}}));
  for (const auto& held : {of(false, false, {"single"}), of(false, false, {"film"}), of(false, true, {})}) EXPECT_TRUE(rule.of(held).surplus_goes);
}

// Held for each: the greater count where one set of nodes serves both, a set each where not.
TEST(StoreClassRule, AnObjectOfTwoClassesIsHeldForEach) {
  const ClassRule rule(3, classes, "bulk");
  EXPECT_EQ(rule.of(of(false, false, {"single", "meta"})).sets, (Sets{{5, ""}}));
  EXPECT_EQ(rule.of(of(false, true, {"single"})).sets, (Sets{{2, ""}}));
  EXPECT_EQ(rule.of(of(false, false, {"film", "short"})).sets, (Sets{{3, "film"}}));
  EXPECT_EQ(rule.of(of(false, false, {"film", "meta"})).sets, (Sets{{5, ""}, {3, "film"}}));
  EXPECT_TRUE(rule.of(of(false, false, {"film", "meta"})).surplus_goes);
}

// Of unknown class, or of one this domain has not: copied as the default says, removed from nowhere.
TEST(StoreClassRule, AnObjectThatMayBeOfAnUnknownClassLosesNoCopy) {
  const ClassRule rule(3, classes, "bulk");
  for (const auto& held : {of(true, false, {}), HeldClasses{}, of(false, false, {"gone"}), of(true, false, {"single"}), of(false, false, {"gone", "single"})}) {
    const auto wants = rule.of(held);
    EXPECT_EQ(wants.sets, (Sets{{3, ""}}));
    EXPECT_FALSE(wants.surplus_goes);
  }
  // What is known of it still counts.
  EXPECT_EQ(rule.of(of(true, false, {"meta"})).sets, (Sets{{5, ""}}));
  EXPECT_EQ(rule.of(of(true, false, {"film"})).sets, (Sets{{3, ""}, {3, "film"}}));
}

// A store told of no class is as it was: one count for everything, and a surplus copy goes.
TEST(StoreClassRule, WithNoClassesEveryObjectWantsTheOneCount) {
  const ClassRule rule(3);
  const auto wants = rule.of(of(false, true, {}));
  EXPECT_EQ(wants.sets, (Sets{{3, ""}}));
  EXPECT_TRUE(wants.surplus_goes);
  EXPECT_FALSE(rule.of(of(false, false, {"meta"})).surplus_goes);
}

// One set over any storing node is ranked as DATA always was, byte for byte.
TEST(StoreClassRule, OneSetIsPlacedAsBefore) {
  const auto all = nodes(9);
  for (uint8_t shard = 0; shard < 64; ++shard) {
    const std::vector<uint8_t> key(32, shard);
    const auto sets = place_sets(key, {.sets = {{3, ""}}, .surplus_goes = true}, all, film_on_even);
    ASSERT_EQ(sets.size(), 1u);
    EXPECT_EQ(sets[0].copies, 3u);
    EXPECT_EQ(ids(sets[0].order), data_order(key, all, 3));
    const auto ranked = ids(sets[0].order);
    EXPECT_EQ(ids(owners_of(sets)), std::vector<NodeId>(ranked.begin(), ranked.begin() + 3));
  }
}

// A node that lacks the capability is never in the set, a fallback included, and too few nodes is
// a set short of its copies.
TEST(StoreClassRule, ANodeLackingTheCapabilityIsNeverPlacedOn) {
  const auto all = nodes(9);
  for (uint8_t shard = 0; shard < 64; ++shard) {
    const std::vector<uint8_t> key(32, shard);
    const auto sets = place_sets(key, {.sets = {{2, ""}, {5, "film"}}, .surplus_goes = true}, all, film_on_even);
    ASSERT_EQ(sets.size(), 2u);
    EXPECT_EQ(sets[0].order.size(), 9u);
    EXPECT_EQ(sets[1].copies, 5u);
    EXPECT_EQ(sets[1].order.size(), 4u);
    EXPECT_TRUE(std::all_of(sets[1].order.begin(), sets[1].order.end(), [](const NodeRecord& node) { return node.id.bytes[0] % 2 == 0; }));
    // Each owner once, however many sets it is in: the four of the second and what the first adds.
    const auto owners = ids(owners_of(sets));
    const std::set<NodeId> once(owners.begin(), owners.end());
    EXPECT_EQ(once.size(), owners.size());
    std::set<NodeId> wanted;
    for (const auto& node : sets[1].order) wanted.insert(node.id);
    for (size_t i = 0; i < 2; ++i) wanted.insert(sets[0].order[i].id);
    EXPECT_EQ(once, wanted);
  }
}
