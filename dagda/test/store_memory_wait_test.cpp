//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A read's wait for the node's retained memory (the coordinator's order of 2026-12-27, after a
// live node whose background reads waited their whole bound, one after another, for memory that
// could not come): what can never fit is refused at once and by name, a wait ends on the release
// or the cancel and not on a poll, and a read holds no DATA credit while it waits for memory.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "dagda/store/distributed_store.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/store.h"

namespace dagda::store {
namespace {

using namespace std::chrono_literals;
using dannan::sched::FrameType;
using dannan::sched::WorkClass;
using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;
using test::pattern;
using test::wait_until;

using Leases = std::vector<dannan::sched::RetainedMemoryLedger::Lease>;

// Every byte `work` may hold on the node, held until the leases go.
Leases fill(ClusterNode& node, WorkClass work) {
  Leases held;
  for (int i = 0; i < 1 << 16; ++i) {
    auto lease = node.context().budget().reserve(work, 64 * 1024);
    if (!lease) break;
    held.push_back(std::move(*lease));
  }
  return held;
}

uint64_t waits(ClusterNode& node, WorkClass work) { return node.context().budget().stats().waits[static_cast<size_t>(work)]; }

// An extent larger than background work may ever hold on this node, though the node itself has the
// room: the read is refused at once, whatever deadline it was given, says that memory is why, and
// is counted and logged. Foreground, whose class can hold it, still reads.
TEST(StoreMemoryWait, AReadThatCanNeverFitItsClassIsRefusedAtOnceAndByName) {
  ClusterNodeOptions options;
  const uint64_t extent = options.store.extent_size;
  options.configure = [extent](dannan::NodeConfig& config) {
    config.control_reserve_bytes = 8ull << 20;
    config.foreground_reserve_bytes = extent;
    config.loader_reserve_bytes = 8ull << 20;
    config.reassembly_reserve_bytes = 2ull << 20;
    config.memory_bytes = (18ull << 20) + extent + extent / 2;
  };
  Cluster cluster;
  auto& node = cluster.add("node", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto bytes = pattern(64 * 1024, 21);
  const auto id = object_id(bytes);
  ASSERT_TRUE(node.data().put(id, bytes));

  ReadOptions background;
  background.frame = FrameType::speculative;
  background.deadline = 30s;
  const auto started = std::chrono::steady_clock::now();
  const auto refused = node.store().read(id, background);
  EXPECT_LT(std::chrono::steady_clock::now() - started, 10s);
  EXPECT_EQ(refused.object, nullptr);
  EXPECT_EQ(refused.end, ReadEnd::no_memory);
  EXPECT_EQ(node.store().read_memory_diagnostics().never_fits, 1u);
  EXPECT_TRUE(test::saw(node.log(), dannan::status::LogLevel::warn, "read refused: larger than its class of memory can ever hold"));

  ReadOptions playback;
  playback.frame = FrameType::foreground;
  playback.deadline = 30s;
  EXPECT_NE(node.store().read(id, playback).object, nullptr);
}

// A read whose class is full until its deadline says that memory is why: an operator who sees only
// a deadline looks at the network and the disk.
TEST(StoreMemoryWait, AReadEndedByAFullClassIsCountedAsWaitingForMemory) {
  Cluster cluster;
  auto& node = cluster.add("node");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto bytes = pattern(64 * 1024, 22);
  const auto id = object_id(bytes);
  ASSERT_TRUE(node.data().put(id, bytes));
  auto held = fill(node, WorkClass::loader);

  ReadOptions loading;
  loading.frame = FrameType::loader;
  loading.deadline = 300ms;
  const auto starved = node.store().read(id, loading);
  EXPECT_EQ(starved.object, nullptr);
  EXPECT_EQ(starved.end, ReadEnd::timed_out);
  EXPECT_EQ(node.store().read_memory_diagnostics().timed_out, 1u);
}

// One wait, ended by the release: a wait taken in slices joins the back of its class's queue at
// every slice, so a later asker is served first.
TEST(StoreMemoryWait, AWaitForMemoryIsOneWaitEndedByTheRelease) {
  Cluster cluster;
  auto& node = cluster.add("node");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto bytes = pattern(64 * 1024, 23);
  const auto id = object_id(bytes);
  ASSERT_TRUE(node.data().put(id, bytes));
  auto held = fill(node, WorkClass::loader);
  const auto before = waits(node, WorkClass::loader);

  ReadOptions loading;
  loading.frame = FrameType::loader;
  loading.deadline = 30s;
  auto reading = std::async(std::launch::async, [&] { return node.store().read(id, loading); });
  EXPECT_TRUE(wait_until([&] { return waits(node, WorkClass::loader) > before; }, 10s)) << "the read never waited for memory";
  EXPECT_EQ(reading.wait_for(500ms), std::future_status::timeout);
  held.clear();
  ASSERT_EQ(reading.wait_for(10s), std::future_status::ready);
  EXPECT_NE(reading.get().object, nullptr);
  EXPECT_EQ(waits(node, WorkClass::loader) - before, 1u);
}

// A cancel ends that one wait too, counted by the budget as a wait cancelled.
TEST(StoreMemoryWait, ACancelEndsTheOneWaitForMemory) {
  Cluster cluster;
  auto& node = cluster.add("node");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto bytes = pattern(64 * 1024, 24);
  const auto id = object_id(bytes);
  ASSERT_TRUE(node.data().put(id, bytes));
  auto held = fill(node, WorkClass::loader);
  const auto before = waits(node, WorkClass::loader);
  const auto cancelled_before = node.context().budget().stats().cancelled_waits;

  ReadOptions loading;
  loading.frame = FrameType::loader;
  loading.deadline = 30s;
  loading.cancelled = std::make_shared<std::atomic_bool>(false);
  auto reading = std::async(std::launch::async, [&] { return node.store().read(id, loading); });
  EXPECT_TRUE(wait_until([&] { return waits(node, WorkClass::loader) > before; }, 10s)) << "the read never waited for memory";
  EXPECT_EQ(reading.wait_for(500ms), std::future_status::timeout);
  *loading.cancelled = true;
  ASSERT_EQ(reading.wait_for(10s), std::future_status::ready);
  EXPECT_EQ(reading.get().end, ReadEnd::cancelled);
  EXPECT_EQ(waits(node, WorkClass::loader) - before, 1u);
  EXPECT_EQ(node.context().budget().stats().cancelled_waits - cancelled_before, 1u);
}

// Reads that wait for memory hold no DATA credit meanwhile: as many of them as background work has
// places would otherwise stop the background work that needs no buffer.
TEST(StoreMemoryWait, AReadWaitingForMemoryHoldsNoDataCredit) {
  ClusterNodeOptions options;
  options.background_concurrency = 2;
  Cluster cluster;
  auto& node = cluster.add("node", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto bytes = pattern(64 * 1024, 25);
  const auto id = object_id(bytes);
  ASSERT_TRUE(node.data().put(id, bytes));
  auto held = fill(node, WorkClass::loader);
  const auto before = waits(node, WorkClass::loader);

  ReadOptions loading;
  loading.frame = FrameType::loader;
  loading.deadline = 60s;
  std::vector<std::future<ReadResult>> reading;
  for (int i = 0; i < 2; ++i) reading.push_back(std::async(std::launch::async, [&] { return node.store().read(id, loading); }));
  EXPECT_TRUE(wait_until([&] { return waits(node, WorkClass::loader) >= before + 2; }, 10s)) << "the reads never waited for memory";
  auto other = std::async(std::launch::async, [&] { return node.credit()->acquire(DataWorkContext(FrameType::loader, 4096), 4096).has_value(); });
  EXPECT_EQ(other.wait_for(5s), std::future_status::ready) << "work that needs no buffer waited behind reads waiting for memory";
  held.clear();
  EXPECT_TRUE(other.get());
  for (auto& one : reading) EXPECT_NE(one.get().object, nullptr);
}

}  // namespace
}  // namespace dagda::store
