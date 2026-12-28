//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Step 7b: maintenance in the node and the per-domain wait (the maintainer, 2026-11-04
// night, "Claims and space": the collector and the GC and repair loop move
// into the node, the owner supplying only its reachability provider; the
// collector's wait is settable per domain). From the design: with no
// provider the collector goes by the claims here alone and says so; the domain's grace
// decides when an unreferenced, unclaimed object goes, on the node's own
// clock; the node's thread runs both passes on their own and stops first.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "dagda/context.h"
#include "dagda/heads/control_node_store.h"
#include "dagda/heads/register_map.h"
#include "dagda/heads/register_reachability.h"
#include "dagda/heads/register_spaces.h"
#include "dagda/heads/sealed_file.h"
#include "dagda/heads/space.h"
#include "dagda/heads/spaces.h"
#include "dagda/node.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/heads.h"
#include "dagda/test/fixtures/heads_space.h"
#include "dagda/test/fixtures/reachability.h"
#include "dagda/test/fixtures/store.h"
#include "dagda/test/fixtures/tree.h"
#include "dannan/identity/crypto.h"
#include "dannan/identity/durable_file.h"
#include "dannan/net/codec.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace dagda {
namespace {

using namespace std::chrono_literals;
using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;

uint64_t figure(ClusterNode& node, const std::string& name) {
  node.dagda_node().publish_status();
  const auto snapshot = node.context().status().snapshot();
  const auto found = snapshot.values.find(name);
  if (found == snapshot.values.end()) {
    ADD_FAILURE() << name << " not published";
    return 0;
  }
  return std::get<uint64_t>(found->second);
}

std::string text(ClusterNode& node, const std::string& name) {
  node.dagda_node().publish_status();
  const auto snapshot = node.context().status().snapshot();
  const auto found = snapshot.values.find(name);
  if (found == snapshot.values.end()) {
    ADD_FAILURE() << name << " not published";
    return {};
  }
  return std::get<std::string>(found->second);
}

// An object in the node's own pool that nothing refers to or claims.
store::ObjectId orphan(ClusterNode& node, uint64_t n) {
  const auto bytes = test::numbered(n);
  const auto id = store::object_id(bytes);
  EXPECT_TRUE(node.data().put(id, bytes));
  return id;
}

// An owner whose state refers to nothing, at a head that has observed no
// claim write.
void refer_to_nothing(test::TestProvider& provider) {
  provider.answer.complete = true;
  contract::Hash256 head{};
  head.bytes[0] = 1;
  provider.head = head;
  contract::Reachability release;
  release.complete = true;
  provider.heads[head] = release;
}

// With no provider registered and no register space open a pass is the sweep on this node's
// claims alone, and Status says so: an object no claim ever named here is kept. Repair still runs.
TEST(NodeMaintenance, WithNoProviderTheCollectorRemovesNothingAndSaysSo) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  ClusterNodeOptions options;
  options.wall = &wall;
  options.garbage_grace = 1min;
  auto& a = cluster.add("a", options);
  a.start();
  const auto id = orphan(a, 1);
  EXPECT_NE(text(a, "dagda.gc.state").find("no reachability provider registered"), std::string::npos);
  for (int pass = 0; pass < 3; ++pass) {
    const auto report = a.run_maintenance_once();
    ASSERT_TRUE(report.gc) << report.gc_skipped;
    EXPECT_TRUE(report.gc_skipped.empty()) << report.gc_skipped;
    ASSERT_TRUE(report.gc->data);
    EXPECT_TRUE(report.gc->data->permitted) << report.gc->data->reason;
    EXPECT_FALSE(report.gc->rebuilt_inventory);
    wall.advance(1h);
  }
  EXPECT_TRUE(a.data().has(id));
  EXPECT_EQ(a.ledger().inventory(), nullptr);
  EXPECT_EQ(figure(a, "dagda.gc.skipped"), 0u);
  EXPECT_EQ(figure(a, "dagda.gc.passes"), 3u);
  EXPECT_NE(text(a, "dagda.gc.state").find("the sweep frees by the claims here alone"), std::string::npos);
  EXPECT_GT(a.repair().gates().ran + a.repair().gates().share + a.repair().gates().quiescent + a.repair().gates().credit, 0u);
}

// An object written through `writer` onto both nodes of a two-copy store and claimed
// there under `dot`, as a commit claims what it brings in.
store::ObjectId claimed_on_both(ClusterNode& writer, uint64_t n, contract::RetentionDot dot) {
  constexpr auto deadline = std::chrono::milliseconds(15000);
  store::WriteOptions write;
  write.ack_level = store::Durability::durable;
  const auto written = writer.api().objects().write(test::numbered(n), write, deadline);
  EXPECT_TRUE(written.met);
  EXPECT_EQ(written.acknowledged(), 2u);
  const auto claimed = writer.api().claims().retain(contract::RetentionClass::data, {written.id}, dot, {}, deadline);
  EXPECT_TRUE(claimed.finished) << claimed.why;
  EXPECT_TRUE(claimed.unheld.empty());
  return written.id;
}

// Two holders with no owner registered and no register space open. Every claim on one
// object has been released on both, its copies still there, as a delete by an earlier
// version or a holder's own answer to a commit leaves them; another object is still
// claimed. `between` runs after the first pass, inside the grace.
void holders_with_no_word_free_what_no_claim_keeps(const std::function<void(Cluster&, ClusterNode&, ClusterNode&)>& between) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  ClusterNodeOptions options;
  options.wall = &wall;
  options.garbage_grace = 2h;
  options.store.replication = 2;
  options.store.write_copies = 2;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto gone = claimed_on_both(a, 1, {a.id(), 1});
  const auto kept = claimed_on_both(a, 2, {a.id(), 2});
  for (auto* node : {&a, &b}) {
    EXPECT_EQ(node->claims().release_observed(contract::RetentionClass::data, {gone}, {{a.id(), 1}}), 1u) << node->name();
    ASSERT_TRUE(node->data().has(gone)) << node->name();
  }

  for (auto* node : {&a, &b}) (void)node->run_maintenance_once();
  wall.advance(1h);
  between(cluster, a, b);
  for (auto* node : {&a, &b}) {
    (void)node->run_maintenance_once();
    EXPECT_TRUE(node->data().has(gone)) << node->name() << " freed a copy inside the grace";
  }
  for (int pass = 0; pass < 3; ++pass) {
    wall.advance(2h);
    for (auto* node : {&a, &b}) (void)node->run_maintenance_once();
  }
  for (auto* node : {&a, &b}) {
    EXPECT_FALSE(node->data().has(gone)) << node->name() << " still holds a copy no claim keeps";
    EXPECT_TRUE(node->data().has(kept)) << node->name() << " dropped a copy still claimed";
    EXPECT_TRUE(node->claims().retained(contract::RetentionClass::data, kept)) << node->name();
  }
}

// Collection follows placement (the maintainer, 2026-12-21): what nothing refers to leaves
// every holder, whatever the holder has registered or open. A holder with no owner and no
// register space open frees by its own claims once the grace has passed: what was claimed
// here and wholly released goes, what is still claimed stays.
TEST(NodeMaintenance, AHolderWithNoOwnerAndNoSpaceOpenFreesWhatNoClaimKeeps) {
  holders_with_no_word_free_what_no_claim_keeps([](Cluster&, ClusterNode&, ClusterNode&) {});
}

// The same of a holder restarted before any hosted system has reopened a space: its claims
// and what it has seen unreferenced are on disk, and they are all it needs.
TEST(NodeMaintenance, AHolderRestartedBeforeAnySpaceIsReopenedFreesWhatNoClaimKeeps) {
  holders_with_no_word_free_what_no_claim_keeps([](Cluster& cluster, ClusterNode& a, ClusterNode& b) {
    a.restart();
    b.restart();
    ASSERT_TRUE(cluster.converged());
  });
}

// The domain's grace decides: on one stepped clock, a node whose domain
// waits two hours frees an unreferenced, unclaimed object once it has seen
// it so for two hours, and a node whose domain waits Macha's 30 days keeps
// its own.
TEST(NodeMaintenance, TheDomainsGraceDecidesWhenAnUnreferencedObjectGoes) {
  test::TestProvider short_owner;
  test::TestProvider long_owner;
  refer_to_nothing(short_owner);
  refer_to_nothing(long_owner);
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  ClusterNodeOptions short_options;
  short_options.wall = &wall;
  short_options.garbage_grace = 2h;
  ClusterNodeOptions long_options;
  long_options.wall = &wall;
  auto& quick = cluster.add("quick", short_options);
  auto& slow = cluster.add("slow", long_options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  EXPECT_EQ(figure(quick, "dagda.gc.grace_ms"), 2u * 3600 * 1000);
  EXPECT_EQ(figure(slow, "dagda.gc.grace_ms"), 30ULL * 24 * 3600 * 1000);
  const auto quick_id = orphan(quick, 10);
  const auto slow_id = orphan(slow, 11);
  quick.dagda_node().register_reachability(domain::domain_v1, short_owner);
  slow.dagda_node().register_reachability(domain::domain_v1, long_owner);

  // The first pass builds the inventory and uses it for nothing; the second
  // sweeps and first sees each object unreferenced.
  for (auto* node : {&quick, &slow}) {
    const auto built = node->run_maintenance_once();
    ASSERT_TRUE(built.gc) << built.gc_skipped;
    EXPECT_TRUE(built.gc->rebuilt_inventory);
    const auto swept = node->run_maintenance_once();
    ASSERT_TRUE(swept.gc && swept.gc->data);
    EXPECT_TRUE(swept.gc->data->permitted) << swept.gc->data->reason;
  }
  EXPECT_EQ(text(quick, "dagda.gc.data_gate"), "open");
  wall.advance(119min);
  (void)quick.run_maintenance_once();
  EXPECT_TRUE(quick.data().has(quick_id)) << "freed before the domain's wait";
  wall.advance(2min);
  (void)quick.run_maintenance_once();
  (void)slow.run_maintenance_once();
  EXPECT_FALSE(quick.data().has(quick_id));
  EXPECT_TRUE(slow.data().has(slow_id));
  EXPECT_GT(figure(quick, "dagda.gc.reclaimed_bytes"), 0u);
  EXPECT_EQ(figure(slow, "dagda.gc.reclaimed_bytes"), 0u);
  wall.advance(24h * 29);
  (void)slow.run_maintenance_once();
  EXPECT_TRUE(slow.data().has(slow_id));
  wall.advance(24h + 1min);
  (void)slow.run_maintenance_once();
  EXPECT_FALSE(slow.data().has(slow_id));
  quick.dagda_node().unregister_reachability(domain::domain_v1);
  slow.dagda_node().unregister_reachability(domain::domain_v1);
}

// ---- Register spaces feed the collector -------------------------------------
//
// The maintainer's rulings: Dagda always runs the collector, and no hosted system runs its own;
// the register spaces feed it through Dagda's own provider, which always runs, unioned with an
// owner's when one is registered. With no owner, the DATA sweep removes only what was claimed
// here and fully released, never an object this node never claimed.

constexpr auto register_deadline = std::chrono::milliseconds(10000);

store::Bytes bytes_of(std::string_view value) { return store::Bytes(value.begin(), value.end()); }

// A register space opened through the contract, its head read once so it has a view.
heads::SpaceId open_registers(ClusterNode& node, const std::string& name, heads::ConcurrentRule rule = heads::ConcurrentRule::keep_both) {
  auto options = Context::Registers::defaults();
  options.form.concurrent = rule;
  const auto opened = node.api().registers().open(name, options, register_deadline);
  EXPECT_TRUE(opened.opened) << opened.why;
  EXPECT_TRUE(node.api().heads().read(opened.space, HeadRead::converged, register_deadline).finished);
  return opened.space;
}

heads::Dot commit_refs(ClusterNode& node, const heads::SpaceId& space, const std::string& key, std::vector<store::ObjectId> refs) {
  const auto evidence = node.api().registers().commit(space, {heads::RegisterOp::put(key, bytes_of("v"), std::move(refs))}, register_deadline);
  EXPECT_TRUE(evidence.mutation.finished) << evidence.mutation.why;
  EXPECT_TRUE(node.api().heads().read(space, HeadRead::converged, register_deadline).finished);
  return evidence.mutation.outcome && evidence.mutation.outcome->dot ? *evidence.mutation.outcome->dot : heads::Dot{};
}

std::vector<store::ObjectId> sorted_ids(std::vector<store::ObjectId> ids) {
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  return ids;
}

// Case 20's collector half (heads_register_map_test.cpp): the provider the register spaces
// feed the collector through answers what the head names. An object superseded by a later
// commit is no longer referenced, the one kept and its replacement are, the release clock
// covers the commit that superseded it, and every node of the head's tree is referenced CONTROL.
TEST(NodeMaintenance, TheRegisterSpacesAnswerWhatTheirHeadsName) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  heads::RegisterReachability provider(a.dagda_node().register_spaces(), a.dagda_node().spaces(), [] { return std::vector<dannan::identity::NodeId>{}; });
  EXPECT_EQ(provider.open_spaces(), 0u);
  EXPECT_EQ(provider.generation(), 0u);
  EXPECT_FALSE(provider.release_head());

  const auto superseded = orphan(a, 30);
  const auto kept = orphan(a, 31);
  const auto replacement = orphan(a, 32);
  const auto space = open_registers(a, "test/gc-registers");
  EXPECT_EQ(provider.open_spaces(), 1u);
  (void)commit_refs(a, space, "k", {superseded});
  (void)commit_refs(a, space, "kept", {kept});
  const auto dot = commit_refs(a, space, "k", {replacement});
  ASSERT_TRUE(dot);

  EXPECT_NE(provider.generation(), 0u);
  EXPECT_EQ(provider.known_generation(), std::numeric_limits<uint64_t>::max()) << "no inventory yet";
  const auto inventory = provider.inventory({});
  EXPECT_TRUE(inventory.complete);
  EXPECT_EQ(inventory.generation, provider.generation());
  EXPECT_EQ(provider.known_generation(), inventory.generation);
  EXPECT_EQ(sorted_ids(inventory.data), sorted_ids({kept, replacement}));
  EXPECT_TRUE(inventory.garbage.empty());
  EXPECT_TRUE(inventory.batches.empty());

  auto* opened = a.dagda_node().spaces()->find(space);
  ASSERT_NE(opened, nullptr);
  const auto view = opened->current();
  ASSERT_TRUE(view);
  const auto root = opened->fields(*view).root;
  ASSERT_TRUE(root);
  std::vector<store::ObjectId> nodes;
  opened->spec().tree->collect_nodes(*root, *opened->reader(), nodes);
  ASSERT_FALSE(nodes.empty());
  const auto control = sorted_ids(inventory.control);
  for (const auto& node : nodes) EXPECT_TRUE(std::binary_search(control.begin(), control.end(), node));

  const auto head = provider.release_head();
  ASSERT_TRUE(head);
  EXPECT_EQ(provider.release_head(), head);
  const auto release = provider.release(*head);
  EXPECT_TRUE(release.complete);
  EXPECT_EQ(release.head, *head);
  EXPECT_EQ(sorted_ids(release.data), sorted_ids({kept, replacement}));
  ASSERT_TRUE(release.clock.contains(dot.author));
  EXPECT_GE(release.clock.at(dot.author), dot.sequence);
  const auto release_control = sorted_ids(release.control);
  for (const auto& node : nodes) EXPECT_TRUE(std::binary_search(release_control.begin(), release_control.end(), node));
  contract::Hash256 unknown{};
  unknown.bytes[0] = 0x77;
  EXPECT_THROW(provider.release(unknown), std::invalid_argument);

  // No CONTROL epoch, no retirements.
  EXPECT_FALSE(provider.control_epoch());
  bool removed = false;
  EXPECT_FALSE(provider.within_control_epoch(1, [&] { removed = true; }));
  EXPECT_FALSE(removed);

  // A commit moves the generation, and the last inventory is behind it.
  (void)commit_refs(a, space, "more", {});
  EXPECT_NE(provider.generation(), inventory.generation);
  EXPECT_EQ(provider.known_generation(), std::numeric_limits<uint64_t>::max());
  a.stop();
}

// What nothing refers to leaves every holder (the maintainer, 2026-12-21), however its copy came. A
// member that joins after a commit gets the head's tree by reading it, not from the commit, and once
// the head has moved on and the grace has passed that copy goes there as it does on the author. The
// author's walk of the new member is over before the read, so nothing but the read brings the copy.
TEST(NodeMaintenance, ATreeNodeFetchedByAReadGoesOnceNoHeadNamesIt) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  // The passes' own: the spaces' CONTROL epoch moves by it, and a removal needs a later epoch than the first sighting.
  dannan::test::SteppedTime steady;
  Cluster cluster;
  ClusterNodeOptions options;
  options.wall = &wall;
  options.garbage_grace = 2h;
  options.maintenance.time = &steady;
  options.store.replication = 2;
  options.store.write_copies = 2;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  a.start();
  const auto space = open_registers(a, "test/gc-fetched-tree");
  (void)commit_refs(a, space, "k", {});
  auto* opened = a.dagda_node().spaces()->find(space);
  ASSERT_NE(opened, nullptr);
  const auto root_now = [&] {
    const auto view = opened->current();
    return view ? opened->fields(*view).root : std::nullopt;
  };
  const auto before = root_now();
  ASSERT_TRUE(before);
  ASSERT_TRUE(a.control().has(*before));

  b.start();
  ASSERT_TRUE(cluster.converged());
  const auto walked = [&] {
    const auto lines = a.log().lines();
    return std::any_of(lines.begin(), lines.end(), [](const auto& line) { return line.find("every claim made here is made on") != std::string::npos; });
  };
  ASSERT_TRUE(test::wait_until(walked, 60s)) << "the walk of the new member never ended";
  ASSERT_FALSE(b.control().has(*before)) << "there before any read, so nothing is tested";
  ASSERT_EQ(open_registers(b, "test/gc-fetched-tree"), space);
  ASSERT_TRUE(b.api().registers().get(space, "k", register_deadline).finished);
  ASSERT_TRUE(b.control().has(*before)) << "the read did not fetch the tree";

  // A commit's stamp follows the machine's clock, and is refused far ahead of this one: brought up to it.
  const auto advance = [&](std::chrono::milliseconds by) {
    wall.advance(by);
    steady.advance(by);
  };
  advance(std::chrono::milliseconds(ports.wall().unix_ms() - wall.unix_ms()));
  (void)commit_refs(a, space, "k", {});
  (void)commit_refs(a, space, "more", {});
  const auto after = root_now();
  ASSERT_TRUE(after);
  ASSERT_NE(*after, *before);
  EXPECT_TRUE(b.api().heads().read(space, HeadRead::converged, register_deadline).finished);
  EXPECT_TRUE(b.api().registers().get(space, "more", register_deadline).finished);
  // The passes that release and first see it unreferenced, then those past the grace.
  for (int pass = 0; pass < 4; ++pass)
    for (auto* node : {&a, &b}) (void)node->run_maintenance_once();
  EXPECT_TRUE(a.control().has(*before) && b.control().has(*before)) << "freed inside the grace";
  advance(3h);
  const auto passes_until = [&](const std::function<bool()>& done) {
    return test::wait_until(
        [&] {
          for (auto* node : {&a, &b}) (void)node->run_maintenance_once();
          advance(10min);
          return done();
        },
        60s);
  };
  ASSERT_TRUE(passes_until([&] { return !a.control().has(*before); })) << "the author never freed it, so the reader's copy says nothing";
  EXPECT_TRUE(passes_until([&] { return !b.control().has(*before); })) << "the copy a read fetched is never collected";
  for (auto* node : {&a, &b}) EXPECT_TRUE(node->control().has(*after)) << node->name() << " dropped a tree node its head names";
}

// Lugh's finding (2026-12-25): a space nobody has founded holds the genesis record alone, which says
// nothing of what the cluster wrote. An inventory counts it as naming nothing, so it holds no sweep
// back, and leaves no view of it: a read after the inventory asks the members and founds, as one
// before it does. The view's clock stands still, so a view the inventory left would answer.
TEST(NodeMaintenance, AnInventoryLeavesNoViewOfASpaceNobodyHasFoundedAndIsNotHeldByIt) {
  dannan::test::SteppedTime still;
  std::atomic<bool> held_back{true};
  Cluster cluster;
  ClusterNodeOptions options;
  options.exchange.view_time = &still;
  auto& a = cluster.add("a", options);
  a.start();
  heads::RegisterReachability provider(a.dagda_node().register_spaces(), a.dagda_node().spaces(), [&a] { return std::vector<heads::NodeId>{a.id()}; });
  auto registers = Context::Registers::defaults();
  registers.unread = [&held_back, stranger = heads::NodeId::random()] {
    return held_back ? std::vector<heads::NodeId>{stranger} : std::vector<heads::NodeId>{};
  };
  const auto opened = a.api().registers().open("test/unfounded", registers, register_deadline);
  ASSERT_TRUE(opened.opened) << opened.why;

  for (const auto how : {HeadRead::current, HeadRead::local, HeadRead::converged}) {
    SCOPED_TRACE(static_cast<int>(how));
    const auto inventory = provider.inventory({});
    EXPECT_TRUE(inventory.complete);
    EXPECT_TRUE(inventory.data.empty());
    EXPECT_TRUE(inventory.control.empty());
    EXPECT_EQ(provider.known_generation(), inventory.generation) << "the collector waits on a space nobody has founded";
    const auto read = a.api().heads().read(opened.space, how, register_deadline);
    EXPECT_TRUE(read.finished) << read.why;
    EXPECT_FALSE(read.view) << "generation " << read.view->generation;
  }
  (void)a.run_maintenance_once();
  const auto swept = a.run_maintenance_once();
  ASSERT_TRUE(swept.gc && swept.gc->data) << swept.gc_skipped;
  EXPECT_TRUE(swept.gc->data->permitted) << swept.gc->data->reason;

  (void)provider.inventory({});
  held_back = false;
  const auto founded = a.api().heads().read(opened.space, HeadRead::local, register_deadline);
  ASSERT_TRUE(founded.finished) << founded.why;
  ASSERT_TRUE(founded.view);
  EXPECT_EQ(founded.view->generation, 2u) << "the read did not found the space";
  EXPECT_EQ(provider.known_generation(), std::numeric_limits<uint64_t>::max()) << "the founding did not move the stamp";
  EXPECT_TRUE(provider.inventory({}).complete);
  a.stop();
}

// The same view would answer a converged read as finished while a member that may hold the space's
// writes is away. The read names that member instead, whatever inventory came before it.
TEST(NodeMaintenance, AConvergedReadAfterAnInventoryStillNamesTheMemberNotHeard) {
  dannan::test::SteppedTime still;
  Cluster cluster;
  ClusterNodeOptions options;
  options.exchange.view_time = &still;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b.id()));
  heads::RegisterReachability provider(a.dagda_node().register_spaces(), a.dagda_node().spaces(), [&a] { return std::vector<heads::NodeId>{a.id()}; });
  auto registers = Context::Registers::defaults();
  registers.unread = [away = b.id()] { return std::vector<heads::NodeId>{away}; };
  const auto opened = a.api().registers().open("test/unfounded", registers, register_deadline);
  ASSERT_TRUE(opened.opened) << opened.why;

  (void)provider.inventory({});
  const auto read = a.api().heads().read(opened.space, HeadRead::converged, register_deadline);
  EXPECT_FALSE(read.finished) << "answered with a member not heard";
  EXPECT_FALSE(read.view);
  EXPECT_NE(read.why.find(dannan::identity::to_string(b.id())), std::string::npos) << read.why;
  a.stop();
}

// An unfounded space is one no peer is known to have founded: a generation heard from a peer, whose
// head is not here yet, holds the collector until that head is.
TEST(NodeMaintenance, AFoundingHeardOfAndNotYetHeldHoldsTheCollector) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  heads::RegisterReachability provider(a.dagda_node().register_spaces(), a.dagda_node().spaces(), [&a] { return std::vector<heads::NodeId>{a.id()}; });
  const auto peer = heads::NodeId::random();
  auto registers = Context::Registers::defaults();
  registers.unread = [peer] { return std::vector<heads::NodeId>{peer}; };
  const auto opened = a.api().registers().open("test/unfounded", registers, register_deadline);
  ASSERT_TRUE(opened.opened) << opened.why;
  const auto inventory = provider.inventory({});
  ASSERT_TRUE(inventory.complete);
  ASSERT_EQ(provider.known_generation(), inventory.generation);

  auto* exchange = a.dagda_node().spaces()->exchange(opened.space);
  ASSERT_NE(exchange, nullptr);
  exchange->note_notice(peer, 2);
  EXPECT_EQ(provider.known_generation(), std::numeric_limits<uint64_t>::max());
  (void)provider.inventory({});
  EXPECT_EQ(provider.known_generation(), std::numeric_limits<uint64_t>::max()) << "a second inventory let the collector go on";
  a.stop();
}

// Two nodes and a founded space: an object it names has a copy here and none on the peer, and garbage
// lies beside it here. The peer was away for the commit, so its copy is repair's to make.
struct FoundedBesideUnfounded {
  explicit FoundedBesideUnfounded(bool founder = true) : wall(ports.wall().unix_ms()) {
    refer_to_nothing(owner);
    ClusterNodeOptions options;
    options.wall = &wall;
    options.garbage_grace = 1min;
    options.store.replication = 2;
    a = &cluster.add("a", options);
    b = &cluster.add("b", options);
    // The lowest id founds: a founder's run is refused, a follower waits for the founder.
    if ((a->founding_id() < b->founding_id()) != founder) std::swap(a, b);
  }
  void begin() {
    cluster.start_all();
    ASSERT_TRUE(cluster.converged());
    b->stop();
    ASSERT_TRUE(cluster.dead_to(*a, b->id()));
    founded = open_registers(*a, "test/founded");
    named = orphan(*a, 82);
    garbage = orphan(*a, 83);
    ASSERT_TRUE(commit_refs(*a, founded, "k", {named}));
    b->start();
    ASSERT_TRUE(cluster.converged());
    a->dagda_node().register_reachability(domain::domain_v1, owner);
    // A member that never answers: the founding is refused for as long as it is unheard.
    auto registers = Context::Registers::defaults();
    registers.unread = [this] { return held_back ? std::vector<heads::NodeId>{stranger} : std::vector<heads::NodeId>{}; };
    const auto opened = a->api().registers().open("test/unfounded", registers, register_deadline);
    ASSERT_TRUE(opened.opened) << opened.why;
    unfounded = opened.space;
  }
  void end() {
    a->dagda_node().unregister_reachability(domain::domain_v1);
    a->stop();
    b->stop();
  }

  test::TestPorts ports;
  dannan::test::SteppedWall wall;
  test::TestProvider owner;
  std::atomic<bool> held_back{true};
  const heads::NodeId stranger = heads::NodeId::random();
  Cluster cluster;
  ClusterNode* a = nullptr;
  ClusterNode* b = nullptr;
  heads::SpaceId founded{};
  heads::SpaceId unfounded{};
  store::ObjectId named{};
  store::ObjectId garbage{};
};

// One space nobody can found must not stop the node's work for every other: the founded space's garbage
// goes and its missing copy is made while the other's founding is refused, and Status names the space
// held until it is founded.
TEST(NodeMaintenance, ASpaceWhoseFoundingIsRefusedStopsNoOtherSpacesSweepOrRepair) {
  FoundedBesideUnfounded c;
  ASSERT_NO_FATAL_FAILURE(c.begin());
  auto& a = *c.a;
  for (int pass = 0; pass < 4; ++pass) {
    const auto report = a.run_maintenance_once();
    EXPECT_TRUE(report.gc) << report.gc_skipped;
    c.wall.advance(10min);
  }
  EXPECT_FALSE(a.data().has(c.garbage)) << "the unfounded space held the sweep";
  EXPECT_TRUE(test::wait_until(
      [&] {
        (void)a.run_maintenance_once();
        return c.b->data().has(c.named);
      },
      20s))
      << "the unfounded space held repair";
  EXPECT_TRUE(a.data().has(c.named));
  auto* here = a.dagda_node().spaces()->find(c.unfounded);
  ASSERT_NE(here, nullptr);
  EXPECT_LE(here->replica().committed_generation(), 1u) << "the space was founded, so nothing is tested";
  EXPECT_EQ(text(a, "dagda.heads.unfounded"), "test/unfounded:refused");

  c.held_back = false;
  const auto founded = a.api().heads().read(c.unfounded, HeadRead::local, register_deadline);
  ASSERT_TRUE(founded.view) << founded.why;
  (void)a.run_maintenance_once();
  EXPECT_EQ(text(a, "dagda.heads.unfounded"), "");
  c.end();
}

// The same on a node that is not the one to found: its turn waits for a founder that never founds, and
// what every other space has to release is released meanwhile.
TEST(NodeMaintenance, ASpaceWaitingForItsFounderHoldsNoOtherSpacesRelease) {
  FoundedBesideUnfounded c(false);
  ASSERT_NO_FATAL_FAILURE(c.begin());
  auto& a = *c.a;
  bool waited = false;
  EXPECT_TRUE(test::wait_until(
      [&] {
        const auto report = a.run_maintenance_once();
        c.wall.advance(10min);
        for (const auto& turn : report.metadata) waited = waited || turn.waited;
        return report.gc && report.gc->tombstones && report.gc->tombstones->permitted;
      },
      10s))
      << "the space waiting for its founder held every other space's release";
  EXPECT_TRUE(waited) << "no space waited for its founder, so nothing is tested";
  auto* here = a.dagda_node().spaces()->find(c.unfounded);
  ASSERT_NE(here, nullptr);
  EXPECT_LE(here->replica().committed_generation(), 1u) << "the space was founded, so nothing is tested";
  // The lowest active id founds a space (heads plan, H27). It runs no pass here, so the lease space
  // waits for it as this one does, and both are named with that reason.
  EXPECT_EQ(text(a, "dagda.heads.unfounded"), "lease:waiting,test/unfounded:waiting");
  c.end();
}

// A founding heard of and not yet held is another matter: what it names is unknown here, so the sweep
// waits for its head, whatever other space is founded.
TEST(NodeMaintenance, AFoundingHeardOfHoldsTheSweepBesideAFoundedSpace) {
  FoundedBesideUnfounded c;
  ASSERT_NO_FATAL_FAILURE(c.begin());
  auto* exchange = c.a->dagda_node().spaces()->exchange(c.unfounded);
  ASSERT_NE(exchange, nullptr);
  exchange->note_notice(c.stranger, 2);
  for (int pass = 0; pass < 4; ++pass) {
    (void)c.a->run_maintenance_once();
    c.wall.advance(10min);
  }
  EXPECT_TRUE(c.a->data().has(c.garbage)) << "swept with a head heard of and not held";
  EXPECT_TRUE(c.a->data().has(c.named));
  c.end();
}

// The founding not heard of at all: a peer founded the space, named an object this node holds a copy
// of, and went away before this node opened the space. The inventory here names nothing of it, with an
// owner that names nothing either; the peer's claim keeps the object while the sweep frees another.
TEST(NodeMaintenance, WhatAPeersUnheardFoundingNamesIsNotCollected) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  test::TestProvider owner;
  refer_to_nothing(owner);
  Cluster cluster;
  ClusterNodeOptions options;
  options.wall = &wall;
  options.garbage_grace = 1min;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto named = orphan(a, 80);
  ASSERT_EQ(orphan(b, 80), named);
  const auto unnamed = orphan(a, 81);
  const std::string name = "test/unfounded";
  const auto space = open_registers(b, name);
  ASSERT_TRUE(commit_refs(b, space, "k", {named}));
  ASSERT_TRUE(test::wait_until([&] { return a.claims().retained(contract::RetentionClass::data, named); }, 20s)) << "the commit's claim never came here";
  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b.id()));

  a.dagda_node().register_reachability(domain::domain_v1, owner);
  const auto opened = a.api().registers().open(name, Context::Registers::defaults(), register_deadline);
  ASSERT_TRUE(opened.opened) << opened.why;
  ASSERT_EQ(opened.space, space);
  for (int pass = 0; pass < 4; ++pass) {
    const auto report = a.run_maintenance_once();
    ASSERT_TRUE(report.gc) << report.gc_skipped;
    wall.advance(10min);
  }
  auto* here = a.dagda_node().spaces()->find(space);
  ASSERT_NE(here, nullptr);
  // The passes may found the space here, over nothing; what they may not have is the peer's register.
  const auto read = a.api().registers().get(space, "k", register_deadline);
  EXPECT_FALSE(read.value) << "the peer's register came here, so nothing is tested";
  EXPECT_FALSE(a.data().has(unnamed)) << "no sweep ran, so nothing is tested";
  EXPECT_TRUE(a.claims().retained(contract::RetentionClass::data, named));
  EXPECT_TRUE(a.data().has(named));
  a.dagda_node().unregister_reachability(domain::domain_v1);
  a.stop();
}

// Genesis alone is not proof that nothing was written: this node's heads file is one from before the
// founding, put back over a checkpoint that is past it. The replica knows it must recover, and until it
// has, what the lost head named is unknown and the inventory is not complete.
TEST(NodeMaintenance, AReplicaThatLostItsHeadsIsNotCountedAsUnfounded) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  const std::string name = "test/lost-heads";
  auto registers = Context::Registers::defaults();
  registers.unread = [stranger = heads::NodeId::random()] { return std::vector<heads::NodeId>{stranger}; };
  const auto unfounded = a.api().registers().open(name, registers, register_deadline);
  ASSERT_TRUE(unfounded.opened) << unfounded.why;
  const auto file = heads::space_directory(a.state(), unfounded.space) / "heads.meta";
  a.stop();
  ASSERT_TRUE(std::filesystem::exists(file));
  dannan::test::TempDir saved;
  std::filesystem::copy_file(file, saved.path() / "heads.meta");

  a.start();
  const auto space = open_registers(a, name);
  ASSERT_EQ(space, unfounded.space);
  ASSERT_TRUE(commit_refs(a, space, "k", {orphan(a, 90)}));
  a.stop();
  std::filesystem::copy_file(saved.path() / "heads.meta", file, std::filesystem::copy_options::overwrite_existing);

  a.start();
  const auto opened = a.api().registers().open(name, registers, register_deadline);
  ASSERT_TRUE(opened.opened) << opened.why;
  auto* here = a.dagda_node().spaces()->find(space);
  ASSERT_NE(here, nullptr);
  ASSERT_TRUE(here->replica().recovery_required()) << "nothing was lost, so nothing is tested";
  const auto held = here->usable_head_identities();
  ASSERT_EQ(held.size(), 1u);
  ASSERT_LE(held.front().generation, 1u);
  heads::RegisterReachability provider(a.dagda_node().register_spaces(), a.dagda_node().spaces(), [&a] { return std::vector<heads::NodeId>{a.id()}; });
  EXPECT_FALSE(provider.inventory({}).complete);
  a.stop();
}

// Another author's commit on `parent`, as a peer makes it: key `key` naming `refs`.
heads::Record peer_commit(ClusterNode& node, const heads::SpaceId& space, const heads::SpaceView& parent, const heads::Record& record, const std::string& key,
                          std::vector<store::ObjectId> refs) {
  std::shared_ptr<const heads::RegisterMap> map;
  for (auto& [id, held] : node.dagda_node().register_spaces().snapshot())
    if (id == space) map = held;
  if (!map) throw std::runtime_error("register space not open");
  auto nodes = heads::ControlTreeNodeStore::for_commit(node.control(), node.store());
  const auto author = dannan::identity::NodeId::random();
  const auto fields = map->codec()->head_fields(parent.state);
  const std::optional<heads::ExternalIdentity> identity;
  const heads::TreePause pause;
  const heads::MutationContext context{record, parent.state, fields, {author, 1}, identity, nodes, nodes, map->now(), pause, author};
  auto mutation = map->mutation({heads::RegisterOp::put(key, bytes_of("v"), std::move(refs))}, std::make_shared<heads::RegisterWritten>())(parent.state);
  mutation->edit(context);
  mutation->stamp(context);
  mutation->advance_clock(context);
  mutation->apply(context);
  return test::record_after(record, map->codec()->encode_full(mutation->state()));
}

// A head that comes to stand beside this node's own, at the same generation, names objects the
// inventory taken before it does not: the stamp moves, so that inventory is used for nothing more,
// and the next one names what both heads do. A later head of the same generation and either hash
// order must do it, so one of each comes.
TEST(NodeMaintenance, ASecondHeadAtTheSameGenerationMovesTheRegisterStamp) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  heads::RegisterReachability provider(a.dagda_node().register_spaces(), a.dagda_node().spaces(), [&a] { return std::vector<heads::NodeId>{a.id()}; });
  const auto mine = orphan(a, 60);
  const auto space = open_registers(a, "test/gc-siblings");
  auto* opened = a.dagda_node().spaces()->find(space);
  ASSERT_NE(opened, nullptr);
  (void)commit_refs(a, space, "base", {});
  const auto parent = opened->current();
  ASSERT_TRUE(parent);
  const auto held = opened->replica().accepted_heads();
  ASSERT_EQ(held.size(), 1u);

  // Three heads on one parent, each naming its own object. The middle one by hash stands first,
  // and the other two come beside it, one ordered before it and one after, whatever the hashes
  // drawn: hashes are random, so a fixed head and peers tried until one fell on each side
  // missed a side in about one run in sixteen.
  std::vector<std::pair<heads::Record, store::ObjectId>> drawn;
  const std::vector<store::ObjectId> names{mine, orphan(a, 61), orphan(a, 62)};
  for (size_t i = 0; i < names.size(); ++i) drawn.emplace_back(peer_commit(a, space, *parent, held.front(), "key" + std::to_string(i), {names[i]}), names[i]);
  std::sort(drawn.begin(), drawn.end(), [](const auto& x, const auto& y) { return x.first.hash < y.first.hash; });
  ASSERT_LT(drawn[0].first.hash, drawn[1].first.hash);
  ASSERT_LT(drawn[1].first.hash, drawn[2].first.hash);
  const auto& own = drawn[1].first;
  ASSERT_TRUE(opened->replica().store_commit(own));
  ASSERT_TRUE(opened->accept(heads::Acceptance{own.generation, own.hash, 1, {a.id()}}));
  ASSERT_EQ(opened->replica().accepted_heads().size(), 1u);

  std::vector<store::ObjectId> expected{drawn[1].second};
  for (const auto& [record, theirs] : {drawn[0], drawn[2]}) {
    ASSERT_EQ(record.generation, own.generation);
    const auto inventory = provider.inventory({});
    ASSERT_TRUE(inventory.complete);
    ASSERT_EQ(provider.known_generation(), inventory.generation);
    EXPECT_EQ(sorted_ids(inventory.data), sorted_ids(expected));

    ASSERT_TRUE(opened->replica().store_commit(record));
    ASSERT_TRUE(opened->accept(heads::Acceptance{record.generation, record.hash, 1, {a.id()}}));
    EXPECT_NE(provider.generation(), inventory.generation);
    EXPECT_EQ(provider.known_generation(), std::numeric_limits<uint64_t>::max());
    expected.push_back(theirs);
    const auto next = provider.inventory({});
    EXPECT_TRUE(next.complete);
    EXPECT_EQ(sorted_ids(next.data), sorted_ids(expected));
    EXPECT_EQ(provider.known_generation(), next.generation);
  }
  a.stop();
}

// A node replaced by an empty one gets an object a register names from repair, not from a
// commit of its own. Once the register has moved on and the grace has passed the object goes
// from every node, that one too: a copy repair made is no more for ever than any other.
TEST(NodeMaintenance, ARepairedCopyGoesWithItsRegistersClaim) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  ClusterNodeOptions options;
  options.wall = &wall;
  options.garbage_grace = 2h;
  options.store.replication = 2;
  options.store.write_copies = 2;
  Cluster cluster;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  WriteOptions write;
  write.ack_level = Durability::replicated;
  const auto put = [&](uint64_t n) {
    const auto written = a.api().objects().write(test::numbered(n), write, register_deadline);
    EXPECT_EQ(written.acknowledged(), 2u);
    return written.id;
  };
  const auto before = put(130);
  const auto after = put(131);
  const auto space = open_registers(a, "test/gc-repaired");
  (void)commit_refs(a, space, "k", {before});

  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b.id()));
  std::filesystem::remove_all(b.backend());
  std::filesystem::remove_all(b.state());
  b.start();
  ASSERT_TRUE(cluster.converged());
  ASSERT_FALSE(b.data().has(before));
  ASSERT_EQ(open_registers(b, "test/gc-repaired"), space);
  const auto passes_until = [&](const std::function<bool()>& done) {
    return test::wait_until(
        [&] {
          (void)a.run_maintenance_once();
          (void)b.run_maintenance_once();
          return done();
        },
        90s);
  };
  ASSERT_TRUE(passes_until([&] { return b.data().has(before); })) << "repair did not bring back what the register names";

  (void)commit_refs(a, space, "k", {after});
  EXPECT_TRUE(b.api().heads().read(space, HeadRead::converged, register_deadline).finished);
  // The passes that release and first see it unreferenced, then those past the grace.
  for (int pass = 0; pass < 4; ++pass) {
    (void)a.run_maintenance_once();
    (void)b.run_maintenance_once();
  }
  wall.advance(3h);
  (void)passes_until([&] { return !a.data().has(before) && !b.data().has(before); });
  EXPECT_FALSE(a.data().has(before));
  EXPECT_FALSE(b.data().has(before)) << "the repaired copy is never collected";
  EXPECT_TRUE(a.data().has(after));
}

// A holder is away while the register moves on, and the node that stayed releases and sweeps
// the object. Back, its first passes may still go by the head it left with: whatever they send,
// the object goes from both nodes for good.
TEST(NodeMaintenance, AHolderBackAfterTheReleaseLeavesNoCopyBehind) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  ClusterNodeOptions options;
  options.wall = &wall;
  options.garbage_grace = 2h;
  options.store.replication = 2;
  options.store.write_copies = 2;
  Cluster cluster;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  WriteOptions write;
  write.ack_level = Durability::durable;
  const auto put = [&](uint64_t n, size_t copies) {
    const auto written = a.api().objects().write(test::numbered(n), write, register_deadline);
    EXPECT_EQ(written.acknowledged(), copies);
    return written.id;
  };
  const auto before = put(140, 2);
  const auto space = open_registers(a, "test/gc-holder-away");
  ASSERT_EQ(open_registers(b, "test/gc-holder-away"), space);
  (void)commit_refs(a, space, "k", {before});
  EXPECT_TRUE(b.api().heads().read(space, HeadRead::converged, register_deadline).finished);
  for (int pass = 0; pass < 2; ++pass) {
    (void)a.run_maintenance_once();
    (void)b.run_maintenance_once();
  }

  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b.id()));
  const auto after = put(141, 1);
  (void)commit_refs(a, space, "k", {after});
  for (int pass = 0; pass < 4; ++pass) (void)a.run_maintenance_once();
  wall.advance(3h);
  ASSERT_TRUE(test::wait_until(
      [&] {
        (void)a.run_maintenance_once();
        return !a.data().has(before);
      },
      90s))
      << "the node that stayed never swept it";

  b.start();
  ASSERT_TRUE(cluster.converged());
  ASSERT_TRUE(b.data().has(before));
  (void)b.run_maintenance_once();
  ASSERT_EQ(open_registers(b, "test/gc-holder-away"), space);
  for (int pass = 0; pass < 4; ++pass) {
    (void)b.run_maintenance_once();
    (void)a.run_maintenance_once();
  }
  wall.advance(3h);
  (void)test::wait_until(
      [&] {
        (void)a.run_maintenance_once();
        (void)b.run_maintenance_once();
        return !a.data().has(before) && !b.data().has(before);
      },
      90s);
  EXPECT_FALSE(a.data().has(before)) << "the returning holder put it back for good";
  EXPECT_FALSE(b.data().has(before));
  EXPECT_TRUE(a.data().has(after));
}

// What a peer's new head is to the one held here: a child of it, as a commit is, or a second head
// at the same generation, as a commit made without seeing this node's is.
enum class Arrives { child, sibling };
class AHeadDuringANodesSweep : public testing::TestWithParam<Arrives> {};

// A peer's head arrives once the pass has judged its inventory current and before the sweep
// reaches what that head names; the claims it made have not arrived, as the owed copies journal or
// a partition holds them back. The object stays, through that pass and the ones after it, and an
// object no head names still goes.
TEST_P(AHeadDuringANodesSweep, KeepsWhatTheHeadNames) {
  test::TestProvider owner;
  refer_to_nothing(owner);
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  std::function<void()> at_data_gate;
  ClusterNodeOptions options;
  options.wall = &wall;
  options.garbage_grace = 2h;
  options.maintenance.trace = [&at_data_gate](std::string_view kind, std::string_view) {
    if (kind != "gate.data" || !at_data_gate) return;
    std::exchange(at_data_gate, nullptr)();
  };
  Cluster cluster;
  auto& a = cluster.add("a", options);
  a.start();
  const auto named = orphan(a, 100);
  const auto unnamed = orphan(a, 101);
  const auto space = open_registers(a, "test/gc-arrival");
  auto* opened = a.dagda_node().spaces()->find(space);
  ASSERT_NE(opened, nullptr);
  (void)commit_refs(a, space, "base", {});
  if (GetParam() == Arrives::child) (void)commit_refs(a, space, "mine", {});
  const auto parent = opened->current();
  const auto held = opened->replica().accepted_heads();
  if (GetParam() == Arrives::sibling) (void)commit_refs(a, space, "mine", {});
  ASSERT_TRUE(parent);
  ASSERT_EQ(held.size(), 1u);
  const auto record = peer_commit(a, space, *parent, held.front(), "theirs", {named});

  a.dagda_node().register_reachability(domain::domain_v1, owner);
  // Built, then swept: both objects are seen unreferenced, and wait.
  (void)a.run_maintenance_once();
  const auto first = a.run_maintenance_once();
  ASSERT_TRUE(first.gc && first.gc->data);
  ASSERT_TRUE(first.gc->data->permitted) << first.gc->data->reason;
  wall.advance(2h + 1min);

  bool arrived = false;
  at_data_gate = [&] {
    ASSERT_TRUE(a.data().has(named));
    ASSERT_TRUE(opened->replica().store_commit(record));
    arrived = opened->accept(heads::Acceptance{record.generation, record.hash, 1, {a.id()}});
  };
  const auto swept = a.run_maintenance_once();
  ASSERT_TRUE(swept.gc && swept.gc->data);
  ASSERT_TRUE(swept.gc->data->permitted) << swept.gc->data->reason;
  ASSERT_TRUE(arrived);
  EXPECT_TRUE(a.data().has(named)) << "deleted under the head that names it";

  for (int pass = 0; pass < 4; ++pass) {
    (void)a.run_maintenance_once();
    wall.advance(2h + 1min);
  }
  EXPECT_TRUE(a.data().has(named));
  EXPECT_FALSE(a.data().has(unnamed)) << "the sweep never ran again";
  a.dagda_node().unregister_reachability(domain::domain_v1);
  a.stop();
}

INSTANTIATE_TEST_SUITE_P(NodeMaintenance, AHeadDuringANodesSweep, testing::Values(Arrives::child, Arrives::sibling),
                         [](const auto& tested) { return std::string(tested.param == Arrives::child ? "Child" : "Sibling"); });

// With no owner registered and a register space open, the node's own collector runs: an object
// a register named and no longer names goes once the grace has run; the one still named stays;
// one claimed by a commit still in flight stays; and an object this node never claimed stays,
// whatever its age, since with no owner nothing says it is not an owner's.
TEST(NodeMaintenance, WithNoOwnerTheRegisterSpacesFeedTheCollector) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  ClusterNodeOptions options;
  options.wall = &wall;
  options.garbage_grace = 1min;
  auto& a = cluster.add("a", options);
  a.start();
  const auto x = orphan(a, 40);
  const auto y = orphan(a, 41);
  const auto z = orphan(a, 42);
  const auto w = orphan(a, 43);
  const auto space = open_registers(a, "test/gc-no-owner");
  const auto first = commit_refs(a, space, "k", {x});
  ASSERT_TRUE(first);
  (void)commit_refs(a, space, "k", {y});
  EXPECT_TRUE(a.claims().retained(contract::RetentionClass::data, x));

  // A commit in flight: its dot reserved and its claim written, its head not yet committed.
  auto* opened = a.dagda_node().spaces()->find(space);
  ASSERT_NE(opened, nullptr);
  const auto view = opened->current();
  ASSERT_TRUE(view);
  const auto in_flight = opened->replica().reserve_mutation_dot(a.id(), opened->fields(*view).clock);
  a.claims().retain(contract::RetentionClass::data, z, {in_flight.author, in_flight.sequence});

  EXPECT_EQ(figure(a, "dagda.gc.register_spaces"), 1u);
  // The first pass builds the inventory and uses it for nothing; the second releases what no
  // register names and first sees it unreferenced.
  const auto built = a.run_maintenance_once();
  ASSERT_TRUE(built.gc) << built.gc_skipped;
  EXPECT_TRUE(built.gc->rebuilt_inventory);
  const auto swept = a.run_maintenance_once();
  ASSERT_TRUE(swept.gc && swept.gc->data);
  EXPECT_TRUE(swept.gc->data->permitted) << swept.gc->data->reason;
  EXPECT_FALSE(a.claims().retained(contract::RetentionClass::data, x));
  EXPECT_TRUE(a.claims().retained(contract::RetentionClass::data, y));
  EXPECT_TRUE(a.claims().retained(contract::RetentionClass::data, z));
  EXPECT_TRUE(a.data().has(x)) << "freed before the grace";
  // The orphan grace is the longer of the domain's and the retry window (five minutes).
  wall.advance(10min);
  (void)a.run_maintenance_once();
  wall.advance(10min);
  (void)a.run_maintenance_once();
  EXPECT_FALSE(a.data().has(x));
  EXPECT_TRUE(a.data().has(y));
  EXPECT_TRUE(a.data().has(z));
  EXPECT_TRUE(a.data().has(w)) << "never claimed here, so not this node's to free with no owner";
  EXPECT_GT(figure(a, "dagda.gc.reclaimed_bytes"), 0u);
  EXPECT_EQ(text(a, "dagda.gc.data_gate"), "open");
  wall.advance(24h * 60);
  (void)a.run_maintenance_once();
  (void)a.run_maintenance_once();
  EXPECT_TRUE(a.data().has(w));
  EXPECT_TRUE(a.data().has(y));
  a.stop();
}

// A node that commits before every pass still collects: what its commits supersede goes once the
// grace has run, though no pass ever finds the inventory as the last one left it. What a register
// names stays throughout. The quiet passes at the end show that the object could be freed, and that
// only the commits held it.
TEST(NodeMaintenance, WithACommitBeforeEveryPassWhatTheySupersedeStillGoes) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  ClusterNodeOptions options;
  options.wall = &wall;
  options.garbage_grace = 1min;
  auto& a = cluster.add("a", options);
  a.start();
  const auto dropped = orphan(a, 40);
  const auto kept = orphan(a, 41);
  const auto space = open_registers(a, "test/gc-never-quiet");
  ASSERT_TRUE(commit_refs(a, space, "k", {dropped}));
  ASSERT_TRUE(commit_refs(a, space, "k", {kept}));

  // Ten passes, a commit before each and ten minutes between: far past the orphan grace, the
  // longer of the domain's and the retry window (five minutes).
  for (uint64_t round = 0; round < 10; ++round) {
    ASSERT_TRUE(commit_refs(a, space, "busy", {orphan(a, 100 + round)}));
    const auto pass = a.run_maintenance_once();
    ASSERT_TRUE(pass.gc) << pass.gc_skipped;
    ASSERT_TRUE(a.data().has(kept)) << "round " << round;
    ASSERT_TRUE(a.data().has(store::object_id(test::numbered(100 + round)))) << "round " << round;
    wall.advance(10min);
  }
  EXPECT_FALSE(a.data().has(dropped)) << "nothing freed in ten passes: " << text(a, "dagda.gc.data_gate");

  for (int quiet = 0; quiet < 4; ++quiet) {
    (void)a.run_maintenance_once();
    wall.advance(10min);
  }
  EXPECT_FALSE(a.data().has(dropped)) << "not held by the commits alone: " << text(a, "dagda.gc.data_gate");
  EXPECT_TRUE(a.data().has(kept));
  a.stop();
}

// A peer put back from an older copy of its state commits again: its claim is here, its head not
// yet. This node's own head already covers the number the peer commits under, from before the
// restore, so the claim looks like one whose commit came and went. It is not, and it stays.
TEST(NodeMaintenance, ARestoredPeersClaimOutlivesTheWaitForItsHead) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  ClusterNodeOptions options;
  options.wall = &wall;
  options.garbage_grace = 1min;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const std::string name = "test/directory";
  const auto space = open_registers(a, name);
  ASSERT_EQ(open_registers(b, name), space);
  ASSERT_TRUE(commit_refs(a, space, "k", {}));

  a.stop();
  dannan::test::TempDir saved;
  std::filesystem::copy(a.state(), saved.path() / "state", std::filesystem::copy_options::recursive);
  a.start();
  ASSERT_TRUE(cluster.converged());
  (void)open_registers(a, name);
  heads::Dot last;
  for (int n = 0; n < 8; ++n) last = commit_refs(a, space, "k", {});
  ASSERT_TRUE(last);
  const auto covered = [&] {
    if (!b.api().heads().read(space, HeadRead::converged, register_deadline).finished) return 0ULL;
    auto* opened = b.dagda_node().spaces()->find(space);
    const auto view = opened->current();
    if (!view) return 0ULL;
    const auto clock = opened->fields(*view).clock;
    const auto found = clock.find(last.author);
    return found == clock.end() ? 0ULL : static_cast<unsigned long long>(found->second);
  };
  ASSERT_TRUE(test::wait_until([&] { return covered() >= last.sequence; }, 20s));
  b.stop();
  a.stop();

  // Alone, so that its commit is made before it hears its peer.
  std::filesystem::remove_all(a.state());
  std::filesystem::copy(saved.path() / "state", a.state(), std::filesystem::copy_options::recursive);
  a.start();
  (void)open_registers(a, name);
  const auto piece = orphan(a, 70);
  const auto since = commit_refs(a, space, "since", {piece});
  ASSERT_TRUE(since);
  a.stop();

  b.start();
  (void)open_registers(b, name);
  ASSERT_EQ(orphan(b, 70), piece);
  const auto dropped = orphan(b, 71);
  ASSERT_TRUE(commit_refs(b, space, "mine", {dropped}));
  ASSERT_TRUE(commit_refs(b, space, "mine", {}));
  // As the peer's own claim brings it, ahead of the head that names it.
  b.claims().retain(contract::RetentionClass::data, piece, {since.author, since.sequence});

  for (int pass = 0; pass < 2; ++pass) {
    const auto report = b.run_maintenance_once();
    ASSERT_TRUE(report.gc) << report.gc_skipped;
  }
  EXPECT_FALSE(b.claims().retained(contract::RetentionClass::data, dropped)) << "the collector released nothing, so nothing is tested";
  EXPECT_TRUE(b.claims().retained(contract::RetentionClass::data, piece)) << "an acknowledged commit's claim went before its head came";
  wall.advance(24h * 60);
  for (int pass = 0; pass < 3; ++pass) (void)b.run_maintenance_once();
  EXPECT_TRUE(b.data().has(piece));
  b.stop();
}

// With no owner the inventory is the register spaces': a commit after it was published names
// what it does not, so a delete keeps the object the commit names, though the caller's clock
// covers the commit's claim, and says why; once a pass has published the commit, the object is
// kept as referenced, and once no register names it, it goes.
TEST(NodeMaintenance, ADeleteAfterACommitTheInventoryHasNotSeenKeepsWhatTheCommitNames) {
  Cluster cluster;
  auto& a = cluster.add("a", ClusterNodeOptions{});
  a.start();
  const auto x = orphan(a, 50);
  const auto y = orphan(a, 51);
  const auto space = open_registers(a, "test/remove-behind");
  ASSERT_TRUE(commit_refs(a, space, "k", {x}));
  const auto built = a.run_maintenance_once();
  ASSERT_TRUE(built.gc) << built.gc_skipped;
  ASSERT_NE(a.ledger().inventory(), nullptr);

  const auto named = commit_refs(a, space, "j", {y});
  ASSERT_TRUE(named);
  ASSERT_TRUE(a.claims().retained(contract::RetentionClass::data, y));
  const contract::RetentionClock observed{{named.author, named.sequence}};
  const auto behind = a.api().objects().remove({y}, observed, {}, register_deadline);
  EXPECT_TRUE(behind.finished) << behind.why;
  EXPECT_EQ(behind.state(a.id(), y), store::RemoveState::kept_referenced);
  ASSERT_NE(behind.on(a.id()), nullptr);
  EXPECT_FALSE(behind.on(a.id())->why.empty());
  EXPECT_TRUE(a.data().has(y)) << "a committed register's object deleted";

  (void)a.run_maintenance_once();
  EXPECT_EQ(a.api().objects().remove({y}, observed, {}, register_deadline).state(a.id(), y), store::RemoveState::kept_referenced);
  EXPECT_TRUE(a.data().has(y));

  const auto dropped = a.api().registers().commit(space, {heads::RegisterOp::remove("j")}, register_deadline);
  ASSERT_TRUE(dropped.mutation.finished) << dropped.mutation.why;
  ASSERT_TRUE(a.api().heads().read(space, HeadRead::converged, register_deadline).finished);
  (void)a.run_maintenance_once();
  EXPECT_EQ(a.api().objects().remove({y}, observed, {}, register_deadline).state(a.id(), y), store::RemoveState::removed);
  EXPECT_FALSE(a.data().has(y));
  a.stop();
}

// A tree space beside the register spaces, as a host keeps its own state.
heads::SpaceId open_tree(ClusterNode& node, const std::string& name) {
  const auto opened = node.api().heads().open(test::founded_spec(name), register_deadline);
  EXPECT_TRUE(opened.opened) << opened.why;
  EXPECT_TRUE(node.api().heads().read(opened.space, HeadRead::converged, register_deadline).finished);
  return opened.space;
}

// A commit in a tree space that brings `id`, and so claims it here.
heads::Dot commit_piece(ClusterNode& node, const heads::SpaceId& space, const std::string& key, const store::ObjectId& id) {
  const auto evidence = node.api().heads().mutate_delta(space, test::neutral_mutation([&](test::NeutralEditing& editing) {
                                                          auto item = test::make_group(1);
                                                          test::NeutralRef ref;
                                                          ref.span = 1;
                                                          ref.id = id;
                                                          item.refs.push_back(ref);
                                                          editing.delta.upsert_keys[key] = item;
                                                        }),
                                                        register_deadline);
  EXPECT_TRUE(evidence.finished) << evidence.why;
  return evidence.outcome && evidence.outcome->dot ? *evidence.outcome->dot : heads::Dot{};
}

// The author record 0.5.0 wrote for a space that had none: the node's own id, nothing authored
// yet; or `author`, an id it had before. An upgraded store keeps it until it is opened
// (Replica::leave_node_author). Written before the space's first commit, or with `reserved` the
// highest number the author had given, so that no number it gives next is one a head already bears.
void author_as_0_5_0(dannan::storage::FileSystem& files, ClusterNode& node, const domain::StorageKey& key, const heads::SpaceId& space,
                     const heads::Magic& magic, const std::optional<heads::NodeId>& author = std::nullopt, uint64_t reserved = 0) {
  dannan::net::Writer plain;
  plain.fixed(author.value_or(node.id()).bytes);
  plain.u64(reserved);
  plain.u64(0);
  plain.u32(0);
  const auto aad = heads::replica_aad(domain::domain_v1, space)(magic);
  const auto sealed = heads::seal_file(key, magic, aad, plain.data());
  dannan::identity::durable_replace_file(heads::space_directory(node.state(), space) / "author.meta",
                                         std::string_view(reinterpret_cast<const char*>(sealed.data()), sealed.size()), files);
}

enum class Authors { own, shared };
enum class Owner { none, behind };

// A node with a tree space and a register space. The tree space's commit brings a piece and
// claims it; the register space then commits far past that commit's number. What the tree space
// claimed is not the register space's to release, whoever wrote both, so after the collector's
// passes and any grace the piece, its claim, and the tree's nodes with theirs are all still here.
void what_a_tree_space_claimed_stays(Authors authors, Owner with) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  ClusterNodeOptions options;
  options.wall = &wall;
  options.garbage_grace = 1min;
  auto& a = cluster.add("a", options);
  a.start();
  auto tree = open_tree(a, "test/own-state");
  auto registers = open_registers(a, "test/directory");
  if (authors == Authors::shared) {
    const auto key = a.node_local_key();
    const auto tree_magic = a.dagda_node().spaces()->find(tree)->spec().magics.author;
    const auto register_magic = a.dagda_node().spaces()->find(registers)->spec().magics.author;
    // Open, and nothing committed yet: the record is read at the first mutation.
    author_as_0_5_0(cluster.ports().files(), a, key, tree, tree_magic);
    author_as_0_5_0(cluster.ports().files(), a, key, registers, register_magic);
  }

  const auto piece = orphan(a, 60);
  const auto superseded = orphan(a, 61);
  std::optional<store::ObjectId> later;
  const auto claimed = commit_piece(a, tree, "pack", piece);
  ASSERT_TRUE(claimed);
  ASSERT_TRUE(a.claims().retained(contract::RetentionClass::data, piece));
  const auto first = commit_refs(a, registers, "k", {superseded});
  ASSERT_TRUE(first);
  heads::Dot last;
  for (int n = 0; n < 8; ++n) last = commit_refs(a, registers, "k", {});
  ASSERT_TRUE(last);
  if (authors == Authors::shared) {
    ASSERT_EQ(claimed.author, a.id());
    ASSERT_EQ(last.author, a.id());
    ASSERT_GE(last.sequence, claimed.sequence) << "the register space's clock does not reach the claim, so nothing is tested";
    // The upgrade: the store is opened again as it stands.
    a.stop();
    a.start();
    tree = open_tree(a, "test/own-state");
    registers = open_registers(a, "test/directory");
    // From here each space has an author of its own, and what it leaves is collected.
    later = orphan(a, 62);
    EXPECT_NE(commit_refs(a, registers, "k", {*later}).author, a.id());
    EXPECT_NE(commit_refs(a, registers, "k", {}).author, a.id());
    // Said once for each space, at the open that found it, by name.
    const auto said = [&](const std::string& name) {
      return a.log().count(dannan::status::LogLevel::warn, "head space " + name + " wrote until now under an author that may be a node id");
    };
    EXPECT_EQ(said("test/own-state"), 1u);
    EXPECT_EQ(said("test/directory"), 1u);
  } else {
    ASSERT_NE(claimed.author, last.author);
  }

  auto* space = a.dagda_node().spaces()->find(tree);
  ASSERT_NE(space, nullptr);
  const auto view = space->current();
  ASSERT_TRUE(view);
  std::vector<store::ObjectId> nodes;
  space->spec().tree->collect_nodes(*space->fields(*view).root, *space->reader(), nodes);
  ASSERT_FALSE(nodes.empty());

  // An owner whose answer is from before the commit: it names nothing and has observed no write.
  test::TestProvider owner;
  refer_to_nothing(owner);
  if (with == Owner::behind) a.dagda_node().register_reachability(domain::domain_v1, owner);

  for (int pass = 0; pass < 2; ++pass) {
    const auto report = a.run_maintenance_once();
    ASSERT_TRUE(report.gc) << report.gc_skipped;
  }
  EXPECT_TRUE(a.claims().retained(contract::RetentionClass::data, piece)) << "released by a space that never claimed it";
  for (int pass = 0; pass < 3; ++pass) {
    wall.advance(10min);
    (void)a.run_maintenance_once();
  }
  wall.advance(24h * 60);
  (void)a.run_maintenance_once();
  (void)a.run_maintenance_once();

  EXPECT_TRUE(a.data().has(piece)) << "what the tree space holds was deleted";
  EXPECT_TRUE(a.claims().retained(contract::RetentionClass::data, piece));
  for (const auto& node : nodes) {
    EXPECT_TRUE(a.control().has(node));
    EXPECT_TRUE(a.claims().retained(contract::RetentionClass::control, node));
  }
  // The collector did run, so what stayed was kept and not merely never looked at.
  EXPECT_FALSE(a.data().has(later.value_or(superseded)));
  if (with == Owner::behind) a.dagda_node().unregister_reachability(domain::domain_v1);
  a.stop();
}

TEST(NodeMaintenance, ARegisterSpaceReleasesNothingATreeSpaceClaimed) { what_a_tree_space_claimed_stays(Authors::own, Owner::none); }

// A store made by 0.5.0: every space of a node wrote under the node's own id.
TEST(NodeMaintenance, ARegisterSpaceReleasesNothingATreeSpaceClaimedUnderTheSameAuthor) { what_a_tree_space_claimed_stays(Authors::shared, Owner::none); }

TEST(NodeMaintenance, WithAnOwnerBehindARegisterSpaceReleasesNothingATreeSpaceClaimed) { what_a_tree_space_claimed_stays(Authors::own, Owner::behind); }

TEST(NodeMaintenance, WithAnOwnerBehindARegisterSpaceReleasesNothingATreeSpaceClaimedUnderTheSameAuthor) {
  what_a_tree_space_claimed_stays(Authors::shared, Owner::behind);
}

// Which spaces' new author a crash kept off the disk, the node having opened both; and, for
// both_and_the_tree_late, the host opening its tree space only once the collector has run.
enum class Cut { both, tree, registers, both_and_the_tree_late };

class ACrashWhileSpacesLeaveTheNodesId : public testing::TestWithParam<Cut> {};

// The upgrade's first open, cut by a crash before a space's author record is replaced: what else
// that open wrote stands, the old record is whole, and half a new one lies beside it. The next open
// finishes the change. Every claim is there at that open, and the collector takes nothing named.
TEST_P(ACrashWhileSpacesLeaveTheNodesId, LosesNoClaimAndNoObject) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  ClusterNodeOptions options;
  options.wall = &wall;
  options.garbage_grace = 1min;
  auto& a = cluster.add("a", options);
  a.start();
  auto tree = open_tree(a, "test/own-state");
  auto registers = open_registers(a, "test/directory");
  for (const auto& space : {tree, registers})
    author_as_0_5_0(cluster.ports().files(), a, a.node_local_key(), space, a.dagda_node().spaces()->find(space)->spec().magics.author);

  const auto piece = orphan(a, 80);
  const auto held = orphan(a, 81);
  const auto claimed = commit_piece(a, tree, "pack", piece);
  ASSERT_TRUE(commit_refs(a, registers, "held", {held}));
  heads::Dot last;
  for (int n = 0; n < 8; ++n) last = commit_refs(a, registers, "k", {});
  ASSERT_EQ(claimed.author, a.id());
  ASSERT_EQ(last.author, a.id());
  ASSERT_GE(last.sequence, claimed.sequence) << "the register space's clock does not reach the claim, so nothing is tested";

  std::vector<store::ObjectId> nodes;
  {
    auto* space = a.dagda_node().spaces()->find(tree);
    ASSERT_NE(space, nullptr);
    const auto view = space->current();
    ASSERT_TRUE(view);
    space->spec().tree->collect_nodes(*space->fields(*view).root, *space->reader(), nodes);
  }
  ASSERT_FALSE(nodes.empty());
  const auto all_held = [&](const std::string& when) {
    for (const auto& id : {piece, held}) {
      EXPECT_TRUE(a.data().has(id)) << when;
      EXPECT_TRUE(a.claims().retained(contract::RetentionClass::data, id)) << when;
    }
    for (const auto& node : nodes) {
      EXPECT_TRUE(a.control().has(node)) << when;
      EXPECT_TRUE(a.claims().retained(contract::RetentionClass::control, node)) << when;
    }
  };
  const auto own_author = [&](const heads::SpaceId& space) { return a.dagda_node().spaces()->find(space)->replica().author_ids(a.id(), {}).front(); };

  a.stop();
  std::vector<std::filesystem::path> cut;
  if (GetParam() != Cut::registers) cut.push_back(heads::space_directory(a.state(), tree) / "author.meta");
  if (GetParam() != Cut::tree) cut.push_back(heads::space_directory(a.state(), registers) / "author.meta");
  for (const auto& file : cut) std::filesystem::copy_file(file, file.string() + ".kept");
  a.start();
  tree = open_tree(a, "test/own-state");
  registers = open_registers(a, "test/directory");
  ASSERT_NE(own_author(tree), a.id());
  ASSERT_NE(own_author(registers), a.id());
  a.stop();
  for (const auto& file : cut) {
    std::filesystem::rename(file.string() + ".kept", file);
    std::ofstream(file.string() + ".tmp.1.0") << "half a record";
  }

  a.start();
  const bool late = GetParam() == Cut::both_and_the_tree_late;
  if (!late) tree = open_tree(a, "test/own-state");
  registers = open_registers(a, "test/directory");
  all_held("at the next open");
  EXPECT_NE(own_author(registers), a.id());
  if (!late) {
    EXPECT_NE(own_author(tree), a.id());
    EXPECT_NE(own_author(tree), own_author(registers));
  }

  // Written and let go of after the change, so collected: the collector did run.
  const auto later = orphan(a, 82);
  ASSERT_TRUE(commit_refs(a, registers, "k", {later}));
  ASSERT_TRUE(commit_refs(a, registers, "k", {}));
  for (int pass = 0; pass < 2; ++pass) {
    const auto report = a.run_maintenance_once();
    ASSERT_TRUE(report.gc) << report.gc_skipped;
  }
  all_held("after two passes");
  for (int pass = 0; pass < 3; ++pass) {
    wall.advance(24h * 20);
    (void)a.run_maintenance_once();
  }
  all_held("after sixty days");
  EXPECT_FALSE(a.data().has(later));
  if (late) {
    tree = open_tree(a, "test/own-state");
    EXPECT_NE(own_author(tree), a.id());
    EXPECT_NE(own_author(tree), own_author(registers));
    all_held("at the tree space's late open");
  }
  a.stop();
}

INSTANTIATE_TEST_SUITE_P(NodeMaintenance, ACrashWhileSpacesLeaveTheNodesId, testing::Values(Cut::both, Cut::tree, Cut::registers, Cut::both_and_the_tree_late),
                         [](const testing::TestParamInfo<Cut>& cut) {
                           switch (cut.param) {
                             case Cut::both:
                               return std::string("Both");
                             case Cut::tree:
                               return std::string("TheTreeSpace");
                             case Cut::registers:
                               return std::string("TheRegisterSpace");
                             case Cut::both_and_the_tree_late:
                               return std::string("BothAndTheTreeOpenedLate");
                           }
                           return std::string("Unnamed");
                         });

// What one node's tree space claimed, as the node it was claimed at is asked for it.
struct TreeClaims {
  heads::Dot dot;
  store::ObjectId piece;
  std::vector<store::ObjectId> nodes;
};

TreeClaims claim_in_tree(ClusterNode& node, const heads::SpaceId& tree, const store::ObjectId& piece) {
  TreeClaims out{commit_piece(node, tree, "pack", piece), piece, {}};
  auto* space = node.dagda_node().spaces()->find(tree);
  if (!space) {
    ADD_FAILURE() << "the tree space is not open";
    return out;
  }
  const auto view = space->current();
  if (!view) {
    ADD_FAILURE() << "the tree space has no view after its commit";
    return out;
  }
  space->spec().tree->collect_nodes(*space->fields(*view).root, *space->reader(), out.nodes);
  EXPECT_FALSE(out.nodes.empty());
  return out;
}

// The claims have reached `here`, with the nodes they are on.
bool claimed_at(ClusterNode& here, const TreeClaims& made) {
  const auto under = [&](contract::RetentionClass of, const store::ObjectId& id) { return here.claims().claims(of, id).adds.contains(made.dot.author); };
  return test::wait_until([&] {
    return under(contract::RetentionClass::data, made.piece) && std::all_of(made.nodes.begin(), made.nodes.end(), [&](const auto& node) {
             return here.control().has(node) && under(contract::RetentionClass::control, node);
           });
  });
}

void expect_held(ClusterNode& here, const TreeClaims& made, const std::string& when) {
  EXPECT_TRUE(here.data().has(made.piece)) << when;
  EXPECT_TRUE(here.claims().retained(contract::RetentionClass::data, made.piece)) << when;
  for (const auto& node : made.nodes) {
    EXPECT_TRUE(here.control().has(node)) << when;
    EXPECT_TRUE(here.claims().retained(contract::RetentionClass::control, node)) << when;
  }
}

// The head of `space` at `here` gives `dot`'s author that number or a later one.
bool lists(ClusterNode& here, const heads::SpaceId& space, const heads::Dot& dot) {
  return test::wait_until([&] {
    (void)here.api().heads().read(space, HeadRead::converged, register_deadline);
    auto* opened = here.dagda_node().spaces()->find(space);
    const auto view = opened->current();
    if (!view) return false;
    const auto clock = opened->fields(*view).clock;
    const auto found = clock.find(dot.author);
    return found != clock.end() && found->second >= dot.sequence;
  });
}

// As lists(), and every node of that head's tree is here too. A head read from its writer comes before the tree
// under it, so a writer stopped once the head is read may take the tree with it.
bool holds_tree_of(ClusterNode& here, const heads::SpaceId& space, const heads::Dot& dot) {
  if (!lists(here, space, dot)) return false;
  auto* opened = here.dagda_node().spaces()->find(space);
  return test::wait_until([&] {
    const auto view = opened->current();
    if (!view) return false;
    const auto root = opened->fields(*view).root;
    if (!root) return false;
    std::vector<store::ObjectId> nodes;
    try {
      opened->spec().tree->collect_nodes(*root, *opened->reader(), nodes);
    } catch (const std::exception&) {
      return false;
    }
    return std::all_of(nodes.begin(), nodes.end(), [&](const auto& node) { return here.control().has(node); });
  });
}

// Dannan at `here` no longer knows `id` was ever a node.
bool forgotten_at(ClusterNode& here, const heads::NodeId& id) {
  return test::wait_until([&] {
    const auto roster = here.context().nodes().roster();
    return std::none_of(roster.begin(), roster.end(), [&](const auto& record) { return record.id == id; });
  });
}

// The collector's passes at `here`, then its graces: `check` after each.
void collect_for_sixty_days(ClusterNode& here, dannan::test::SteppedWall& wall, const std::function<void(const std::string&)>& check) {
  for (int pass = 0; pass < 2; ++pass) {
    const auto report = here.run_maintenance_once();
    ASSERT_TRUE(report.gc) << report.gc_skipped;
  }
  check("after two passes");
  for (int pass = 0; pass < 3; ++pass) {
    wall.advance(24h * 20);
    (void)here.run_maintenance_once();
  }
  check("after sixty days");
}

ClusterNodeOptions stepped_options(const dannan::test::SteppedWall& wall, size_t copies) {
  ClusterNodeOptions options;
  options.wall = &wall;
  options.network_wall = &wall;
  options.garbage_grace = 1min;
  options.store.replication = copies;
  options.store.write_copies = copies;
  return options;
}

// Both spaces of `node` as 0.5.0 left them, under `author`: the node's own id, or one it had before.
void both_author_as(dannan::storage::FileSystem& files, ClusterNode& node, std::initializer_list<heads::SpaceId> spaces, const heads::NodeId& author,
                    uint64_t reserved = 0) {
  for (const auto& space : spaces)
    author_as_0_5_0(files, node, node.node_local_key(), space, node.dagda_node().spaces()->find(space)->spec().magics.author, author, reserved);
}

// The author record as the current form writes it: `author` current, `past` the ids before it. Taken
// as found at the space's open, as a 0.5.0 record (no past) is not (Replica::leave_node_author).
void author_record_as(dannan::storage::FileSystem& files, const std::filesystem::path& state, const domain::StorageKey& key, const heads::SpaceId& space,
                      const heads::Magic& magic, const heads::NodeId& author, uint64_t reserved, const std::vector<heads::NodeId>& past) {
  dannan::net::Writer plain;
  plain.fixed(author.bytes);
  plain.u64(reserved);
  plain.u64(0);
  plain.u32(static_cast<uint32_t>(past.size()));
  for (const auto& id : past) plain.fixed(id.bytes);
  const auto aad = heads::replica_aad(domain::domain_v1, space)(magic);
  const auto sealed = heads::seal_file(key, magic, aad, plain.data());
  dannan::identity::durable_replace_file(heads::space_directory(state, space) / "author.meta",
                                         std::string_view(reinterpret_cast<const char*>(sealed.data()), sealed.size()), files);
}

// What the node left behind does with the gone node's tree space: opens it only once the
// collector has run, or never opened it at all and only stores its objects.
enum class TreeHere { opened_late, never_opened };

class ANodeForgotten : public testing::TestWithParam<TreeHere> {};

// A peer of 0.5.0's wrote a tree space and a register space under its own id, and went. Dannan
// forgets a node not heard of for thirty days, so after a restart nothing in memory says that id
// was a node's. What the tree space claimed here under it is still not the register space's to
// release.
TEST_P(ANodeForgotten, KeepsWhatItsOtherSpaceClaimedHere) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  auto& a = cluster.add("a", stepped_options(wall, 2));
  auto& b = cluster.add("b", stepped_options(wall, 2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const bool late = GetParam() == TreeHere::opened_late;
  const auto tree = open_tree(a, "test/own-state");
  auto registers = open_registers(a, "test/directory");
  if (late) {
    ASSERT_EQ(open_tree(b, "test/own-state"), tree);
  }
  ASSERT_EQ(open_registers(b, "test/directory"), registers);
  both_author_as(cluster.ports().files(), a, {tree, registers}, a.id());

  const auto piece = orphan(a, 90);
  ASSERT_EQ(orphan(b, 90), piece);
  const auto made = claim_in_tree(a, tree, piece);
  ASSERT_EQ(made.dot.author, a.id());
  heads::Dot last;
  for (int n = 0; n < 8; ++n) last = commit_refs(a, registers, "k", {});
  ASSERT_EQ(last.author, a.id());
  ASSERT_GE(last.sequence, made.dot.sequence) << "the register space's clock does not reach the claim, so nothing is tested";
  ASSERT_TRUE(claimed_at(b, made)) << "the peer's claims never reached this node";
  ASSERT_TRUE(lists(b, registers, made.dot)) << "the register space's head here never listed the peer";
  ASSERT_TRUE(holds_tree_of(b, registers, last)) << "the register space's tree never came here whole";

  // It goes for good, and Dannan forgets it.
  const auto gone = a.id();
  a.stop();
  ASSERT_TRUE(cluster.dead_to(b, gone));
  wall.advance(24h * 31);
  ASSERT_TRUE(forgotten_at(b, gone)) << "never forgotten, so nothing is tested";
  b.restart();
  ASSERT_TRUE(forgotten_at(b, gone));
  registers = open_registers(b, "test/directory");
  ASSERT_TRUE(lists(b, registers, made.dot));
  expect_held(b, made, "at the restart");

  // Written and let go of since, so collected: the collector did run.
  const auto later = orphan(b, 91);
  ASSERT_TRUE(commit_refs(b, registers, "later", {later}));
  ASSERT_TRUE(commit_refs(b, registers, "later", {}));
  collect_for_sixty_days(b, wall, [&](const std::string& when) { expect_held(b, made, when); });
  EXPECT_FALSE(b.data().has(later));
  if (late) {
    EXPECT_EQ(open_tree(b, "test/own-state"), tree);
    expect_held(b, made, "at the tree space's late open");
  }
  b.stop();
}

INSTANTIATE_TEST_SUITE_P(NodeMaintenance, ANodeForgotten, testing::Values(TreeHere::opened_late, TreeHere::never_opened),
                         [](const testing::TestParamInfo<TreeHere>& here) {
                           return std::string(here.param == TreeHere::opened_late ? "ItsTreeSpaceOpenedLate" : "ItsTreeSpaceNeverOpenedHere");
                         });

// The gone node's last commits are brought here only after it is forgotten, by a third node that
// was away too. They raise its number past what its tree space claimed here: a number that moves
// now does not make the author a space's own.
TEST(NodeMaintenance, AForgottenNodesLastCommitsBroughtLateReleaseNothingItClaimedHere) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  auto& a = cluster.add("a", stepped_options(wall, 3));
  auto& b = cluster.add("b", stepped_options(wall, 3));
  auto& c = cluster.add("c", stepped_options(wall, 3));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto tree = open_tree(a, "test/own-state");
  auto registers = open_registers(a, "test/directory");
  ASSERT_EQ(open_registers(b, "test/directory"), registers);
  ASSERT_EQ(open_registers(c, "test/directory"), registers);
  both_author_as(cluster.ports().files(), a, {tree, registers}, a.id());

  const auto piece = orphan(a, 92);
  ASSERT_EQ(orphan(b, 92), piece);
  ASSERT_EQ(orphan(c, 92), piece);
  for (uint64_t n = 93; n < 97; ++n) ASSERT_TRUE(commit_piece(a, tree, "before", orphan(a, n)));
  const auto made = claim_in_tree(a, tree, piece);
  ASSERT_EQ(made.dot.author, a.id());
  const auto early = commit_refs(a, registers, "k", {});
  ASSERT_LT(early.sequence, made.dot.sequence) << "the number reaches the claim before the late commits do, so nothing is tested";
  ASSERT_TRUE(claimed_at(b, made)) << "the peer's claims never reached this node";
  ASSERT_TRUE(lists(b, registers, early));

  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b.id()));
  heads::Dot last;
  for (int n = 0; n < 8; ++n) last = commit_refs(a, registers, "k", {});
  ASSERT_EQ(last.author, a.id());
  ASSERT_GE(last.sequence, made.dot.sequence);
  ASSERT_TRUE(holds_tree_of(c, registers, last));
  const auto gone = a.id();
  a.stop();
  c.stop();
  wall.advance(24h * 31);
  b.start();
  ASSERT_TRUE(forgotten_at(b, gone)) << "never forgotten, so nothing is tested";
  registers = open_registers(b, "test/directory");

  c.start();
  ASSERT_TRUE(cluster.converged());
  ASSERT_EQ(open_registers(c, "test/directory"), registers);
  ASSERT_TRUE(lists(b, registers, last)) << "the late commits never came";
  ASSERT_TRUE(forgotten_at(b, gone)) << "known again, so nothing is tested";
  expect_held(b, made, "at the late commits");
  collect_for_sixty_days(b, wall, [&](const std::string& when) { expect_held(b, made, when); });
  b.stop();
  c.stop();
}

// It is this node that was away over thirty days: what it forgets at its start is a peer that is
// well and comes back.
TEST(NodeMaintenance, ANodeLongAwayReleasesNothingAPeerItForgotClaimedHere) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  auto& a = cluster.add("a", stepped_options(wall, 2));
  auto& b = cluster.add("b", stepped_options(wall, 2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto tree = open_tree(a, "test/own-state");
  auto registers = open_registers(a, "test/directory");
  ASSERT_EQ(open_registers(b, "test/directory"), registers);
  both_author_as(cluster.ports().files(), a, {tree, registers}, a.id());

  const auto piece = orphan(a, 98);
  ASSERT_EQ(orphan(b, 98), piece);
  const auto made = claim_in_tree(a, tree, piece);
  heads::Dot last;
  for (int n = 0; n < 8; ++n) last = commit_refs(a, registers, "k", {});
  ASSERT_EQ(last.author, a.id());
  ASSERT_GE(last.sequence, made.dot.sequence);
  ASSERT_TRUE(claimed_at(b, made)) << "the peer's claims never reached this node";
  ASSERT_TRUE(holds_tree_of(b, registers, last));

  b.stop();
  wall.advance(24h * 31);
  // Not reachable while this node starts.
  const auto peer = a.id();
  a.stop();
  b.start();
  ASSERT_TRUE(forgotten_at(b, peer)) << "never forgotten, so nothing is tested";
  registers = open_registers(b, "test/directory");
  ASSERT_TRUE(lists(b, registers, made.dot));
  collect_for_sixty_days(b, wall, [&](const std::string& when) { expect_held(b, made, when); });

  a.start();
  ASSERT_TRUE(cluster.converged());
  tree = open_tree(a, "test/own-state");
  ASSERT_EQ(open_registers(a, "test/directory"), registers);
  const auto next = commit_refs(a, registers, "k", {});
  EXPECT_NE(next.author, peer);
  ASSERT_TRUE(lists(b, registers, next));
  collect_for_sixty_days(b, wall, [&](const std::string& when) { expect_held(b, made, when + " with the peer back"); });
  expect_held(a, made, "at the peer itself");
  a.stop();
  b.stop();
}

// This node's id was changed while its keys and its store were kept, so its spaces still wrote
// under the id it had before: no node known has that id, and its registers name another node than
// their author.
TEST(NodeMaintenance, ANodeGivenANewIdReleasesNothingItClaimedUnderTheOldOne) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  auto& a = cluster.add("a", stepped_options(wall, 1));
  a.start();
  auto tree = open_tree(a, "test/own-state");
  auto registers = open_registers(a, "test/directory");
  const auto before = heads::NodeId::random();
  both_author_as(cluster.ports().files(), a, {tree, registers}, before);

  const auto made = claim_in_tree(a, tree, orphan(a, 99));
  ASSERT_EQ(made.dot.author, before);
  heads::Dot last;
  for (int n = 0; n < 8; ++n) last = commit_refs(a, registers, "k", {});
  ASSERT_EQ(last.author, before);
  ASSERT_GE(last.sequence, made.dot.sequence);

  a.restart();
  registers = open_registers(a, "test/directory");
  expect_held(a, made, "at the restart");
  collect_for_sixty_days(a, wall, [&](const std::string& when) { expect_held(a, made, when); });

  // It writes under an author of its own from here, and what it lets go of is collected.
  const auto later = orphan(a, 100);
  EXPECT_NE(commit_refs(a, registers, "later", {later}).author, before);
  ASSERT_TRUE(commit_refs(a, registers, "later", {}));
  collect_for_sixty_days(a, wall, [&](const std::string& when) { expect_held(a, made, when + " with an author of its own"); });
  EXPECT_FALSE(a.data().has(later));
  tree = open_tree(a, "test/own-state");
  expect_held(a, made, "at the tree space's late open");
  a.stop();
}

// A peer whose id was changed writes on under the id it had before, its registers naming the new
// one. A register it wrote under the old id still stands and names that id as a node's, so the
// commits made since prove nothing.
TEST(NodeMaintenance, APeerGivenANewIdReleasesNothingItClaimedHereUnderTheOldOne) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  auto& a = cluster.add("a", stepped_options(wall, 3));
  auto& b = cluster.add("b", stepped_options(wall, 3));
  // The same peer under its new id: it keeps the old one's author record.
  auto& renamed = cluster.add("renamed", stepped_options(wall, 3));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto tree = open_tree(a, "test/own-state");
  auto registers = open_registers(a, "test/directory");
  ASSERT_EQ(open_registers(b, "test/directory"), registers);
  ASSERT_EQ(open_registers(renamed, "test/directory"), registers);
  const auto old_id = a.id();
  both_author_as(cluster.ports().files(), a, {tree, registers}, old_id);

  const auto piece = orphan(a, 101);
  ASSERT_EQ(orphan(b, 101), piece);
  ASSERT_EQ(orphan(renamed, 101), piece);
  const auto made = claim_in_tree(a, tree, piece);
  heads::Dot last;
  for (int n = 0; n < 8; ++n) last = commit_refs(a, registers, "k", {});
  ASSERT_EQ(last.author, old_id);
  ASSERT_GE(last.sequence, made.dot.sequence);
  ASSERT_TRUE(claimed_at(b, made)) << "the peer's claims never reached this node";
  ASSERT_TRUE(holds_tree_of(renamed, registers, last));
  a.stop();
  ASSERT_TRUE(cluster.dead_to(b, old_id));
  ASSERT_TRUE(cluster.dead_to(renamed, old_id));

  // Its author loaded before the record is replaced, as any commit of its own or a read that ranks
  // two heads does: a running node's author is the one in memory, so the record is replaced with it
  // stopped, as the operator's copy would be (:1257 once failed on writing it under a running node).
  ASSERT_TRUE(commit_refs(renamed, registers, "here", {}));
  const auto renamed_key = renamed.node_local_key();
  const auto renamed_magic = renamed.dagda_node().spaces()->find(registers)->spec().magics.author;
  const auto renamed_id = renamed.id();
  renamed.stop();
  // The record as the old id left it, in the current form: its numbers reach the head's (with a
  // lower one, the guard rightly finds the files restored and takes another author).
  author_record_as(cluster.ports().files(), renamed.state(), renamed_key, registers, renamed_magic, old_id, last.sequence, {renamed_id});
  // The time passes with it stopped, and its peer has forgotten the old id before it starts, so nobody is left to
  // gossip a newer record of it: up to Dannan 0.15.0 that counted a dead node as heard of now (:1277 once failed so).
  // Dannan's Membership.GossipCountsANodeFromWhenItLastSpokeForItself forces that fault; this case is not about it.
  wall.advance(24h * 31);
  ASSERT_TRUE(forgotten_at(b, old_id)) << "a peer that still knows the old id could gossip it back";
  renamed.start();
  ASSERT_EQ(open_registers(renamed, "test/directory"), registers);
  ASSERT_TRUE(forgotten_at(renamed, old_id));
  ASSERT_TRUE(forgotten_at(b, old_id)) << "never forgotten, so nothing is tested";
  b.restart();
  ASSERT_TRUE(cluster.converged());
  registers = open_registers(b, "test/directory");
  const auto since = commit_refs(renamed, registers, "since", {});
  ASSERT_EQ(since.author, old_id);
  ASSERT_GT(since.sequence, last.sequence);
  ASSERT_TRUE(lists(b, registers, since));
  ASSERT_TRUE(forgotten_at(b, old_id)) << "known again, so nothing is tested";
  collect_for_sixty_days(b, wall, [&](const std::string& when) { expect_held(b, made, when); });
  b.stop();
  renamed.stop();
}

// What a live peer lets go of is still collected here: after a restart it takes one commit of the
// peer's own, seen as the head, to know its author for a space's.
TEST(NodeMaintenance, ALivePeersGarbageGoesOnceItWritesAgain) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  auto& a = cluster.add("a", stepped_options(wall, 2));
  auto& b = cluster.add("b", stepped_options(wall, 2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto registers = open_registers(a, "test/directory");
  ASSERT_EQ(open_registers(b, "test/directory"), registers);
  const auto garbage = orphan(a, 102);
  ASSERT_EQ(orphan(b, 102), garbage);
  const auto kept = orphan(a, 103);
  ASSERT_EQ(orphan(b, 103), kept);
  const auto first = commit_refs(a, registers, "k", {garbage});
  ASSERT_NE(first.author, a.id());
  ASSERT_TRUE(commit_refs(a, registers, "kept", {kept}));
  ASSERT_TRUE(test::wait_until([&] {
    const auto under = [&](const store::ObjectId& id) { return b.claims().claims(contract::RetentionClass::data, id).adds.contains(first.author); };
    return under(garbage) && under(kept);
  })) << "the peer's claims never reached this node";
  ASSERT_TRUE(commit_refs(a, registers, "k", {}));

  b.restart();
  ASSERT_TRUE(cluster.converged());
  registers = open_registers(b, "test/directory");
  const auto again = commit_refs(a, registers, "again", {});
  ASSERT_EQ(again.author, first.author);
  ASSERT_TRUE(lists(b, registers, again));
  const auto before = a.dagda_node().spaces()->find(registers)->usable_heads().front().previous;
  collect_for_sixty_days(b, wall, [&](const std::string& when) {
    EXPECT_FALSE(b.claims().retained(contract::RetentionClass::data, garbage))
        << when << ", the head before held: " << b.dagda_node().spaces()->find(registers)->replica().history_contains(before);
    EXPECT_TRUE(b.claims().retained(contract::RetentionClass::data, kept)) << when;
  });
  EXPECT_FALSE(b.data().has(garbage));
  EXPECT_TRUE(b.data().has(kept));
  a.stop();
  b.stop();
}

// As above, where the peer wrote twice while this node was down and the head came from a node that had cut its history
// to it: a whole body, which brings nothing before it, so the head is read here without the one before. The peer still
// has that one, and its garbage goes. A later-write-wins space, whose registers do not say which author wrote them, so
// only the head before can.
enum class Parent : uint8_t { given, forged, refused_once };
// The head this node was down with: the peer's last then, or the founding one, whose empty clock no other covers, so
// with the history between cut it is merged with the peer's, and the head to prove by is a merge.
enum class DownWith : uint8_t { the_last, the_founding };

void a_live_peers_garbage_where_the_head_before_its_own_was_missed(Parent parent, DownWith down_with = DownWith::the_last) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  auto options = stepped_options(wall, 3);
  options.store.write_copies = 2;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  auto& c = cluster.add("c", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto registers = open_registers(a, "test/directory", heads::ConcurrentRule::later_write_wins);
  ASSERT_EQ(open_registers(b, "test/directory", heads::ConcurrentRule::later_write_wins), registers);
  ASSERT_EQ(open_registers(c, "test/directory", heads::ConcurrentRule::later_write_wins), registers);
  const auto garbage = orphan(a, 104);
  const auto kept = orphan(a, 105);
  for (auto* node : {&b, &c}) {
    ASSERT_EQ(orphan(*node, 104), garbage);
    ASSERT_EQ(orphan(*node, 105), kept);
  }
  const auto b_id = b.id();
  const auto usable_at_b = [&] { return b.dagda_node().spaces()->find(registers)->usable_heads(); };
  if (down_with == DownWith::the_founding) {
    ASSERT_TRUE(test::wait_until([&] {
      const auto held = usable_at_b();
      return held.size() == 1 && held.front().generation == 2;
    }));
    // Neither offered to it nor answered it: the claims reach it and no head does.
    const auto& numbers = a.options().exchange.types;
    const std::set<dannan::net::MessageType> offers{numbers.put_history_entry, numbers.put_commit, numbers.accept_commit, numbers.notice};
    const std::set<dannan::net::MessageType> reads{numbers.get_heads, numbers.get_committed, numbers.get_current, numbers.get_identity};
    const auto refused = [] { return dannan::net::Handled::failed(503, "held_back", "no head reaches this node"); };
    b.interpose([=](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
      return offers.contains(type) ? std::optional(refused()) : std::nullopt;
    });
    for (auto* node : {&a, &c})
      node->interpose(
          [=](dannan::net::MessageType type, const dannan::membership::NodeRecord& peer, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
            return peer.id == b_id && reads.contains(type) ? std::optional(refused()) : std::nullopt;
          });
  }
  const auto first = commit_refs(a, registers, "k", {garbage});
  ASSERT_NE(first.author, a.id());
  const auto second = commit_refs(a, registers, "kept", {kept});
  ASSERT_TRUE(second);
  ASSERT_TRUE(test::wait_until([&] {
    const auto under = [&](const store::ObjectId& id) { return b.claims().claims(contract::RetentionClass::data, id).adds.contains(first.author); };
    return under(garbage) && under(kept);
  })) << "the peer's claims never reached this node";
  // The claims come before the head, so which head it goes down with is waited for too.
  if (down_with == DownWith::the_last) {
    ASSERT_TRUE(lists(b, registers, second));
  } else {
    ASSERT_EQ(usable_at_b().size(), 1u);
    ASSERT_EQ(usable_at_b().front().generation, 2u) << "a head reached it";
  }

  b.stop();
  for (auto* node : {&a, &b, &c}) node->interpose({});
  ASSERT_TRUE(cluster.dead_to(a, b_id));
  ASSERT_TRUE(cluster.dead_to(c, b_id));
  ASSERT_TRUE(commit_refs(a, registers, "k", {}));
  const auto again = commit_refs(a, registers, "again", {});
  ASSERT_EQ(again.author, first.author);
  const auto heads = a.dagda_node().spaces()->find(registers)->usable_heads();
  ASSERT_EQ(heads.size(), 1u);
  const auto holds_parent = [&](ClusterNode& node) { return node.dagda_node().spaces()->find(registers)->replica().history_contains(heads.front().previous); };
  ASSERT_TRUE(lists(c, registers, again));
  ASSERT_TRUE(test::wait_until([&] {
    c.dagda_node().spaces()->exchange(registers)->truncate_history(1, std::numeric_limits<uint64_t>::max());
    return !holds_parent(c);
  })) << "the history was never cut";

  // The head is had from the node that cut its history alone; then the peer that has the one before it is back.
  const auto a_id = a.id();
  a.stop();
  ASSERT_TRUE(cluster.dead_to(c, a_id));
  b.start();
  ASSERT_TRUE(cluster.converged());
  ASSERT_EQ(open_registers(b, "test/directory", heads::ConcurrentRule::later_write_wins), registers);
  ASSERT_TRUE(lists(b, registers, again));
  ASSERT_FALSE(holds_parent(b)) << "the head before came with the head, so nothing is tested";
  a.start();
  ASSERT_TRUE(cluster.converged());
  ASSERT_EQ(open_registers(a, "test/directory", heads::ConcurrentRule::later_write_wins), registers);
  ASSERT_TRUE(holds_parent(a)) << "no node has the head before, so nothing can bring it";
  ASSERT_FALSE(holds_parent(b));
  ASSERT_TRUE(b.claims().retained(contract::RetentionClass::data, garbage)) << "collected before any pass, so nothing is tested";
  if (down_with == DownWith::the_founding) {
    const auto view = b.dagda_node().spaces()->find(registers)->current();
    ASSERT_TRUE(view);
    ASSERT_FALSE(b.dagda_node().spaces()->find(registers)->fields(*view).merge_parents.empty()) << "no merge, so nothing is tested";
  }
  const auto record_ask = a.options().exchange.types.get_history_record;
  if (parent == Parent::forged)
    // The record asked for under its own hash, one field of it changed: read unchecked, it would prove the author.
    a.interpose([&, replica = &a.dagda_node().spaces()->find(registers)->replica(), reply = a.options().exchange.types.history_entry_reply](
                    dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
      if (type != record_ask) return std::nullopt;
      auto entry = replica->full_history_record(heads.front().previous);
      if (!entry) return std::nullopt;
      entry->previous.bytes[0] ^= 1;
      return dannan::net::Handled::processed(dannan::net::Message{reply, heads::encode_history_entry(*entry), {}});
    });
  if (parent == Parent::forged) {
    collect_for_sixty_days(b, wall, [&](const std::string& when) {
      EXPECT_TRUE(b.claims().retained(contract::RetentionClass::data, garbage)) << when;
      EXPECT_TRUE(b.claims().retained(contract::RetentionClass::data, kept)) << when;
    });
    EXPECT_GT(a.calls_of(record_ask), 0U) << "never asked, so nothing is tested";
    a.interpose({});
    a.stop();
    b.stop();
    c.stop();
    return;
  }
  // The first ask for that record fails, as one to a peer just stopping does, and nothing commits after it.
  std::atomic_size_t refusals{0};
  if (parent == Parent::refused_once)
    a.interpose([&](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
      if (type != record_ask || refusals.fetch_add(1) != 0) return std::nullopt;
      return dannan::net::Handled::failed(503, "stopping", "refused once");
    });
  collect_for_sixty_days(b, wall, [&](const std::string& when) {
    EXPECT_FALSE(b.claims().retained(contract::RetentionClass::data, garbage)) << when << ", the head before held: " << holds_parent(b);
    EXPECT_TRUE(b.claims().retained(contract::RetentionClass::data, kept)) << when;
  });
  if (parent == Parent::refused_once) {
    EXPECT_GT(refusals.load(), 0u) << "never asked, so nothing is tested";
  }
  a.interpose({});
  EXPECT_FALSE(b.data().has(garbage));
  EXPECT_TRUE(b.data().has(kept));
  a.stop();
  b.stop();
  c.stop();
}

TEST(NodeMaintenance, ALivePeersGarbageGoesWhereTheHeadBeforeItsOwnWasMissed) { a_live_peers_garbage_where_the_head_before_its_own_was_missed(Parent::given); }

TEST(NodeMaintenance, ALivePeersGarbageGoesWhereTheHeadIsAMergeOverTheOneMissed) {
  a_live_peers_garbage_where_the_head_before_its_own_was_missed(Parent::given, DownWith::the_founding);
}

TEST(NodeMaintenance, ALivePeersGarbageGoesWhereTheFirstAskForTheHeadBeforeFailed) {
  a_live_peers_garbage_where_the_head_before_its_own_was_missed(Parent::refused_once);
}

TEST(NodeMaintenance, AHeadThatIsNotTheOneAskedForProvesNoPeersAuthor) { a_live_peers_garbage_where_the_head_before_its_own_was_missed(Parent::forged); }

// A merge joins `joined` commits, the peer's own word on its author the last of them: with the merge, the commit
// `joined + 1` of the walk. Past the walk's bound it proves nothing, so the peer's garbage stays, and Status names the
// space; the bound itself is still within. No live path joins so many at once: the merge is written here by hand.
void a_peers_author_behind_a_merge_of(size_t joined, bool reached) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  auto& a = cluster.add("a", stepped_options(wall, 2));
  auto& b = cluster.add("b", stepped_options(wall, 2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto registers = open_registers(a, "test/directory", heads::ConcurrentRule::later_write_wins);
  ASSERT_EQ(open_registers(b, "test/directory", heads::ConcurrentRule::later_write_wins), registers);
  const auto garbage = orphan(a, 104);
  const auto kept = orphan(a, 105);
  ASSERT_EQ(orphan(b, 104), garbage);
  ASSERT_EQ(orphan(b, 105), kept);
  auto& space = *b.dagda_node().spaces()->find(registers);

  // This node's own commits, whose clocks list no other author: the walk goes through them and learns nothing.
  std::vector<heads::Hash256> parents;
  heads::Dot own;
  while (parents.size() + 1 < joined) {
    own = commit_refs(b, registers, "mine", {});
    const auto heads = space.replica().usable_heads();
    ASSERT_EQ(heads.size(), 1u);
    parents.push_back(heads.front().hash);
  }
  ASSERT_TRUE(lists(a, registers, own));
  const auto first = commit_refs(a, registers, "k", {garbage});
  ASSERT_NE(first.author, a.id());
  ASSERT_TRUE(commit_refs(a, registers, "kept", {kept}));
  const auto last = commit_refs(a, registers, "k", {});
  ASSERT_EQ(last.author, first.author);
  ASSERT_TRUE(lists(b, registers, last));
  ASSERT_TRUE(test::wait_until([&] {
    const auto under = [&](const store::ObjectId& id) { return b.claims().claims(contract::RetentionClass::data, id).adds.contains(first.author); };
    return under(garbage) && under(kept);
  })) << "the peer's claims never reached this node";

  const auto told = space.replica().usable_heads();
  ASSERT_EQ(told.size(), 1u);
  parents.push_back(told.front().hash);
  ASSERT_EQ(std::set(parents.begin(), parents.end()).size(), joined);
  auto merged = heads::RegisterMap::head_of(space.spec().codec->decode_full(told.front().payload));
  const auto dot = space.replica().reserve_mutation_dot(b.id(), merged.clock);
  merged.clock[dot.author] = dot.sequence;
  merged.merge_parents.assign(parents.begin() + 1, parents.end());
  const auto merge =
      test::make_record(told.front().generation + 1, parents.front(), space.spec().codec->encode_full(std::make_shared<const heads::RegisterHead>(merged)));
  ASSERT_TRUE(space.replica().store_commit(merge));
  ASSERT_TRUE(space.replica().accept_commit({merge.generation, merge.hash, 1, {b.id()}}));
  ASSERT_TRUE(lists(b, registers, dot));
  const auto standing = space.replica().usable_heads();
  ASSERT_EQ(standing.size(), 1u);
  ASSERT_EQ(standing.front().hash, merge.hash) << "the merge is not the head, so nothing is tested";

  collect_for_sixty_days(b, wall, [&](const std::string& when) {
    EXPECT_EQ(b.claims().retained(contract::RetentionClass::data, garbage), !reached) << when;
    EXPECT_TRUE(b.claims().retained(contract::RetentionClass::data, kept)) << when;
    EXPECT_EQ(text(b, "dagda.gc.merges_past_bound"), reached ? "" : "test/directory") << when;
  });
  EXPECT_EQ(b.data().has(garbage), !reached);
  EXPECT_TRUE(b.data().has(kept));
  if (!reached) {
    // The peer's next commit is a head, which gives its author again: the garbage goes and the space is named no more.
    const auto again = commit_refs(a, registers, "again", {});
    ASSERT_TRUE(lists(b, registers, again));
    collect_for_sixty_days(b, wall, [&](const std::string& when) {
      EXPECT_FALSE(b.claims().retained(contract::RetentionClass::data, garbage)) << when;
      EXPECT_EQ(text(b, "dagda.gc.merges_past_bound"), "") << when;
    });
    EXPECT_TRUE(b.data().has(kept));
  }
  a.stop();
  b.stop();
}

TEST(NodeMaintenance, APeersAuthorAtTheMergeBoundIsProven) { a_peers_author_behind_a_merge_of(31, true); }

TEST(NodeMaintenance, APeersAuthorPastTheMergeBoundIsNotProvenAndStatusNamesTheSpace) { a_peers_author_behind_a_merge_of(32, false); }

// A peer's author known here for a space's stays known after a restart, though another node commits last and the peer
// never writes again: what the peer let go of before is still collected. A later-write-wins space, as above.
TEST(NodeMaintenance, AQuietPeersGarbageGoesAfterARestartHere) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  auto& a = cluster.add("a", stepped_options(wall, 2));
  auto& b = cluster.add("b", stepped_options(wall, 2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto registers = open_registers(a, "test/directory", heads::ConcurrentRule::later_write_wins);
  ASSERT_EQ(open_registers(b, "test/directory", heads::ConcurrentRule::later_write_wins), registers);
  const auto early = orphan(a, 106);
  ASSERT_EQ(orphan(b, 106), early);
  const auto garbage = orphan(a, 107);
  ASSERT_EQ(orphan(b, 107), garbage);
  const auto kept = orphan(a, 108);
  ASSERT_EQ(orphan(b, 108), kept);
  // Each read at b before the next is made, so b holds every head and the one before it.
  const auto commit_seen = [&](const std::string& key, const std::vector<store::ObjectId>& ids) {
    const auto dot = commit_refs(a, registers, key, ids);
    EXPECT_TRUE(lists(b, registers, dot)) << key;
    return dot;
  };
  const auto first = commit_seen("early", {early});
  ASSERT_NE(first.author, a.id());
  commit_seen("k", {garbage});
  commit_seen("kept", {kept});
  ASSERT_TRUE(test::wait_until([&] {
    const auto under = [&](const store::ObjectId& id) { return b.claims().claims(contract::RetentionClass::data, id).adds.contains(first.author); };
    return under(early) && under(garbage) && under(kept);
  })) << "the peer's claims never reached this node";
  commit_seen("early", {});
  const auto retained = [&](const store::ObjectId& id) { return b.claims().retained(contract::RetentionClass::data, id); };
  for (int pass = 0; pass < 2; ++pass) {
    const auto report = b.run_maintenance_once();
    ASSERT_TRUE(report.gc) << report.gc_skipped;
  }
  ASSERT_FALSE(retained(early)) << "the peer's author was never known here, so nothing is tested";

  // The peer's last commit, then one of this node's above it. No pass runs between them and the restart.
  commit_seen("k", {});
  const auto mine = commit_refs(b, registers, "mine", {});
  ASSERT_NE(mine.author, first.author);
  ASSERT_TRUE(retained(garbage)) << "collected before the restart, so nothing is tested";

  b.restart();
  ASSERT_TRUE(cluster.converged());
  registers = open_registers(b, "test/directory", heads::ConcurrentRule::later_write_wins);
  ASSERT_TRUE(lists(b, registers, mine));
  collect_for_sixty_days(b, wall, [&](const std::string& when) {
    EXPECT_FALSE(retained(garbage)) << when;
    EXPECT_TRUE(retained(kept)) << when;
  });
  EXPECT_FALSE(b.data().has(garbage));
  EXPECT_TRUE(b.data().has(kept));
  a.stop();
  b.stop();
}

// In a keep-both space a register says which author wrote it and at which node, so a peer whose commit this node never
// read as the head is known for a space's by what it has standing: its garbage goes though it never writes again.
TEST(NodeMaintenance, AQuietPeersGarbageGoesByTheRegistersItHasStanding) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  auto& a = cluster.add("a", stepped_options(wall, 2));
  auto& b = cluster.add("b", stepped_options(wall, 2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto registers = open_registers(a, "test/directory");
  ASSERT_EQ(open_registers(b, "test/directory"), registers);
  const auto garbage = orphan(a, 109);
  ASSERT_EQ(orphan(b, 109), garbage);
  const auto kept = orphan(a, 110);
  ASSERT_EQ(orphan(b, 110), kept);
  const auto first = commit_refs(a, registers, "k", {garbage});
  ASSERT_NE(first.author, a.id());
  ASSERT_TRUE(commit_refs(a, registers, "kept", {kept}));
  ASSERT_TRUE(test::wait_until([&] {
    const auto under = [&](const store::ObjectId& id) { return b.claims().claims(contract::RetentionClass::data, id).adds.contains(first.author); };
    return under(garbage) && under(kept);
  })) << "the peer's claims never reached this node";
  const auto last = commit_refs(a, registers, "k", {});
  ASSERT_TRUE(lists(b, registers, last));
  // Two of this node's above the peer's, so neither the head nor the one before it is the peer's when a pass first runs.
  ASSERT_TRUE(commit_refs(b, registers, "mine", {}));
  const auto mine = commit_refs(b, registers, "mine", {});
  ASSERT_NE(mine.author, first.author);
  const auto retained = [&](const store::ObjectId& id) { return b.claims().retained(contract::RetentionClass::data, id); };
  ASSERT_TRUE(retained(garbage)) << "collected before any pass, so nothing is tested";
  collect_for_sixty_days(b, wall, [&](const std::string& when) {
    EXPECT_FALSE(retained(garbage)) << when;
    EXPECT_TRUE(retained(kept)) << when;
  });
  EXPECT_FALSE(b.data().has(garbage));
  EXPECT_TRUE(b.data().has(kept));
  a.stop();
  b.stop();
}

// Two register spaces on one node, the second far past the first in number. What the first holds
// stays, and so does the claim of a commit of its own still in flight, whoever wrote both.
void what_each_register_space_claimed_stays(Authors authors) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  ClusterNodeOptions options;
  options.wall = &wall;
  options.garbage_grace = 1min;
  auto& a = cluster.add("a", options);
  a.start();
  auto one = open_registers(a, "test/one");
  auto two = open_registers(a, "test/two");
  if (authors == Authors::shared) {
    const auto key = a.node_local_key();
    for (const auto& space : {one, two}) author_as_0_5_0(cluster.ports().files(), a, key, space, a.dagda_node().spaces()->find(space)->spec().magics.author);
  }
  const auto held = orphan(a, 70);
  const auto in_flight = orphan(a, 71);
  const auto superseded = orphan(a, 72);
  ASSERT_TRUE(commit_refs(a, two, "k", {superseded}));
  for (int n = 0; n < 8; ++n) ASSERT_TRUE(commit_refs(a, two, "k", {}));
  ASSERT_TRUE(commit_refs(a, one, "k", {held}));
  auto* opened = a.dagda_node().spaces()->find(one);
  ASSERT_NE(opened, nullptr);
  const auto view = opened->current();
  ASSERT_TRUE(view);
  const auto dot = opened->replica().reserve_mutation_dot(a.id(), opened->fields(*view).clock);
  a.claims().retain(contract::RetentionClass::data, in_flight, {dot.author, dot.sequence});
  if (authors == Authors::shared) {
    ASSERT_EQ(dot.author, a.id());
    a.stop();
    a.start();
    one = open_registers(a, "test/one");
    two = open_registers(a, "test/two");
  }

  for (int pass = 0; pass < 2; ++pass) {
    const auto report = a.run_maintenance_once();
    ASSERT_TRUE(report.gc) << report.gc_skipped;
  }
  for (int pass = 0; pass < 3; ++pass) {
    wall.advance(24h * 20);
    (void)a.run_maintenance_once();
  }
  for (const auto& id : {held, in_flight}) {
    EXPECT_TRUE(a.claims().retained(contract::RetentionClass::data, id));
    EXPECT_TRUE(a.data().has(id));
  }
  if (authors == Authors::own) {
    EXPECT_FALSE(a.data().has(superseded));
  }
  a.stop();
}

TEST(NodeMaintenance, EachRegisterSpaceReleasesOnlyWhatItClaimed) { what_each_register_space_claimed_stays(Authors::own); }

TEST(NodeMaintenance, EachRegisterSpaceReleasesOnlyWhatItClaimedUnderTheSameAuthor) { what_each_register_space_claimed_stays(Authors::shared); }

// A node the cluster no longer knows may still have claims here under its id, so an id once known
// stays withheld; and one met since moves the release head, whose last answer did not withhold it.
TEST(NodeMaintenance, TheRegisterSpacesWithholdEveryNodeEverKnown) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  (void)open_registers(a, "test/directory");
  const auto first = dannan::identity::NodeId::random();
  const auto second = dannan::identity::NodeId::random();
  std::vector<dannan::identity::NodeId> known{first};
  heads::RegisterReachability provider(a.dagda_node().register_spaces(), a.dagda_node().spaces(), [&] { return known; });
  const auto withheld = [&](const contract::Hash256& head, const dannan::identity::NodeId& node) {
    const auto clock = provider.release(head).clock;
    const auto found = clock.find(node);
    return found != clock.end() && found->second == 0;
  };
  const auto before = provider.release_head();
  ASSERT_TRUE(before);
  EXPECT_TRUE(withheld(*before, first));
  known.clear();
  EXPECT_EQ(provider.release_head(), before);
  known = {second};
  const auto after = provider.release_head();
  ASSERT_TRUE(after);
  EXPECT_NE(after, before);
  EXPECT_TRUE(withheld(*after, first));
  EXPECT_TRUE(withheld(*after, second));
  a.stop();
}

// A node that opens a keep-both space long after a peer's last commit knows the peer's author by the register it has
// standing, and an id once known for a node's withholds that author after a restart too, whatever the register says.
TEST(NodeMaintenance, ANewcomerKnowsAQuietPeersAuthorUntilItIsKnownForANodes) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  auto& late = cluster.add("late");
  a.start();
  b.start();
  ASSERT_TRUE(test::wait_until([&] { return a.context().nodes().active().size() >= 2 && b.context().nodes().active().size() >= 2; }));
  const auto registers = open_registers(a, "test/directory");
  ASSERT_EQ(open_registers(b, "test/directory"), registers);
  const auto quiet = commit_refs(a, registers, "k", {});
  ASSERT_TRUE(quiet);
  ASSERT_NE(quiet.author, a.id());
  ASSERT_TRUE(lists(b, registers, quiet));
  ASSERT_TRUE(commit_refs(b, registers, "mine", {}));
  const auto last = commit_refs(b, registers, "mine", {});
  ASSERT_TRUE(last);

  late.start();
  ASSERT_TRUE(cluster.converged());
  ASSERT_EQ(open_registers(late, "test/directory"), registers);
  ASSERT_TRUE(lists(late, registers, last));
  // What a provider with nothing in memory, as after a restart, releases the author up to.
  const auto released = [&](std::vector<dannan::identity::NodeId> known) {
    heads::RegisterReachability provider(late.dagda_node().register_spaces(), late.dagda_node().spaces(), [known] { return known; });
    (void)provider.inventory({});
    const auto head = provider.release_head();
    return head ? provider.release(*head).clock.at(quiet.author) : 0;
  };
  // And what the listing says the space covers: the author is the space's own only until it is known for a node's.
  const auto covered = [&](std::vector<dannan::identity::NodeId> known) {
    heads::RegisterReachability provider(late.dagda_node().register_spaces(), late.dagda_node().spaces(), [known] { return known; });
    (void)provider.inventory({});
    const auto head = provider.release_head();
    return head ? provider.release(*head).spaces : contract::Coverage{};
  };
  const auto own = covered({});
  ASSERT_EQ(own.size(), 1U);
  ASSERT_TRUE(own.contains(registers));
  EXPECT_TRUE(own.at(registers).says);
  EXPECT_EQ(own.at(registers).commits.at(quiet.author), quiet.sequence);
  EXPECT_TRUE(own.at(registers).own.contains(quiet.author));
  EXPECT_EQ(released({}), quiet.sequence);
  EXPECT_EQ(released({quiet.author}), 0U);
  const auto withheld = covered({});
  EXPECT_EQ(withheld.at(registers).commits.at(quiet.author), quiet.sequence) << "withheld from the clock, and seen all the same";
  EXPECT_FALSE(withheld.at(registers).own.contains(quiet.author));
  EXPECT_EQ(released({}), 0U) << "forgotten at the restart";
  late.stop();
  b.stop();
  a.stop();
}

// An owner's clock that lists nodes' own ids, as an owner that names its writes by node does. A
// register space's commit still on its way claimed under such an id, this node's or a peer's
// that 0.5.0 still runs on: the owner has not seen it, so its clock does not release it. What the
// owner alone claimed, under an id that is no node's, goes as ever.
TEST(NodeMaintenance, AnOwnersClockReleasesNothingClaimedUnderANodesIdBesideARegisterSpace) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  ClusterNodeOptions options;
  options.wall = &wall;
  options.garbage_grace = 1min;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)open_registers(a, "test/directory");
  const auto owners = dannan::identity::NodeId::random();
  const auto here = orphan(a, 80);
  const auto there = orphan(a, 81);
  const auto owned = orphan(a, 82);
  a.claims().retain(contract::RetentionClass::data, here, {a.id(), 5});
  a.claims().retain(contract::RetentionClass::data, there, {b.id(), 5});
  a.claims().retain(contract::RetentionClass::data, owned, {owners, 5});
  test::TestProvider owner;
  refer_to_nothing(owner);
  owner.heads.begin()->second.clock = {{a.id(), 100}, {b.id(), 100}, {owners, 100}};
  a.dagda_node().register_reachability(domain::domain_v1, owner);

  for (int pass = 0; pass < 2; ++pass) {
    const auto report = a.run_maintenance_once();
    ASSERT_TRUE(report.gc) << report.gc_skipped;
  }
  for (int pass = 0; pass < 3; ++pass) {
    wall.advance(24h * 20);
    (void)a.run_maintenance_once();
  }
  EXPECT_TRUE(a.claims().retained(contract::RetentionClass::data, here));
  EXPECT_TRUE(a.claims().retained(contract::RetentionClass::data, there));
  EXPECT_TRUE(a.data().has(here));
  EXPECT_TRUE(a.data().has(there));
  EXPECT_FALSE(a.data().has(owned));
  a.dagda_node().unregister_reachability(domain::domain_v1);
  b.stop();
  a.stop();
}

// A host that keeps its own heads and runs with Dagda's off, its claims under the node's id as
// 0.5.0 took them, its store opened again. Nothing it names goes, nor anything claimed past what
// its head has seen, in either class; what it let go of is collected as before.
TEST(NodeMaintenance, WithHeadsOffNothingItsOwnerClaimedUnderTheNodesIdIsLost) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  ClusterNodeOptions options;
  options.wall = &wall;
  options.garbage_grace = 1min;
  options.heads = false;
  auto& a = cluster.add("a", options);
  a.start();
  const auto named = orphan(a, 90);
  const auto ahead = orphan(a, 91);
  const auto let_go = orphan(a, 92);
  a.claims().retain(contract::RetentionClass::data, let_go, {a.id(), 4});
  a.claims().retain(contract::RetentionClass::data, named, {a.id(), 5});
  a.claims().retain(contract::RetentionClass::data, ahead, {a.id(), 9});
  const auto control = [&](uint64_t n, uint64_t sequence) {
    const auto bytes = test::numbered(n);
    const auto id = store::object_id(bytes);
    EXPECT_TRUE(a.control().put(id, bytes));
    a.claims().retain(contract::RetentionClass::control, id, {a.id(), sequence});
    return id;
  };
  const auto named_control = control(93, 5);
  const auto ahead_control = control(94, 9);
  a.stop();
  a.start();

  test::TestProvider owner;
  refer_to_nothing(owner);
  owner.answer.data = {named};
  owner.answer.control = {named_control};
  auto& release = owner.heads.begin()->second;
  release.data = {named};
  release.control = {named_control};
  release.clock = {{a.id(), 6}};
  owner.epoch = contract::ControlEpoch{1, {}};
  a.dagda_node().register_reachability(domain::domain_v1, owner);
  for (int pass = 0; pass < 2; ++pass) {
    const auto report = a.run_maintenance_once();
    ASSERT_TRUE(report.gc) << report.gc_skipped;
  }
  for (uint64_t epoch = 2; epoch < 6; ++epoch) {
    wall.advance(24h * 20);
    owner.epoch = contract::ControlEpoch{epoch, {}};
    (void)a.run_maintenance_once();
  }
  for (const auto& id : {named, ahead}) {
    EXPECT_TRUE(a.claims().retained(contract::RetentionClass::data, id));
    EXPECT_TRUE(a.data().has(id));
  }
  for (const auto& id : {named_control, ahead_control}) {
    EXPECT_TRUE(a.claims().retained(contract::RetentionClass::control, id));
    EXPECT_TRUE(a.control().has(id));
  }
  EXPECT_FALSE(a.data().has(let_go));
  a.dagda_node().unregister_reachability(domain::domain_v1);
  a.stop();
}

// With an owner registered, what the owner names and what a register names are both kept, an
// orphan goes as it always has, and the nodes of the register space's tree stay, with their
// claims.
TEST(NodeMaintenance, AnOwnerAndTheRegisterSpacesAreBothKept) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  ClusterNodeOptions options;
  options.wall = &wall;
  options.garbage_grace = 1min;
  auto& a = cluster.add("a", options);
  a.start();
  const auto owned = orphan(a, 50);
  const auto named = orphan(a, 51);
  const auto loose = orphan(a, 52);
  test::TestProvider owner;
  refer_to_nothing(owner);
  owner.answer.data = {owned};
  owner.heads.begin()->second.data = {owned};
  owner.epoch = contract::ControlEpoch{1, {}};
  const auto space = open_registers(a, "test/gc-with-owner");
  ASSERT_TRUE(commit_refs(a, space, "k", {named}));
  a.dagda_node().register_reachability(domain::domain_v1, owner);

  auto* opened = a.dagda_node().spaces()->find(space);
  ASSERT_NE(opened, nullptr);
  const auto view = opened->current();
  ASSERT_TRUE(view);
  std::vector<store::ObjectId> nodes;
  opened->spec().tree->collect_nodes(*opened->fields(*view).root, *opened->reader(), nodes);
  ASSERT_FALSE(nodes.empty());

  for (int pass = 0; pass < 2; ++pass) {
    const auto report = a.run_maintenance_once();
    ASSERT_TRUE(report.gc) << report.gc_skipped;
  }
  wall.advance(10min);
  (void)a.run_maintenance_once();
  owner.epoch = contract::ControlEpoch{2, {}};
  wall.advance(10min);
  (void)a.run_maintenance_once();
  (void)a.run_maintenance_once();
  EXPECT_TRUE(a.data().has(owned));
  EXPECT_TRUE(a.data().has(named));
  EXPECT_FALSE(a.data().has(loose));
  EXPECT_TRUE(a.claims().retained(contract::RetentionClass::data, named));
  for (const auto& node : nodes) {
    EXPECT_TRUE(a.control().has(node));
    EXPECT_TRUE(a.claims().retained(contract::RetentionClass::control, node));
  }
  EXPECT_GT(owner.inventories, 0);
  a.dagda_node().unregister_reachability(domain::domain_v1);
  a.stop();
}

// With maintenance on, the node's own thread runs GC and repair passes with
// nothing driving them, publishes their figures, frees what the domain's
// wait allows, and stops before anything it reaches.
TEST(NodeMaintenance, TheNodesThreadRunsThePassesOnItsOwn) {
  test::TestProvider owner;
  refer_to_nothing(owner);
  Cluster cluster;
  ClusterNodeOptions options;
  options.maintenance.automatic = true;
  options.maintenance.interval = 20ms;
  options.maintenance.gc_interval = 40ms;
  options.maintenance.collector.retry_window = 0ms;
  options.garbage_grace = 0ms;
  auto& a = cluster.add("a", options);
  a.start();
  auto bytes = test::numbered(20);
  const auto id = store::object_id(bytes);
  ASSERT_TRUE(a.data().put(id, bytes));
  a.dagda_node().register_reachability(domain::domain_v1, owner);
  EXPECT_TRUE(test::wait_until([&] { return !a.data().has(id); }, 30s)) << text(a, "dagda.gc.state") << " " << text(a, "dagda.gc.data_gate");
  // One pass to build the inventory, one to use it; its figures land as the
  // pass that removed the object ends.
  EXPECT_TRUE(test::wait_until([&] { return figure(a, "dagda.gc.reclaimed_bytes") > 0; }));
  EXPECT_GE(figure(a, "dagda.gc.passes"), 2u);
  EXPECT_GE(figure(a, "dagda.gc.inventories"), 1u);
  EXPECT_TRUE(test::wait_until([&] {
    const auto gates = a.repair().gates();
    return gates.ran + gates.share + gates.quiescent + gates.credit >= 3;
  }));
  // Unregistered, the provider is no longer read: the thread's pass in
  // progress is waited for.
  a.dagda_node().unregister_reachability(domain::domain_v1);
  const auto asked = owner.inventories + owner.releases;
  const auto passes = figure(a, "dagda.gc.passes");
  EXPECT_TRUE(test::wait_until([&] { return figure(a, "dagda.gc.passes") >= passes + 2; }));
  EXPECT_EQ(owner.inventories + owner.releases, asked);
  a.stop();
}

// A provider registered once the node runs is read at once, not when the collector's
// rest ends: the loop's first pass found no provider, which rests the collector as a
// settled sweep does. Until it is read nothing is referenced, so repair has nothing to
// work towards (seen as five minutes on the harness's repair workload, 2026-11-16).
TEST(NodeMaintenance, AProviderRegisteredLaterIsReadWhileTheCollectorRests) {
  test::TestProvider owner;
  refer_to_nothing(owner);
  Cluster cluster;
  ClusterNodeOptions options;
  options.maintenance.automatic = true;
  options.maintenance.interval = 20ms;
  options.maintenance.gc_interval = 1h;
  auto& a = cluster.add("a", options);
  a.start();
  // The loop has passed with no provider.
  ASSERT_TRUE(test::wait_until([&] { return figure(a, "dagda.gc.passes") >= 1; }));
  a.dagda_node().register_reachability(domain::domain_v1, owner);
  EXPECT_TRUE(test::wait_until([&] { return a.ledger().inventory() != nullptr; }, 10s));
  a.dagda_node().unregister_reachability(domain::domain_v1);
  a.stop();
}

// An owner that commits before every look at it and whose walk is slow. It moves the stepped time
// itself, a pass's worth a look, so the node's loop runs its passes back to back.
class RestlessOwner final : public contract::ReachabilityProvider {
 public:
  static constexpr auto look = 50ms;
  static constexpr auto walk = 1s;

  explicit RestlessOwner(dannan::test::SteppedTime& time) : _time(time) {}

  uint64_t generation() override {
    _time.advance(look);
    return ++_generation;
  }
  uint64_t known_generation() override { return _generation; }
  contract::Reachability inventory(const std::function<void()>&) override {
    _time.advance(walk);
    ++walks;
    contract::Reachability out;
    out.complete = true;
    out.generation = _generation;
    return out;
  }
  // Asked only by a collector's pass that has its turn.
  std::optional<contract::Hash256> release_head() override {
    ++collector_turns;
    return std::nullopt;
  }
  contract::Reachability release(const contract::Hash256&) override { throw std::runtime_error("no head"); }
  std::optional<contract::ControlEpoch> control_epoch() override { return std::nullopt; }
  bool within_control_epoch(uint64_t, const std::function<void()>&) override { return false; }
  void collect_garbage(const contract::GarbageCollection&) override {}

  std::atomic<uint64_t> walks{0};
  std::atomic<uint64_t> collector_turns{0};

 private:
  dannan::test::SteppedTime& _time;
  std::atomic<uint64_t> _generation{0};
};

// Beside a user who never stops, with a commit before every pass and an inventory that takes a
// second to build, every group of background work still gets its turns, and the builds leave the
// user at least half of the time (the maintainer, 2026-12-25).
TEST(NodeMaintenance, ACommitBeforeEveryPassStarvesNoGroupBesideAUser) {
  constexpr uint64_t wanted = 4;
  dannan::test::SteppedTime time;
  RestlessOwner owner(time);
  std::atomic<uint64_t> local_turns{0};
  Cluster cluster;
  ClusterNodeOptions options;
  options.maintenance.automatic = true;
  options.maintenance.time = &time;
  options.maintenance.interval = RestlessOwner::look;
  options.maintenance.gc_interval = RestlessOwner::look;
  options.maintenance.stage = [&local_turns](std::string_view stage) {
    if (stage == "retention-compact") ++local_turns;
  };
  options.repair.foreground_quiet = 24h;
  auto& a = cluster.add("a", options);
  a.start();
  // The loop's first pass finds no owner, and ends with nothing moving the time.
  ASSERT_TRUE(test::wait_until([&] { return local_turns >= 1; }));
  a.dagda_node().activity().note(dannan::sched::FrameType::foreground, 64 * 1024);
  // The loop has passed with no owner to move the time, so it rests at a time that stands still. The registration
  // waits for that pass to end, and the time moved once then makes the next one due; the owner does the rest.
  ASSERT_TRUE(test::wait_until([&] { return figure(a, "dagda.gc.passes") >= 1; }));
  a.dagda_node().register_reachability(domain::domain_v1, owner);
  const auto begun = time.now();
  const uint64_t repair_before = a.repair().gates().ran;
  const uint64_t local_before = local_turns;
  time.advance(RestlessOwner::look);
  const auto repair_turns = [&] { return a.repair().gates().ran - repair_before; };
  // The owner moves the time once it is looked at. Until then this does.
  ASSERT_TRUE(test::wait_until([&] {
    if (owner.known_generation() > 0) return true;
    time.advance(RestlessOwner::look);
    return false;
  }));
  // Real time only bounds a hang.
  const bool all = test::wait_until(
      [&] { return owner.walks >= 2 * wanted && owner.collector_turns >= wanted && repair_turns() >= wanted && local_turns - local_before >= wanted; }, 60s);
  a.dagda_node().unregister_reachability(domain::domain_v1);
  EXPECT_TRUE(all) << "walks " << owner.walks << ", collector " << owner.collector_turns << ", repair " << repair_turns() << ", local "
                   << local_turns - local_before;
  const auto walked = owner.walks.load() * std::chrono::duration_cast<std::chrono::nanoseconds>(RestlessOwner::walk);
  // The first is never held, and one more may be under way.
  EXPECT_LE(walked, (time.now() - begun) / 2 + 2 * RestlessOwner::walk);
  a.stop();
}

// A new reference reaches the inventory in the pass that sees the owner's generation
// move, not when the collector's rest ends: the survey and repair work from it, so a
// copy a write could not make would otherwise wait out the rest. Macha's pass runs its
// inventory stage whenever repair is due and rebuilds on a generation change
// (maintenance.cpp:611-627 at f0597a4). Here the collector rests an hour. (Before the
// fix this case stopped in its setup, the case above's defect: no GC pass ever ran.)
TEST(NodeMaintenance, ANewGenerationIsReadWhileTheCollectorRests) {
  test::TestProvider owner;
  refer_to_nothing(owner);
  Cluster cluster;
  ClusterNodeOptions options;
  options.maintenance.automatic = true;
  options.maintenance.interval = 20ms;
  options.maintenance.gc_interval = 1h;
  options.maintenance.collector.retry_window = 0ms;
  auto& a = cluster.add("a", options);
  a.start();
  a.dagda_node().register_reachability(domain::domain_v1, owner);
  // The sweep settles and the collector rests: repair's turns go by with no GC pass.
  uint64_t passes = 0;
  uint64_t turns_then = 0;
  ASSERT_TRUE(test::wait_until(
      [&] {
        const auto now = figure(a, "dagda.gc.passes");
        const auto gates = a.repair().gates();
        const auto turns = gates.ran + gates.share + gates.quiescent + gates.credit;
        if (now != passes) {
          passes = now;
          turns_then = turns;
          return false;
        }
        return passes >= 2 && turns >= turns_then + 10;
      },
      30s));
  ASSERT_NE(a.ledger().inventory(), nullptr);
  ASSERT_EQ(a.ledger().inventory()->generation(), 1u);

  // The owner's state moves on: it refers to one object more. Re-registered, so the
  // provider is never changed under a pass.
  a.dagda_node().unregister_reachability(domain::domain_v1);
  owner.answer.data = {store::object_id(test::numbered(30))};
  owner.current_generation = 2;
  owner.known = 2;
  a.dagda_node().register_reachability(domain::domain_v1, owner);
  EXPECT_TRUE(test::wait_until(
      [&] {
        const auto inventory = a.ledger().inventory();
        return inventory && inventory->generation() == 2;
      },
      10s))
      << "gc passes " << figure(a, "dagda.gc.passes");
  a.dagda_node().unregister_reachability(domain::domain_v1);
  a.stop();
}

// A stop during the owner's inventory walk ends it, rather than waiting for the walk
// (Macha 0.93.4). The walk here never finishes on its own, within the bound.
TEST(NodeMaintenance, AStopEndsTheOwnersInventoryWalk) {
  test::TestProvider owner;
  refer_to_nothing(owner);
  std::atomic<bool> walking{false};
  std::atomic<bool> ran_out{false};
  owner.walk = [&](const std::function<void()>& pause) {
    const auto until = std::chrono::steady_clock::now() + 30s;
    while (std::chrono::steady_clock::now() < until) {
      walking = true;
      if (pause) pause();
      std::this_thread::sleep_for(1ms);
    }
    ran_out = true;
  };
  ClusterNodeOptions options;
  options.maintenance.automatic = true;
  options.maintenance.interval = 5ms;
  options.maintenance.gc_interval = 5ms;
  options.repair.foreground_quiet = 1ms;
  Cluster cluster;
  auto& node = cluster.add("node", options);
  cluster.start_all();
  node.dagda_node().register_reachability(domain::domain_v1, owner);
  ASSERT_TRUE(test::wait_until([&] { return walking.load(); }));
  node.stop();
  EXPECT_FALSE(ran_out.load());
}

}  // namespace
}  // namespace dagda
