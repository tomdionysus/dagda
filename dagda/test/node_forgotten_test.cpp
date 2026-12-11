//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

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

// An object in the node's own pool that nothing refers to or claims.
store::ObjectId orphan(ClusterNode& node, uint64_t n) {
  const auto bytes = test::numbered(n);
  const auto id = store::object_id(bytes);
  EXPECT_TRUE(node.data().put(id, bytes));
  return id;
}

constexpr auto register_deadline = std::chrono::milliseconds(10000);

store::Bytes bytes_of(std::string_view value) { return store::Bytes(value.begin(), value.end()); }

// A register space opened through the contract, its head read once so it has a view.
heads::SpaceId open_registers(ClusterNode& node, const std::string& name) {
  const auto opened = node.api().registers().open(name, Context::Registers::defaults(), register_deadline);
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
// yet. An upgraded store keeps it until it is opened (Replica::leave_node_author). Written before
// the space's first commit.
void author_as_0_5_0(ClusterNode& node, const domain::StorageKey& key, const heads::SpaceId& space, const heads::Magic& magic) {
  dannan::net::Writer plain;
  plain.fixed(node.id().bytes);
  plain.u64(0);
  plain.u64(0);
  plain.u32(0);
  const auto aad = heads::replica_aad(domain::domain_v1, space)(magic);
  const auto sealed = heads::seal_file(key, magic, aad, plain.data());
  dannan::identity::durable_replace_file(heads::space_directory(node.state(), space) / "author.meta",
                                         std::string_view(reinterpret_cast<const char*>(sealed.data()), sealed.size()));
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
  dannan::test::SteppedWall wall(dannan::contract::system_wall_clock().unix_ms());
  Cluster cluster;
  ClusterNodeOptions options;
  options.wall = &wall;
  options.network_wall = &wall;
  options.garbage_grace = 1min;
  options.store.replication = 2;
  options.store.write_copies = 2;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const bool late = GetParam() == TreeHere::opened_late;
  const auto tree = open_tree(a, "test/own-state");
  auto registers = open_registers(a, "test/directory");
  if (late) {
    ASSERT_EQ(open_tree(b, "test/own-state"), tree);
  }
  ASSERT_EQ(open_registers(b, "test/directory"), registers);
  for (const auto& space : {tree, registers}) author_as_0_5_0(a, a.node_local_key(), space, a.dagda_node().spaces()->find(space)->spec().magics.author);

  const auto piece = orphan(a, 90);
  ASSERT_EQ(orphan(b, 90), piece);
  const auto claimed = commit_piece(a, tree, "pack", piece);
  ASSERT_EQ(claimed.author, a.id());
  heads::Dot last;
  for (int n = 0; n < 8; ++n) last = commit_refs(a, registers, "k", {});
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
  const auto gone = a.id();
  const auto under_its_id = [&](contract::RetentionClass of, const store::ObjectId& id) { return b.claims().claims(of, id).adds.contains(gone); };
  ASSERT_TRUE(test::wait_until([&] {
    return under_its_id(contract::RetentionClass::data, piece) && std::all_of(nodes.begin(), nodes.end(), [&](const auto& node) {
             return b.control().has(node) && under_its_id(contract::RetentionClass::control, node);
           });
  })) << "the peer's claims never reached this node";
  const auto clocked = [&] {
    (void)b.api().heads().read(registers, HeadRead::converged, register_deadline);
    auto* space = b.dagda_node().spaces()->find(registers);
    const auto view = space->current();
    if (!view) return false;
    const auto clock = space->fields(*view).clock;
    const auto found = clock.find(gone);
    return found != clock.end() && found->second >= claimed.sequence;
  };
  ASSERT_TRUE(test::wait_until(clocked)) << "the register space's head here never listed the peer";
  const auto all_held = [&](const std::string& when) {
    EXPECT_TRUE(b.data().has(piece)) << when;
    EXPECT_TRUE(b.claims().retained(contract::RetentionClass::data, piece)) << when;
    for (const auto& node : nodes) {
      EXPECT_TRUE(b.control().has(node)) << when;
      EXPECT_TRUE(b.claims().retained(contract::RetentionClass::control, node)) << when;
    }
  };

  // It goes for good, and Dannan forgets it.
  a.stop();
  ASSERT_TRUE(cluster.dead_to(b, gone));
  wall.advance(24h * 31);
  const auto listed = [&] {
    const auto roster = b.context().nodes().roster();
    return std::any_of(roster.begin(), roster.end(), [&](const auto& record) { return record.id == gone; });
  };
  ASSERT_TRUE(test::wait_until([&] { return !listed(); })) << "never forgotten, so nothing is tested";
  b.restart();
  ASSERT_FALSE(listed());
  registers = open_registers(b, "test/directory");
  ASSERT_TRUE(clocked());
  all_held("at the restart");

  // Written and let go of since, so collected: the collector did run.
  const auto later = orphan(b, 91);
  ASSERT_TRUE(commit_refs(b, registers, "later", {later}));
  ASSERT_TRUE(commit_refs(b, registers, "later", {}));
  for (int pass = 0; pass < 2; ++pass) {
    const auto report = b.run_maintenance_once();
    ASSERT_TRUE(report.gc) << report.gc_skipped;
  }
  all_held("after two passes");
  for (int pass = 0; pass < 3; ++pass) {
    wall.advance(24h * 20);
    (void)b.run_maintenance_once();
  }
  all_held("after sixty days");
  EXPECT_FALSE(b.data().has(later));
  if (late) {
    EXPECT_EQ(open_tree(b, "test/own-state"), tree);
    all_held("at the tree space's late open");
  }
  b.stop();
}

INSTANTIATE_TEST_SUITE_P(NodeMaintenance, ANodeForgotten, testing::Values(TreeHere::opened_late, TreeHere::never_opened),
                         [](const testing::TestParamInfo<TreeHere>& here) {
                           return std::string(here.param == TreeHere::opened_late ? "ItsTreeSpaceOpenedLate" : "ItsTreeSpaceNeverOpenedHere");
                         });

}  // namespace
}  // namespace dagda
