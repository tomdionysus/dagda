//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The local stages of a node's maintenance, Macha's: rebalance, the claims'
// compaction, DATA pack compaction, the scrub and the ledger verify, on its
// gates. Busy holds everything but the verify, which is paced and never stopped.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <fstream>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <variant>

#include "dagda/node.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/reachability.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/sched/cpu_pacing.h"
#include "dannan/test/fixtures/gate.h"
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

store::ObjectId put_one(ClusterNode& node, uint64_t n) {
  const auto bytes = test::numbered(n);
  const auto id = store::object_id(bytes);
  EXPECT_TRUE(node.data().put(id, bytes));
  return id;
}

std::string read_all(const std::filesystem::path& path) {
  std::ifstream in(path);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// Enough of a link that a millisecond earns an extent's credit.
ClusterNodeOptions fast_link() {
  ClusterNodeOptions options;
  options.repair.initial_bandwidth = 1ULL << 42;
  return options;
}

TEST(NodeLocalMaintenance, TheCpuScaleIsMachas) {
  EXPECT_EQ(dannan::sched::background_cpu_scale(5, 0, 0, 0.1), 1.0);
  EXPECT_EQ(dannan::sched::background_cpu_scale(0.05, 0, 1, 0.1), 1.0);
  EXPECT_DOUBLE_EQ(dannan::sched::background_cpu_scale(1.0, 0, 1, 0.1), 0.1);
  // The stage's own CPU does not pace it.
  EXPECT_EQ(dannan::sched::background_cpu_scale(1.0, 1.0, 1, 0.1), 1.0);
}

TEST(NodeLocalMaintenance, TheVerifysRateIsMachas) {
  EXPECT_DOUBLE_EQ(ledger_verify_credit(0, 1, false), 4.0);
  EXPECT_DOUBLE_EQ(ledger_verify_credit(0, 1, true), 0.25);
  EXPECT_DOUBLE_EQ(ledger_verify_credit(250, 1000, false), 256.0);
}

// The status hosts read carries the seals made under each of the node's two root keys since it
// opened (the nonce finding, the coordinator, 2026-12-13): every object put is a seal under the
// domain key; the node's own ledgers seal under the node-local key.
TEST(NodeLocalMaintenance, TheStatusCountsTheSealsUnderEachRootKey) {
  Cluster cluster;
  auto& node = cluster.add("node", fast_link());
  cluster.start_all();
  const auto domain_before = figure(node, "dagda.keys.domain.seals");
  const auto local_before = figure(node, "dagda.keys.node_local.seals");
  for (uint64_t n = 0; n < 4; ++n) put_one(node, n);
  EXPECT_GE(figure(node, "dagda.keys.domain.seals"), domain_before + 4);
  (void)node.run_maintenance_once();
  EXPECT_GT(figure(node, "dagda.keys.node_local.seals"), local_before);
}

// A backend added later: copies that prefer it move there, every object still
// reads, and rebalance then waits for an event.
TEST(NodeLocalMaintenance, RebalanceMovesCopiesOntoTheirPreferredBackend) {
  Cluster cluster;
  auto& node = cluster.add("node", fast_link());
  cluster.start_all();
  std::vector<store::ObjectId> ids;
  for (uint64_t n = 0; n < 48; ++n) ids.push_back(put_one(node, n));
  node.add_backend(cluster.dir() / "second");
  node.restart();
  ASSERT_EQ(node.data().online_backends(), 2u);
  uint64_t moved = 0;
  bool settled = false;
  for (int pass = 0; pass < 32 && !settled; ++pass) {
    const auto report = node.run_maintenance_once();
    ASSERT_TRUE(report.local.rebalance_ran);
    moved += report.local.rebalance.objects;
    settled = report.local.rebalance.complete && !report.local.rebalance.bytes;
  }
  EXPECT_TRUE(settled);
  EXPECT_GT(moved, 0u);
  EXPECT_EQ(figure(node, "dagda.maintenance.rebalance_objects"), moved);
  for (const auto& id : ids) EXPECT_TRUE(node.data().has(id));
  EXPECT_FALSE(node.run_maintenance_once().local.rebalance_ran);
}

// The stage hook hears each local stage in Macha's names as it runs
// (maintenance.cpp:1102, 1163, 1214 at f0597a4; the store map, pool gap 6).
TEST(NodeLocalMaintenance, TheStageHookHearsEveryLocalStageInMachasNames) {
  struct Heard {
    std::mutex mutex;
    std::set<std::string> stages;
  };
  auto heard = std::make_shared<Heard>();
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  auto options = fast_link();
  options.wall = &wall;
  options.maintenance.stage = [heard](std::string_view stage) {
    std::lock_guard lock(heard->mutex);
    heard->stages.emplace(stage);
  };
  Cluster cluster;
  auto& node = cluster.add("node", options);
  cluster.start_all();
  for (uint64_t n = 0; n < 16; ++n) (void)put_one(node, n);
  node.add_backend(cluster.dir() / "second");
  node.restart();
  ASSERT_EQ(node.data().online_backends(), 2u);
  wall.advance(std::chrono::hours(24 * 30) + 1s);
  bool rebalance = false;
  bool scrub = false;
  bool verify = false;
  for (int pass = 0; pass < 8 && !(rebalance && scrub && verify); ++pass) {
    const auto report = node.run_maintenance_once();
    rebalance = rebalance || report.local.rebalance_ran;
    scrub = scrub || report.local.scrub_ran;
    verify = verify || report.local.verify_ran;
  }
  ASSERT_TRUE(rebalance && scrub && verify);
  std::lock_guard lock(heard->mutex);
  for (const auto* stage : {"local-rebalance", "scrub", "ledger-verify"}) EXPECT_TRUE(heard->stages.contains(stage)) << stage;
}

// Past 4096 records the claims' journal is compacted by the pass.
TEST(NodeLocalMaintenance, TheClaimsAreCompactedPast4096Records) {
  Cluster cluster;
  auto& node = cluster.add("node");
  cluster.start_all();
  EXPECT_FALSE(node.run_maintenance_once().local.retention_compacted);
  dannan::identity::NodeId origin;
  origin.bytes.fill(7);
  // A frame each, which is what the threshold counts.
  std::vector<store::ObjectId> ids;
  for (uint64_t n = 0; n < 4100; ++n) {
    ids.push_back(store::object_id(test::numbered(n)));
    node.claims().retain(contract::RetentionClass::data, ids.back(), {origin, n + 1});
  }
  EXPECT_TRUE(node.run_maintenance_once().local.retention_compacted);
  EXPECT_EQ(figure(node, "dagda.maintenance.retention_compactions"), 1u);
  EXPECT_FALSE(node.run_maintenance_once().local.retention_compacted);
  EXPECT_TRUE(node.claims().retained(contract::RetentionClass::data, ids.back()));
}

// Dead pack bytes are reclaimed, and the live objects survive it.
TEST(NodeLocalMaintenance, DeadPackBytesAreReclaimed) {
  ClusterNodeOptions options;
  options.packed = true;
  options.pack_target_size = 256 * 1024;
  Cluster cluster;
  auto& node = cluster.add("node", options);
  cluster.start_all();
  std::vector<store::ObjectId> live;
  std::vector<store::ObjectId> dead;
  for (uint64_t n = 0; n < 128; ++n) {
    const auto bytes = test::pattern(16 * 1024 + n, static_cast<uint8_t>(n));
    const auto id = store::object_id(bytes);
    ASSERT_TRUE(node.data().put(id, bytes));
    (n % 2 ? live : dead).push_back(id);
  }
  (void)node.data().reassert_durable(dead.back());
  for (const auto& id : dead) ASSERT_TRUE(node.data().remove(id));
  const auto before = node.data().used();
  const auto report = node.run_maintenance_once();
  ASSERT_TRUE(report.local.packs_ran);
  EXPECT_GT(report.local.packs_compacted, 0u);
  EXPECT_LT(node.data().used(), before);
  EXPECT_GT(figure(node, "dagda.maintenance.packs_compacted"), 0u);
  for (const auto& id : live) EXPECT_TRUE(node.data().get(id).has_value());
}

// The scrub waits for its campaign; once due it finds what rotted and sets the
// next date, which a restart keeps.
TEST(NodeLocalMaintenance, TheScrubRunsWhenDueAndItsDateSurvivesARestart) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  auto options = fast_link();
  options.wall = &wall;
  Cluster cluster;
  auto& node = cluster.add("node", options);
  cluster.start_all();
  const auto schedule = node.state() / "maintenance" / "scrub.next";
  const auto first = read_all(schedule);
  EXPECT_EQ(first, std::to_string(wall.unix_ms() + 30ULL * 24 * 3600 * 1000) + "\n");
  node.restart();
  EXPECT_EQ(read_all(schedule), first);

  const auto rotten = put_one(node, 1);
  const auto sound = put_one(node, 2);
  (void)node.data().reassert_durable(sound);
  {
    const auto path = store::local_format::loose_path(node.backend() / "objects", rotten);
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    // Flipped, not set: the byte might already be any given value.
    file.seekg(-1, std::ios::end);
    const char last = static_cast<char>(file.get());
    file.seekp(-1, std::ios::end);
    file.put(static_cast<char>(last ^ 0x01));
  }
  EXPECT_FALSE(node.run_maintenance_once().local.scrub_ran);
  EXPECT_TRUE(node.data().has(rotten));

  wall.advance(std::chrono::hours(24 * 30) + 1s);
  bool complete = false;
  for (int pass = 0; pass < 16 && !complete; ++pass) {
    const auto report = node.run_maintenance_once();
    ASSERT_TRUE(report.local.scrub_ran);
    complete = report.local.scrub.complete;
  }
  EXPECT_TRUE(complete);
  EXPECT_FALSE(node.data().has(rotten));
  EXPECT_TRUE(node.data().has(sound));
  EXPECT_EQ(figure(node, "dagda.maintenance.scrub_campaigns"), 1u);
  const auto next = read_all(schedule);
  EXPECT_EQ(next, std::to_string(wall.unix_ms() + 30ULL * 24 * 3600 * 1000) + "\n");
  EXPECT_EQ(figure(node, "dagda.maintenance.scrub_due_unix_ms"), wall.unix_ms() + 30ULL * 24 * 3600 * 1000);
  EXPECT_FALSE(node.run_maintenance_once().local.scrub_ran);
}

// A date Macha's maintenance left is kept across the move.
TEST(NodeLocalMaintenance, AScheduleMachaLeftIsHonoured) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  auto options = fast_link();
  options.wall = &wall;
  Cluster cluster;
  auto& node = cluster.add("node", options);
  cluster.start_all();
  node.stop();
  std::ofstream(node.state() / "maintenance" / "scrub.next") << wall.unix_ms() - 1 << "\n";
  node.start();
  EXPECT_TRUE(node.run_maintenance_once().local.scrub_ran);
}

// A corrupt date far in the future does not stop the scrub: it is read as due
// within one interval at most (the audit, D10).
TEST(NodeLocalMaintenance, AFarFutureScheduleIsCappedAtOneInterval) {
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  auto options = fast_link();
  options.wall = &wall;
  Cluster cluster;
  auto& node = cluster.add("node", options);
  cluster.start_all();
  node.stop();
  const uint64_t interval_ms = 30ULL * 24 * 3600 * 1000;
  std::ofstream(node.state() / "maintenance" / "scrub.next") << wall.unix_ms() + 1000 * interval_ms << "\n";
  node.start();
  EXPECT_LE(figure(node, "dagda.maintenance.scrub_due_unix_ms"), wall.unix_ms() + interval_ms);
  EXPECT_FALSE(node.run_maintenance_once().local.scrub_ran);
  wall.advance(std::chrono::milliseconds(interval_ms) + 1s);
  EXPECT_TRUE(node.run_maintenance_once().local.scrub_ran);
}

// The verify finds a file gone behind the store, then rests for a day.
TEST(NodeLocalMaintenance, TheVerifyFindsWhatWentAndThenRests) {
  Cluster cluster;
  auto& node = cluster.add("node");
  cluster.start_all();
  const auto gone = put_one(node, 1);
  (void)node.data().reassert_durable(gone);
  ASSERT_TRUE(test::wait_until([&] { return node.data().held_view().identity.complete; }, 10s));
  std::filesystem::remove(store::local_format::loose_path(node.backend() / "objects", gone));
  const auto report = node.run_maintenance_once();
  ASSERT_TRUE(report.local.verify_ran);
  EXPECT_TRUE(report.local.verify.complete);
  EXPECT_EQ(report.local.verify.lost, 1u);
  EXPECT_EQ(figure(node, "dagda.maintenance.verify_passes"), 1u);
  EXPECT_FALSE(node.run_maintenance_once().local.verify_ran);
}

// Beside user access or bulk writes the gated stages take turns on background work's share: the
// first turn runs, one at the same moment is held for the time that one took, and within a second,
// the user still there, they run again (the maintainer, 2026-12-25: they must happen). With nobody
// present they run every time.
TEST(NodeLocalMaintenance, BesideAUserTheGatedStagesRunInTheirShare) {
  dannan::test::SteppedTime time;
  auto options = fast_link();
  options.maintenance.time = &time;
  options.repair.foreground_quiet = 10s;
  Cluster cluster;
  auto& node = cluster.add("node", options);
  cluster.start_all();
  auto& dagda = node.dagda_node();
  for (int turn = 0; turn < 3; ++turn) {
    const auto idle = dagda.run_local_stages();
    EXPECT_TRUE(idle.retention_ran);
    EXPECT_TRUE(idle.packs_ran);
  }
  for (const auto frame : {dannan::sched::FrameType::loader, dannan::sched::FrameType::foreground}) {
    for (int turn = 0; turn < 3; ++turn) {
      SCOPED_TRACE(turn);
      // Stepped only until the last turn is paid for, so nothing is banked towards the next.
      dagda.activity().note(frame, 64 * 1024);
      auto ran = dagda.run_local_stages();
      for (int step = 0; step < 100 && !ran.retention_ran; ++step) {
        time.advance(10ms);
        dagda.activity().note(frame, 64 * 1024);
        ran = dagda.run_local_stages();
      }
      EXPECT_TRUE(ran.retention_ran);
      EXPECT_TRUE(ran.packs_ran);
      const auto held = dagda.run_local_stages();
      EXPECT_FALSE(held.rebalance_ran);
      EXPECT_FALSE(held.retention_ran);
      EXPECT_FALSE(held.packs_ran);
      EXPECT_FALSE(held.scrub_ran);
    }
  }
  EXPECT_EQ(figure(node, "dagda.maintenance.share_per_mille"), 100u);
  EXPECT_GT(figure(node, "dagda.maintenance.beside_users_us"), 0u);
}

// Beside a user who never stops, rebalance earns the tenth of the link that is background work's.
TEST(NodeLocalMaintenance, RebalanceEarnsItsShareBesideAUser) {
  dannan::test::SteppedTime time;
  ClusterNodeOptions options;
  options.maintenance.time = &time;
  options.repair.foreground_quiet = std::chrono::hours(1);
  options.repair.initial_bandwidth = options.store.extent_size;
  Cluster cluster;
  auto& node = cluster.add("node", options);
  cluster.start_all();
  auto& dagda = node.dagda_node();
  (void)dagda.run_local_stages();
  int seconds = 0;
  for (bool ran = false; !ran && seconds < 30; ++seconds) {
    dagda.activity().note(dannan::sched::FrameType::foreground, 64 * 1024);
    time.advance(1s);
    ran = dagda.run_local_stages().rebalance_ran;
  }
  EXPECT_GE(seconds, 10);
  EXPECT_LE(seconds, 12);
}

// The rest of the process's CPU takes rebalance's and repair's credit away, down to the tenth that is
// always background work's and no further (the maintainer, 2026-12-25).
TEST(NodeLocalMaintenance, CpuElsewhereShrinksTheCredit) {
  auto burning = std::make_shared<std::atomic<double>>(0.0);
  const dannan::sched::CpuSource hot = [burning] { return dannan::sched::CpuSample{burning->fetch_add(1000.0), 0.0}; };
  auto options = fast_link();
  options.repair.initial_bandwidth = 1ULL << 30;
  options.maintenance.cpu = hot;
  options.repair.cpu = hot;
  // Rebalance earns an extent a second of the whole link.
  dannan::test::SteppedTime time;
  options.maintenance.time = &time;
  options.store.extent_size = 1024 * 1024;
  auto slower = options;
  slower.repair.initial_bandwidth = options.store.extent_size;
  auto cool = slower;
  cool.maintenance.cpu = {};
  cool.repair.cpu = {};
  Cluster cluster;
  auto& hot_node = cluster.add("hot", options);
  auto& hot_slow = cluster.add("hot-slow", slower);
  auto& cool_node = cluster.add("cool", cool);
  cluster.start_all();
  const auto seconds_to_an_extent = [&](ClusterNode& node) {
    (void)node.dagda_node().run_local_stages();
    for (int second = 1; second <= 30; ++second) {
      time.advance(1s);
      if (node.dagda_node().run_local_stages().rebalance_ran) return second;
    }
    return 0;
  };
  const int cool_seconds = seconds_to_an_extent(cool_node);
  EXPECT_GE(cool_seconds, 1);
  EXPECT_LE(cool_seconds, 2);
  const int hot_seconds = seconds_to_an_extent(hot_slow);
  EXPECT_GE(hot_seconds, 10);
  EXPECT_LE(hot_seconds, 12);
  (void)hot_node.repair().pass();
  time.advance(20ms);
  const auto earned = hot_node.repair().earn_credit(time.now());
  EXPECT_DOUBLE_EQ(earned.rate, 0.10 * static_cast<double>(1ULL << 30));
}

// The node's own thread runs the stages.
TEST(NodeLocalMaintenance, TheNodesThreadRunsThem) {
  auto options = fast_link();
  options.maintenance.automatic = true;
  options.maintenance.interval = 5ms;
  Cluster cluster;
  auto& node = cluster.add("node", options);
  cluster.start_all();
  EXPECT_TRUE(test::wait_until([&] { return figure(node, "dagda.maintenance.verify_directories") > 0; }, 15s));
}

// Macha's live reload: a backend added takes copies, a removed one goes offline
// and is free for another process, the cache follows, and each refusal leaves the
// node as it was.
TEST(NodeReconfigure, BackendsAndCacheFollowALiveReload) {
  Cluster cluster;
  auto& node = cluster.add("node", fast_link());
  cluster.start_all();
  std::vector<store::ObjectId> ids;
  for (uint64_t n = 0; n < 48; ++n) ids.push_back(put_one(node, n));
  auto backends = node.dagda_node().options().pool.backends;
  const auto second = cluster.dir() / "second";

  // Another process holds it: refused, nothing changed.
  {
    std::filesystem::create_directories(second);
    store::StorageLock held(second, cluster.ports().files());
    auto wider = backends;
    wider.push_back({second, 64ULL * 1024 * 1024, 0});
    EXPECT_THROW(node.dagda_node().reconfigure({wider, {}}), NodeRefused);
    EXPECT_EQ(node.data().online_backends(), 1u);
  }
  EXPECT_FALSE(node.cache().enabled());

  auto wider = backends;
  wider.push_back({second, 64ULL * 1024 * 1024, 0});
  store::CacheOptions cache;
  cache.path = cluster.dir() / "cache";
  cache.max_blocks = 64;
  node.dagda_node().reconfigure({wider, cache});
  EXPECT_EQ(node.data().online_backends(), 2u);
  EXPECT_TRUE(node.cache().enabled());
  EXPECT_THROW(store::StorageLock taken(second, cluster.ports().files()), std::exception);
  EXPECT_EQ(node.dagda_node().options().pool.backends.size(), 2u);
  uint64_t moved = 0;
  for (int pass = 0; pass < 32; ++pass) moved += node.run_maintenance_once().local.rebalance.objects;
  EXPECT_GT(moved, 0u);
  for (const auto& id : ids) EXPECT_TRUE(node.data().has(id));

  // Back again: the second disk's lock goes, and the cache is off.
  node.dagda_node().reconfigure({backends, {}});
  EXPECT_EQ(node.data().online_backends(), 1u);
  EXPECT_FALSE(node.cache().enabled());
  EXPECT_NO_THROW(store::StorageLock free_again(second, cluster.ports().files()));
}

// A reload naming one disk twice is refused before anything changes: no new root is
// locked and the node keeps what it had, as Node::reconfigure promises (the store map,
// pool gap 8).
TEST(NodeReconfigure, AReloadRefusedForADuplicateBackendChangesNothing) {
  Cluster cluster;
  auto& node = cluster.add("node", fast_link());
  cluster.start_all();
  const auto backends = node.dagda_node().options().pool.backends;
  const auto second = cluster.dir() / "second";
  std::filesystem::create_directories(second);
  auto twice = backends;
  twice.push_back({second, 64ULL * 1024 * 1024, 0});
  twice.push_back({second, 64ULL * 1024 * 1024, 0});
  EXPECT_THROW(node.dagda_node().reconfigure({twice, {}}), NodeRefused);
  EXPECT_EQ(node.data().online_backends(), 1u);
  EXPECT_EQ(node.dagda_node().options().pool.backends.size(), backends.size());
  // Not locked by the refused reload: another may take it.
  EXPECT_NO_THROW(store::StorageLock free(second, cluster.ports().files()));
}

// Macha's reload touches only the pool's locks (local_state.cpp:189-193 at f0597a4):
// a maintenance pass in progress does not hold it back (the store map, pool gap 4).
TEST(NodeReconfigure, AReloadDoesNotWaitForAMaintenancePassInProgress) {
  dannan::test::Gate gate;
  Cluster cluster;
  dannan::test::GateOpener opener(gate);
  auto armed = std::make_shared<std::atomic<bool>>(false);
  auto options = fast_link();
  options.maintenance.stage = [&gate, armed](std::string_view) {
    if (armed->exchange(false)) gate.enter_and_wait();
  };
  auto& node = cluster.add("node", options);
  cluster.start_all();
  const auto backends = node.dagda_node().options().pool.backends;

  armed->store(true);
  auto pass = std::async(std::launch::async, [&] { (void)node.run_maintenance_once(); });
  ASSERT_TRUE(gate.wait_for_entries(1, 10s));
  auto reload = std::async(std::launch::async, [&] { node.dagda_node().reconfigure({backends, {}}); });
  EXPECT_EQ(reload.wait_for(10s), std::future_status::ready) << "the reload waited for the maintenance pass";
  gate.open();
  ASSERT_EQ(pass.wait_for(60s), std::future_status::ready);
  pass.get();
  ASSERT_EQ(reload.wait_for(60s), std::future_status::ready);
  reload.get();
  EXPECT_EQ(node.data().online_backends(), 1u);
}

// Macha's test_replication_policy_change_on_restart: replication is taken at a
// restart and repair converges content to it, growing and shrinking.
TEST(NodeReconfigure, AReplicationPolicyChangesOnRestartAndRepairConverges) {
  auto one = fast_link();
  one.store.replication = 1;
  one.store.write_copies = 1;
  one.store.extent_size = 1024 * 1024;
  one.repair.extent_size = 1024 * 1024;
  Cluster cluster;
  auto& a = cluster.add("a", one);
  auto& b = cluster.add("b", one);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto input = test::pattern(128 * 1024);
  const auto id = a.store().put(input);
  ASSERT_TRUE(a.data().has(id) != b.data().has(id));

  const auto restart_with = [&](size_t replication) {
    b.stop();
    a.stop();
    for (auto* node : {&a, &b}) {
      node->options().store.replication = replication;
      node->options().store.metadata_write_copies = replication;
    }
    a.start();
    b.start();
    ASSERT_TRUE(cluster.converged());
    EXPECT_EQ(a.dagda_node().options().store.replication, replication);
  };
  test::TestProvider provider;
  provider.answer.data = {id};
  provider.answer.complete = true;
  const auto converge = [&](const std::function<bool()>& done) {
    for (auto* node : {&a, &b}) node->publish_inventory(provider);
    return test::wait_until(
        [&] {
          for (auto* node : {&a, &b}) (void)node->run_maintenance_once();
          return done();
        },
        30s);
  };

  restart_with(2);
  EXPECT_TRUE(converge([&] { return a.data().has(id) && b.data().has(id); }));

  // Back to one copy: what was written still reads, from either node.
  restart_with(1);
  for (auto* node : {&a, &b}) EXPECT_EQ(node->store().get(id), std::optional<store::Bytes>(input));
}

}  // namespace
}  // namespace dagda
