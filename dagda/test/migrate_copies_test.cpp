//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The count of good copies over every node's manifest, made before a cluster is moved. A false pass
// is the worst thing it can do: a claimed object that is on no node, or on too few, must be named.
// A false alarm is the next worst, since it stops an upgrade: what was let go is not missed.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "dagda/ledger/retention.h"
#include "dagda/migrate/copies.h"
#include "dagda/migrate/manifest.h"
#include "dagda/migrate/migrate.h"
#include "dagda/test/fixtures/legacy_v18.h"
#include "dagda/test/fixtures/migrate.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/test/fixtures/child_process.h"

namespace dagda::migrate {
namespace {

using namespace std::chrono_literals;
using namespace test::v18;
using contract::RetentionClass;
using test::pattern;
using test::StoreBed;
namespace legacy = test::legacy;

// One node's stopped state, holding only what a case gives it.
struct Node {
  Node(StoreBed& bed, uint8_t number, std::shared_ptr<const domain::StorageKey> other_key = {})
      : bed(bed),
        key(other_key ? std::move(other_key) : bed.key),
        id(filled(number)),
        root(bed.dir.path() / ("node-" + std::to_string(number))),
        state(root / "state"),
        backend(root / "data"),
        control(state / "metadata-objects"),
        cache(root / "cache"),
        manifest(bed.dir.path() / ("manifest-" + std::to_string(number))) {
    std::filesystem::create_directories(control);
    std::filesystem::create_directories(cache);
    legacy::write_state_layout_v18(state);
    legacy::write_backend_marker_v18(state, backend, id, filled(static_cast<uint8_t>(number + 100)));
    // Something of its own on every node, so that no pass meets an empty store.
    data(pattern(100, number));
  }

  ObjectId data(const Bytes& bytes) { return loose(backend, bytes); }
  ObjectId in_control(const Bytes& bytes) { return loose(control, bytes); }
  ObjectId loose(const std::filesystem::path& store, const Bytes& bytes) {
    legacy::write_loose_v18(store, *key, object_id(bytes), bytes);
    return object_id(bytes);
  }
  ObjectId packed(const Bytes& bytes) {
    legacy::append_pack_put_v18(backend, 1, *key, object_id(bytes), bytes, put_ms);
    return object_id(bytes);
  }
  void removed(const ObjectId& object) { legacy::append_pack_record_v18(backend, 1, pack_remove, object, put_ms + 1); }

  // The claims, open while `use` runs. What is not checkpointed stays in the journal, as a stop leaves it.
  template <typename Use>
  void claims(Use use) {
    ledger::RetentionStore store(state, key, test::quiet_logger(), bed.ports.files());
    use(store);
  }
  void claim(RetentionClass type, const ObjectId& object, uint64_t sequence = 1) {
    claims([&](ledger::RetentionStore& store) { store.retain(type, object, {id, sequence}); });
  }

  ManifestSummary pass(bool with_metadata = true) {
    ManifestOptions options;
    options.files = &bed.ports.files();
    options.backends = {backend};
    options.cache = cache;
    options.node = id;
    if (with_metadata) options.metadata = std::make_shared<FilledMetadata>();
    return write_manifest(manifest, state, key, key, options);
  }

  StoreBed& bed;
  std::shared_ptr<const domain::StorageKey> key;
  NodeId id;
  std::filesystem::path root, state, backend, control, cache, manifest;
};

struct Cluster {
  Cluster() {
    for (uint8_t number = 1; number <= 3; ++number) nodes.push_back(std::make_unique<Node>(bed, number));
  }
  Node& operator[](size_t index) { return *nodes[index]; }
  CopyCountReport count(const CopyCountOptions& options = {}) {
    std::vector<std::filesystem::path> manifests;
    for (auto& node : nodes) {
      (void)node->pass();
      manifests.push_back(node->manifest);
    }
    return count_copies(manifests, options);
  }

  StoreBed bed;
  std::vector<std::unique_ptr<Node>> nodes;
};

std::string name(const NodeId& id) { return dannan::identity::to_string(id); }

void expect_fault(const CopyCountReport& report, const ObjectId& object) {
  EXPECT_FALSE(report.passed());
  EXPECT_TRUE(report.names(store::to_string(object))) << report.summary();
}

TEST(MigrateCopies, EveryClaimedObjectOnTwoNodesPassesAndIsCounted) {
  Cluster cluster;
  const auto data = pattern(5000, 50);
  const auto control = pattern(300, 51);
  (void)cluster[0].data(data);
  (void)cluster[1].data(data);
  (void)cluster[1].in_control(control);
  (void)cluster[2].in_control(control);
  cluster[0].claim(RetentionClass::data, object_id(data));
  cluster[1].claim(RetentionClass::control, object_id(control));
  const auto report = cluster.count();
  EXPECT_TRUE(report.passed()) << report.summary();
  EXPECT_EQ(report.data.name, "DATA");
  EXPECT_EQ(report.data.wanted, 2u);
  EXPECT_EQ(report.data.claimed, (std::map<uint64_t, uint64_t>{{2, 1}}));
  // Each node's own object, which nothing claims.
  EXPECT_EQ(report.data.unclaimed, (std::map<uint64_t, uint64_t>{{1, 3}}));
  EXPECT_EQ(report.control.name, "CONTROL");
  EXPECT_EQ(report.control.claimed, (std::map<uint64_t, uint64_t>{{2, 1}}));
  EXPECT_TRUE(report.control.unclaimed.empty());
  ASSERT_EQ(report.data.nodes.size(), 3u);
  EXPECT_EQ(report.data.nodes[0].node, name(cluster[0].id));
  EXPECT_EQ(report.data.nodes[0].held, 2u);
  EXPECT_EQ(report.data.nodes[0].lacking, 0u);
  EXPECT_EQ(report.data.nodes[2].held, 1u);
  EXPECT_EQ(report.data.nodes[2].lacking, 1u);
}

TEST(MigrateCopies, AClaimedObjectNoNodeHoldsIsNamedAndFails) {
  Cluster cluster;
  const auto gone = object_id(pattern(400, 52));
  cluster[1].claim(RetentionClass::control, gone);
  const auto report = cluster.count();
  expect_fault(report, gone);
  EXPECT_EQ(report.control.lost, 1u);
  EXPECT_EQ(report.fault_count, 1u);
}

TEST(MigrateCopies, AClaimedObjectOnOneNodeIsNamedWithTheNodeThatHoldsIt) {
  Cluster cluster;
  const auto object = cluster[2].in_control(pattern(400, 53));
  // Two nodes claim it and one of them holds it: a claim is no copy.
  cluster[0].claim(RetentionClass::control, object);
  cluster[2].claim(RetentionClass::control, object);
  const auto report = cluster.count();
  expect_fault(report, object);
  EXPECT_EQ(report.control.few, 1u);
  EXPECT_EQ(report.control.lost, 0u);
  ASSERT_EQ(report.faults.size(), 1u);
  EXPECT_NE(report.faults[0].find(name(cluster[2].id)), std::string::npos) << report.faults[0];
  EXPECT_EQ(report.faults[0].find(name(cluster[0].id)), std::string::npos) << report.faults[0];
}

TEST(MigrateCopies, AnObjectNothingClaimsIsCountedAndIsNoFault) {
  Cluster cluster;
  (void)cluster[0].in_control(pattern(400, 54));
  const auto report = cluster.count();
  EXPECT_TRUE(report.passed()) << report.summary();
  EXPECT_EQ(report.control.unclaimed, (std::map<uint64_t, uint64_t>{{1, 1}}));
}

TEST(MigrateCopies, ACopyThatDoesNotOpenIsNoCopyAndIsNamedWithItsNode) {
  Cluster cluster;
  const auto bytes = pattern(400, 55);
  const auto object = cluster[0].data(bytes);
  (void)cluster[1].data(bytes);
  cluster[0].claim(RetentionClass::data, object);
  const auto path = loose_path(cluster[1].backend / "objects", object);
  auto file = legacy::read_file(path);
  file.back() ^= 1;
  legacy::write_file(path, file);
  const auto report = cluster.count();
  expect_fault(report, object);
  EXPECT_EQ(report.data.few, 1u);
  ASSERT_EQ(report.data.nodes.size(), 3u);
  EXPECT_EQ(report.data.nodes[1].bad, 1u);
  ASSERT_EQ(report.bad_copies.size(), 1u);
  EXPECT_NE(report.bad_copies[0].find(name(cluster[1].id)), std::string::npos) << report.bad_copies[0];
  EXPECT_NE(report.bad_copies[0].find(store::to_string(object)), std::string::npos) << report.bad_copies[0];
}

TEST(MigrateCopies, ABadCopyWithEnoughGoodOnesIsNamedAndIsNoFault) {
  Cluster cluster;
  const auto bytes = pattern(400, 56);
  const auto object = object_id(bytes);
  for (size_t i = 0; i < 3; ++i) (void)cluster[i].data(bytes);
  cluster[0].claim(RetentionClass::data, object);
  const auto path = loose_path(cluster[2].backend / "objects", object);
  auto file = legacy::read_file(path);
  file.back() ^= 1;
  legacy::write_file(path, file);
  const auto report = cluster.count();
  EXPECT_TRUE(report.passed()) << report.summary();
  EXPECT_TRUE(report.names(store::to_string(object)));
}

TEST(MigrateCopies, APackedCopyCountsUntilItsLastRecordRemovesIt) {
  Cluster cluster;
  const auto kept = pattern(400, 57);
  const auto dropped = pattern(400, 58);
  const auto again = pattern(400, 59);
  for (const auto& bytes : {kept, dropped, again}) {
    (void)cluster[0].data(bytes);
    (void)cluster[1].packed(bytes);
    cluster[0].claim(RetentionClass::data, object_id(bytes));
  }
  cluster[1].removed(object_id(dropped));
  cluster[1].removed(object_id(again));
  (void)cluster[1].packed(again);
  const auto report = cluster.count();
  expect_fault(report, object_id(dropped));
  EXPECT_EQ(report.fault_count, 1u) << report.summary();
  EXPECT_EQ(report.data.claimed, (std::map<uint64_t, uint64_t>{{1, 1}, {2, 2}}));
}

TEST(MigrateCopies, ALooseAndAPackedCopyOnOneNodeAreOneCopy) {
  Cluster cluster;
  const auto bytes = pattern(400, 60);
  (void)cluster[0].data(bytes);
  (void)cluster[0].packed(bytes);
  cluster[0].claim(RetentionClass::data, object_id(bytes));
  const auto report = cluster.count();
  expect_fault(report, object_id(bytes));
  EXPECT_EQ(report.data.claimed, (std::map<uint64_t, uint64_t>{{1, 1}}));
}

TEST(MigrateCopies, ACacheIsNoCopy) {
  Cluster cluster;
  const auto bytes = pattern(400, 61);
  const auto object = cluster[0].data(bytes);
  (void)cluster[1].loose(cluster[1].cache, bytes);
  cluster[0].claim(RetentionClass::data, object);
  expect_fault(cluster.count(), object);
}

TEST(MigrateCopies, AnObjectInTheOtherStoreIsNoCopyOfItsClass) {
  Cluster cluster;
  const auto bytes = pattern(400, 62);
  const auto object = cluster[0].in_control(bytes);
  (void)cluster[1].data(bytes);
  cluster[0].claim(RetentionClass::control, object);
  expect_fault(cluster.count(), object);
}

// A copy where the store would not look for it is one the node does not serve.
TEST(MigrateCopies, AFileNotWhereItsIdSaysIsNoCopy) {
  Cluster cluster;
  const auto bytes = pattern(400, 63);
  const auto object = cluster[0].data(bytes);
  (void)cluster[1].data(bytes);
  cluster[0].claim(RetentionClass::data, object);
  const auto path = loose_path(cluster[1].backend / "objects", object);
  const auto elsewhere = cluster[1].backend / "objects" / "misplaced";
  std::filesystem::create_directories(elsewhere);
  std::filesystem::rename(path, elsewhere / path.filename());
  const auto report = cluster.count();
  expect_fault(report, object);
}

TEST(MigrateCopies, AClaimThatNamesItsSpaceIsAClaim) {
  Cluster cluster;
  const auto checkpointed = cluster[0].data(pattern(400, 64));
  const auto journaled = cluster[0].in_control(pattern(400, 65));
  const contract::SpaceId space = dannan::identity::sha256(cluster[0].id.bytes);
  cluster[0].claims([&](ledger::RetentionStore& store) {
    store.retain_named(RetentionClass::data, {{{space, contract::ClaimKind::commit, cluster[0].id, 4}, {checkpointed}}});
    EXPECT_TRUE(store.compact_if_needed(0));
    store.retain_named(RetentionClass::control, {{{space, contract::ClaimKind::put, cluster[0].id, 5}, {journaled}}});
  });
  const auto report = cluster.count();
  expect_fault(report, checkpointed);
  expect_fault(report, journaled);
  EXPECT_EQ(report.fault_count, 2u);
}

// A node stops with its last releases in the journal alone, and what they let go may be gone from
// every disk by then. Read without them, each such object would be a loss.
TEST(MigrateCopies, AClaimLetGoInTheJournalIsNoClaim) {
  Cluster cluster;
  const auto plain = object_id(pattern(400, 66));
  const auto named = object_id(pattern(400, 67));
  const auto kept = object_id(pattern(400, 68));
  const auto& id = cluster[0].id;
  const contract::SpaceId space = dannan::identity::sha256(id.bytes);
  cluster[0].claims([&](ledger::RetentionStore& store) {
    store.retain(RetentionClass::data, plain, {id, 1});
    store.retain(RetentionClass::data, kept, {id, 9});
    store.retain_named(RetentionClass::data, {{{space, contract::ClaimKind::commit, id, 4}, {named}}});
    EXPECT_TRUE(store.compact_if_needed(0));
    (void)store.release_observed(RetentionClass::data, {plain, kept}, {{id, 3}});
    contract::SpaceMark mark;
    mark.space = space;
    mark.commits = {{id, 4}};
    (void)store.release_named(RetentionClass::data, {named}, mark);
  });
  const auto report = cluster.count();
  // The release had not seen the later claim, which stands.
  expect_fault(report, kept);
  EXPECT_FALSE(report.names(store::to_string(plain))) << report.summary();
  EXPECT_FALSE(report.names(store::to_string(named))) << report.summary();
  EXPECT_EQ(report.data.lost, 1u);
}

TEST(MigrateCopies, AnotherNodesClaimStandsWhateverOneNodeLetGo) {
  Cluster cluster;
  const auto object = object_id(pattern(400, 69));
  cluster[0].claims([&](ledger::RetentionStore& store) {
    store.retain(RetentionClass::data, object, {cluster[0].id, 1});
    EXPECT_TRUE(store.compact_if_needed(0));
    (void)store.release_observed(RetentionClass::data, {object}, {{cluster[0].id, 1}});
  });
  cluster[1].claim(RetentionClass::data, object);
  expect_fault(cluster.count(), object);
}

TEST(MigrateCopies, TheCopiesWantedAreTheOperatorsToSay) {
  Cluster cluster;
  const auto bytes = pattern(400, 70);
  const auto control = cluster[2].in_control(pattern(400, 71));
  (void)cluster[0].data(bytes);
  (void)cluster[1].data(bytes);
  cluster[0].claim(RetentionClass::data, object_id(bytes));
  cluster[2].claim(RetentionClass::control, control);
  const auto report = cluster.count({.data_copies = 3, .control_copies = 1});
  expect_fault(report, object_id(bytes));
  EXPECT_FALSE(report.names(store::to_string(control))) << report.summary();
  ASSERT_EQ(report.faults.size(), 1u);
  // Every node that holds it is named.
  EXPECT_NE(report.faults[0].find(name(cluster[0].id)), std::string::npos) << report.faults[0];
  EXPECT_NE(report.faults[0].find(name(cluster[1].id)), std::string::npos) << report.faults[0];
}

TEST(MigrateCopies, ANodeAloneWantsOneCopy) {
  StoreBed bed;
  Node node(bed, 1);
  const auto object = node.data(pattern(400, 72));
  node.claim(RetentionClass::data, object);
  (void)node.pass();
  const auto report = count_copies({node.manifest});
  EXPECT_TRUE(report.passed()) << report.summary();
  EXPECT_EQ(report.data.wanted, 1u);
  EXPECT_EQ(report.data.claimed, (std::map<uint64_t, uint64_t>{{1, 1}}));
}

TEST(MigrateCopies, WhatAPassCouldNotCheckFailsTheCountAndNamesItsNode) {
  Cluster cluster;
  (void)cluster[0].pass();
  // With no reader of the metadata, that much is not checked.
  (void)cluster[1].pass(false);
  const auto report = count_copies({cluster[0].manifest, cluster[1].manifest});
  EXPECT_FALSE(report.passed());
  EXPECT_EQ(report.fault_count, 0u);
  EXPECT_GT(report.not_checked_count, 0u);
  EXPECT_TRUE(report.names(name(cluster[1].id))) << report.summary();
  EXPECT_FALSE(report.names(name(cluster[0].id))) << report.summary();
}

TEST(MigrateCopies, TheReportKeepsSoManyLinesAndCountsThemAll) {
  Cluster cluster;
  std::vector<ObjectId> lost;
  for (uint8_t i = 0; i < 10; ++i) lost.push_back(object_id(pattern(400 + i, 73)));
  cluster[0].claims([&](ledger::RetentionStore& store) {
    for (const auto& object : lost) store.retain(RetentionClass::data, object, {cluster[0].id, 1});
  });
  uint64_t said = 0;
  CopyCountOptions options;
  options.keep = 3;
  options.say = [&](std::string_view line) {
    for (const auto& object : lost)
      if (line.find(store::to_string(object)) != std::string_view::npos) ++said;
  };
  const auto report = cluster.count(options);
  EXPECT_EQ(report.faults.size(), 3u);
  EXPECT_EQ(report.fault_count, 10u);
  EXPECT_EQ(said, 10u);
}

TEST(MigrateCopiesRefused, ManifestsThatAreNotOneFromEachNodeOfOneCluster) {
  StoreBed bed;
  Node one(bed, 1);
  Node two(bed, 2);
  Node stranger(bed, 3, cluster_key_from(bed.ports.files(), bed.dir.path() / "other.key", "another cluster's key\n"));
  for (auto* node : {&one, &two, &stranger}) (void)node->pass();
  EXPECT_THROW((void)count_copies({}), MigrationRefused);
  EXPECT_THROW((void)count_copies({one.manifest, one.manifest}), MigrationRefused);
  EXPECT_THROW((void)count_copies({one.manifest, stranger.manifest}), MigrationRefused);
  EXPECT_THROW((void)count_copies({one.manifest, two.manifest}, {.data_copies = 3}), MigrationRefused);
  EXPECT_THROW((void)count_copies({one.manifest, two.manifest}, {.control_copies = 3}), MigrationRefused);
  EXPECT_TRUE(count_copies({one.manifest, two.manifest}).passed());
}

TEST(MigrateCopiesRefused, AManifestCutShort) {
  StoreBed bed;
  Node one(bed, 1);
  Node two(bed, 2);
  (void)one.pass();
  (void)two.pass();
  auto bytes = legacy::read_file(two.manifest);
  bytes.resize(bytes.size() / 2);
  const auto cut = bed.dir.path() / "cut";
  legacy::write_file(cut, bytes);
  EXPECT_THROW((void)count_copies({one.manifest, cut}), ManifestDamaged);
}

TEST(MigrateCopiesTool, TheToolCountsAndSaysTheResult) {
  Cluster cluster;
  const auto bytes = pattern(400, 74);
  const auto object = cluster[0].data(bytes);
  (void)cluster[1].data(bytes);
  cluster[0].claim(RetentionClass::data, object);
  for (auto& node : cluster.nodes) (void)node->pass();
  const std::string tool = std::string(DAGDA_BINARY_DIR) + "/dagda-migrate";
  ASSERT_TRUE(std::filesystem::exists(tool));
  const auto run = [&](std::vector<std::string> arguments, const std::string& log) {
    const auto deadline = std::chrono::steady_clock::now() + 60s;
    arguments.insert(arguments.begin(), tool);
    dannan::test::ChildProcess child(arguments, cluster.bed.dir.path() / log);
    const auto output = child.read_all(deadline);
    return std::make_pair(child.wait(deadline), output);
  };
  std::vector<std::string> all;
  for (auto& node : cluster.nodes) {
    all.push_back("--count-copies");
    all.push_back(node->manifest.string());
  }
  {
    const auto [code, output] = run(all, "pass.log");
    EXPECT_EQ(code, std::optional<int>(0)) << output;
    EXPECT_NE(output.find("3 nodes"), std::string::npos) << output;
    EXPECT_NE(output.find("RESULT: PASS"), std::string::npos) << output;
  }
  {
    auto wanting = all;
    wanting.insert(wanting.end(), {"--data-copies", "3"});
    const auto [code, output] = run(wanting, "few.log");
    EXPECT_EQ(code, std::optional<int>(1)) << output;
    EXPECT_NE(output.find(store::to_string(object)), std::string::npos) << output;
    EXPECT_NE(output.find("RESULT: FAIL: 1 "), std::string::npos) << output;
  }
  {
    // One manifest given twice: no count, and no result that reads as one.
    const auto [code, output] = run({"--count-copies", all[1], "--count-copies", all[1]}, "twice.log");
    EXPECT_EQ(code, std::optional<int>(1));
    EXPECT_EQ(output.find("RESULT: PASS"), std::string::npos) << output;
  }
  {
    auto wrong = all;
    wrong.insert(wrong.end(), {"--control-copies", "none"});
    EXPECT_EQ(run(wrong, "usage.log").first, std::optional<int>(2));
  }
}

}  // namespace
}  // namespace dagda::migrate
