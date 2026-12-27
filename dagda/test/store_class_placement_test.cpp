//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Placement by object class on in-process clusters (cluster design 4.1): writes and repair keep an
// object in its own class's count, on nodes that have the capability its class asks for.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "dagda/store/class_rule.h"
#include "dagda/store/distributed_store.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/reachability.h"
#include "dagda/test/fixtures/store.h"

namespace dagda::store {
namespace {

using namespace std::chrono_literals;
using dannan::identity::NodeId;
using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;
using test::pattern;
using test::wait_until;

// Which nodes have which capability, filled before the nodes start and only read after.
using Capabilities = std::map<std::string, std::set<NodeId>>;

ClusterNodeOptions classed(size_t replication, std::vector<PlacedClass> classes, std::shared_ptr<const Capabilities> capabilities = {}) {
  ClusterNodeOptions out;
  out.store.replication = replication;
  out.store.write_copies = 1;
  out.store.extent_size = 1024 * 1024;
  out.store.classes = std::move(classes);
  if (capabilities)
    out.store.has_capability = [capabilities](const dannan::membership::NodeRecord& node, const std::string& capability) {
      const auto found = capabilities->find(capability);
      return found != capabilities->end() && found->second.contains(node.id);
    };
  return out;
}

WriteOptions under(std::string object_class) {
  WriteOptions out;
  out.object_class = std::move(object_class);
  return out;
}

std::set<std::string> holders(const std::vector<ClusterNode*>& nodes, const ObjectId& id) {
  std::set<std::string> out;
  for (auto* node : nodes)
    if (node->data().has(id)) out.insert(node->name());
  return out;
}

// The nodes of `running` take `ids` as referenced and run their passes until `done`.
bool converge(const std::vector<ClusterNode*>& running, std::vector<ObjectId> ids, const std::function<bool()>& done) {
  std::sort(ids.begin(), ids.end());
  test::TestProvider provider;
  provider.answer.data = std::move(ids);
  provider.answer.complete = true;
  for (auto* node : running) node->publish_inventory(provider);
  return wait_until(
      [&] {
        for (auto* node : running) (void)node->run_maintenance_once();
        return done();
      },
      90s);
}

// An object no class speaks for, kept in the default count: once repair has brought it to its
// owners, repair has run over the others too.
ObjectId marker(ClusterNode& holder, uint8_t salt) {
  const auto bytes = pattern(4096, salt);
  const auto id = object_id(bytes);
  EXPECT_TRUE(holder.data().put(id, bytes));
  return id;
}

TEST(StoreClassPlacement, AClassOfOneCopyIsWrittenOnceAndRepairAddsNone) {
  Cluster cluster;
  std::vector<ClusterNode*> nodes;
  for (const auto* name : {"a", "b", "c"}) nodes.push_back(&cluster.add(name, classed(3, {{.name = "once", .copies = 1, .capability = {}}})));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto bytes = pattern(4096, 1);
  const auto id = object_id(bytes);
  (void)nodes[0]->store().write(id, bytes, under("once"));
  EXPECT_EQ(holders(nodes, id).size(), 1u);
  const auto after = marker(*nodes[0], 2);
  ASSERT_TRUE(converge(nodes, {id, after}, [&] { return holders(nodes, after).size() == 3; }));
  EXPECT_EQ(holders(nodes, id).size(), 1u);
}

TEST(StoreClassPlacement, AClassOfFiveReachesFiveWhereTheDefaultIsTwo) {
  Cluster cluster;
  std::vector<ClusterNode*> nodes;
  for (const auto* name : {"a", "b", "c", "d", "e"}) nodes.push_back(&cluster.add(name, classed(2, {{.name = "wide", .copies = 5, .capability = {}}})));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  // Held by one node, so that repair has the other four to make.
  const auto bytes = pattern(4096, 3);
  const auto id = object_id(bytes);
  ASSERT_TRUE(nodes[0]->data().put(id, bytes, ledger::PutClasses::written("wide")));
  EXPECT_TRUE(converge(nodes, {id}, [&] { return holders(nodes, id).size() == 5; }));
}

TEST(StoreClassPlacement, AClassOutlivesARestartOfItsHolder) {
  Cluster cluster;
  std::vector<ClusterNode*> nodes;
  for (const auto* name : {"a", "b", "c"}) nodes.push_back(&cluster.add(name, classed(3, {{.name = "once", .copies = 1, .capability = {}}})));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto bytes = pattern(4096, 4);
  const auto id = object_id(bytes);
  (void)nodes[0]->store().write(id, bytes, under("once"));
  for (auto* node : nodes) node->restart();
  ASSERT_TRUE(cluster.converged());
  const auto after = marker(*nodes[0], 5);
  ASSERT_TRUE(converge(nodes, {id, after}, [&] { return holders(nodes, after).size() == 3; }));
  EXPECT_EQ(holders(nodes, id).size(), 1u);
}

TEST(StoreClassPlacement, ANodeWithoutTheCapabilityIsNeverSentACopy) {
  const auto capabilities = std::make_shared<Capabilities>();
  Cluster cluster;
  std::vector<ClusterNode*> nodes;
  // Three copies wanted and two nodes that may hold one: short, and still nowhere else.
  for (const auto* name : {"a", "b", "c", "d"})
    nodes.push_back(&cluster.add(name, classed(3, {{.name = "heavy", .copies = 3, .capability = "large"}}, capabilities)));
  (*capabilities)["large"] = {nodes[1]->founding_id(), nodes[2]->founding_id()};
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto bytes = pattern(4096, 6);
  const auto id = object_id(bytes);
  (void)nodes[1]->store().write(id, bytes, under("heavy"));
  const auto after = marker(*nodes[1], 7);
  ASSERT_TRUE(converge(nodes, {id, after}, [&] { return holders(nodes, after).size() >= 3 && holders(nodes, id).size() >= 2; }));
  EXPECT_EQ(holders(nodes, id), (std::set<std::string>{"b", "c"}));
}

TEST(StoreClassPlacement, AnObjectOfTwoClassesIsHeldForEach) {
  const auto capabilities = std::make_shared<Capabilities>();
  const std::vector<PlacedClass> classes{{.name = "left", .copies = 2, .capability = "l"}, {.name = "right", .copies = 2, .capability = "r"}};
  Cluster cluster;
  std::vector<ClusterNode*> nodes;
  for (const auto* name : {"a", "b", "c", "d", "e"}) nodes.push_back(&cluster.add(name, classed(1, classes, capabilities)));
  (*capabilities)["l"] = {nodes[0]->founding_id(), nodes[1]->founding_id()};
  (*capabilities)["r"] = {nodes[2]->founding_id(), nodes[3]->founding_id()};
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto bytes = pattern(4096, 8);
  const auto id = object_id(bytes);
  (void)nodes[0]->store().write(id, bytes, under("left"));
  (void)nodes[0]->store().write(id, bytes, under("right"));
  EXPECT_TRUE(converge(nodes, {id}, [&] { return holders(nodes, id) == std::set<std::string>{"a", "b", "c", "d"}; }));
}

TEST(StoreClassPlacement, ACopyOfUnknownClassIsNeverDroppedAsSurplus) {
  Cluster cluster;
  std::vector<ClusterNode*> nodes;
  for (const auto* name : {"a", "b"}) nodes.push_back(&cluster.add(name, classed(1, {{.name = "known", .copies = 1, .capability = {}}})));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  // Two objects whose one owner is b, held by a alone: the first of a class the domain has, the
  // second of one it has not. Repair sends b both, and only the first leaves a.
  std::vector<ObjectId> ids;
  for (uint8_t salt = 0; ids.size() < 2; ++salt) {
    ASSERT_LT(salt, 200);
    const auto bytes = pattern(4096, salt);
    const auto id = object_id(bytes);
    if (nodes[0]->store().should_own(id)) continue;
    ASSERT_TRUE(nodes[0]->data().put(id, bytes, ledger::PutClasses::written(ids.empty() ? "known" : "not-here")));
    ids.push_back(id);
  }
  ASSERT_TRUE(converge(nodes, ids, [&] { return nodes[1]->data().has(ids[0]) && nodes[1]->data().has(ids[1]) && !nodes[0]->data().has(ids[0]); }));
  EXPECT_TRUE(nodes[0]->data().has(ids[1]));
}

TEST(StoreClassPlacement, APullKnowsTheClassBeforeItMovesBytes) {
  Cluster cluster;
  std::vector<ClusterNode*> nodes;
  for (const auto* name : {"a", "b"}) nodes.push_back(&cluster.add(name, classed(2, {{.name = "once", .copies = 1, .capability = {}}})));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  // Held by its one owner; by the default count the other node would own it too, and pull it.
  const auto bytes = pattern(4096, 9);
  const auto id = object_id(bytes);
  const ObjectWants one{.sets = {{.copies = 1, .capability = {}}}, .surplus_goes = true};
  const auto owners = owners_of(place_sets(id.bytes, one, nodes[0]->context().nodes().active(), {}));
  ASSERT_EQ(owners.size(), 1u);
  auto& owner = owners.front().id == nodes[0]->id() ? *nodes[0] : *nodes[1];
  auto& other = &owner == nodes[0] ? *nodes[1] : *nodes[0];
  ASSERT_TRUE(owner.data().put(id, bytes, ledger::PutClasses::written("once")));
  const auto after = marker(owner, 10);
  // Only the node that lacks them runs its passes, so whatever moves, it pulled.
  ASSERT_TRUE(converge({&other}, {id, after}, [&] { return other.data().has(after); }));
  EXPECT_FALSE(other.data().has(id));
}

TEST(StoreClassPlacement, WithNoClassDeclaredACopyOfUnrecordedClassStillLeavesWhenItIsSurplus) {
  Cluster cluster;
  std::vector<ClusterNode*> nodes;
  for (const auto* name : {"a", "b"}) nodes.push_back(&cluster.add(name, classed(1, {})));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  std::optional<ObjectId> id;
  for (uint8_t salt = 0; !id; ++salt) {
    ASSERT_LT(salt, 200);
    const auto bytes = pattern(4096, salt);
    if (nodes[0]->store().should_own(object_id(bytes))) continue;
    id = object_id(bytes);
    ASSERT_TRUE(nodes[0]->data().put(*id, bytes));
  }
  EXPECT_TRUE(converge(nodes, {*id}, [&] { return holders(nodes, *id) == std::set<std::string>{"b"}; }));
}

TEST(StoreClassPlacement, TheSurveyCountsAnObjectShortByItsOwnClass) {
  Cluster cluster;
  std::vector<ClusterNode*> nodes;
  const std::vector<PlacedClass> classes{{.name = "once", .copies = 1, .capability = {}}, {.name = "wide", .copies = 3, .capability = {}}};
  for (const auto* name : {"a", "b", "c"}) nodes.push_back(&cluster.add(name, classed(2, classes)));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  // One copy of the first is all it is due; two of the second, enough by the default, leave it short.
  const auto single = pattern(4096, 11);
  const auto broad = pattern(4096, 12);
  ASSERT_TRUE(nodes[0]->data().put(object_id(single), single, ledger::PutClasses::written("once")));
  for (size_t i = 0; i < 2; ++i) ASSERT_TRUE(nodes[i]->data().put(object_id(broad), broad, ledger::PutClasses::written("wide")));
  std::vector<ObjectId> ids{object_id(single), object_id(broad)};
  std::sort(ids.begin(), ids.end());
  test::TestProvider provider;
  provider.answer.data = ids;
  provider.answer.complete = true;
  // One node that holds both, and one that holds neither and knows their classes from the holders alone.
  for (auto* node : {nodes[0], nodes[2]}) {
    node->publish_inventory(provider);
    ASSERT_TRUE(wait_until(
        [&] {
          (void)node->availability().refresh();
          const auto snapshot = node->availability().snapshot();
          return snapshot && snapshot->survey.peers_asked == 2 && snapshot->survey.peers_failed == 0;
        },
        30s));
    const auto counted = node->availability().snapshot()->copies;
    EXPECT_EQ(counted.objects, 2u) << node->name();
    EXPECT_EQ(counted.below, 1u) << node->name();
    EXPECT_EQ(counted.last_copy, 0u) << node->name();
  }
}

TEST(StoreClassPlacement, TheCopyCountIsByTheClassAndSaysWhenItIsNotKnown) {
  Cluster cluster;
  std::vector<ClusterNode*> nodes;
  for (const auto* name : {"a", "b", "c"}) nodes.push_back(&cluster.add(name, classed(3, {{.name = "once", .copies = 1, .capability = {}}})));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto bytes = pattern(4096, 13);
  const auto id = object_id(bytes);
  ASSERT_TRUE(nodes[0]->data().put(id, bytes, ledger::PutClasses::written("once")));
  const auto held = nodes[0]->store().copies(id, 10s);
  EXPECT_TRUE(held.classes_known);
  EXPECT_EQ(held.wanted, 1u);
  EXPECT_EQ(held.held, 1u);
  const auto elsewhere = nodes[1]->store().copies(id, 10s);
  EXPECT_FALSE(elsewhere.classes_known);
  EXPECT_EQ(elsewhere.held, 1u);
}

TEST(StoreClassPlacement, CapacityIsThatOfTheClassAnUnclassedWriteIsOf) {
  // The same nodes twice: three copies of everything, and one of what is written with no class.
  const auto total = [](std::vector<PlacedClass> classes, std::string stored_kind) {
    Cluster cluster;
    std::vector<ClusterNode*> nodes;
    for (const auto* name : {"a", "b", "c"}) {
      auto options = classed(3, classes);
      options.store.stored_kind_class = stored_kind;
      nodes.push_back(&cluster.add(name, options));
    }
    cluster.start_all();
    EXPECT_TRUE(cluster.converged());
    uint64_t out = 0;
    EXPECT_TRUE(wait_until([&] { return (out = nodes[0]->store().logical_capacity().total) > 0; }, 30s));
    return out;
  };
  const auto thrice = total({}, {});
  const auto once = total({{.name = "bulk", .copies = 1, .capability = {}}}, "bulk");
  EXPECT_EQ(once, 3 * thrice);
}

}  // namespace
}  // namespace dagda::store
