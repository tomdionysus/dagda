//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Three real nodes in a row: the ends take no connections and cannot be punched, so each reaches
// the other only through the middle one's relay. What is small goes on the CONTROL lane and
// object bodies on DATA, so a commit is answered while large copies cross the same relay.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

#include "dagda/context.h"
#include "dagda/test/fixtures/cluster.h"

namespace dagda {
namespace {

using namespace std::chrono_literals;
using dannan::net::Lane;
using dannan::net::Purpose;
using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;

// An object too large to be small, no two alike.
store::Bytes large(uint32_t n) {
  store::Bytes out(8 * 1024 * 1024);
  for (size_t i = 0; i < out.size(); ++i) out[i] = static_cast<uint8_t>((i * 31 + n * 7) >> 3);
  for (size_t i = 0; i < 4; ++i) out[i] = static_cast<uint8_t>(n >> (8 * i));
  return out;
}

TEST(ThreeInARow, ACommitCrossesTheRelayInsideItsDeadlineWhileLargeCopiesDo) {
  // A bulk case: a liveness bound that a loaded machine keeps.
  Cluster cluster(30s);
  // Each node's own maintenance takes what a peer committed, as in a running node.
  ClusterNodeOptions middle;
  middle.maintenance.automatic = true;
  middle.maintenance.interval = 25ms;
  middle.hosts_extents = false;
  middle.configure = [](dannan::NodeConfig& config) { config.relay = true; };
  auto& hub = cluster.add("middle", middle);
  ClusterNodeOptions end;
  end.maintenance = middle.maintenance;
  end.limit = 2ULL * 1024 * 1024 * 1024;
  end.store.replication = 2;
  end.store.write_copies = 2;
  end.configure = [&hub](dannan::NodeConfig& config) {
    config.inbound = dannan::reach::Inbound::no;
    config.path_class = dannan::membership::PathClass::relay_only;
    config.bootstrap = {{hub.host(), hub.port()}};
  };
  auto& a = cluster.add("a", end);
  auto& b = cluster.add("b", end);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  heads::SpaceId space;
  for (auto* node : {&hub, &a, &b}) {
    const auto opened = node->api().registers().open("test/in-a-row", Context::Registers::defaults(), 10s);
    ASSERT_TRUE(opened.opened) << opened.why;
    space = opened.space;
  }

  // Large copies from one end to the other, one after another, until the commits are done.
  std::atomic<bool> enough{false};
  std::atomic<uint32_t> copied{0};
  std::string refused;
  std::thread copies([&] {
    for (uint32_t n = 0; n < 200 && !enough; ++n) {
      WriteOptions write;
      write.ack_level = Durability::replicated;
      const auto evidence = a.api().objects().write(large(n), write, 60s);
      if (!evidence.met || !evidence.on(b.id())) {
        refused = "copy " + std::to_string(n) + " did not reach the other end";
        return;
      }
      ++copied;
    }
  });

  EXPECT_TRUE(test::wait_until([&] { return copied >= 1; }, 60s));
  const auto before = copied.load();
  const auto deadline = 5s;
  for (int i = 0; i < 20; ++i) {
    auto& from = i % 2 ? b : a;
    auto& to = i % 2 ? a : b;
    const auto key = "k" + std::to_string(i);
    const auto began = std::chrono::steady_clock::now();
    const auto put = from.api().registers().commit(space, {heads::RegisterOp::put(key, {1, 2, 3})}, deadline);
    EXPECT_TRUE(put.mutation.finished) << key << ": " << put.mutation.why;
    EXPECT_TRUE(test::wait_until(
        [&] {
          const auto found = to.api().registers().get(space, key, 1s);
          return found.finished && found.value;
        },
        deadline - std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began)))
        << key << " did not reach the other end inside its deadline";
  }
  // Or nothing crossed beside the commits and the case proved nothing.
  EXPECT_TRUE(test::wait_until([&] { return copied > before; }, 60s));
  enough = true;
  copies.join();
  EXPECT_EQ(refused, "");

  for (const auto lane : {Lane::control, Lane::data}) EXPECT_EQ(a.context().nodes().path(b.id(), lane), Purpose::relayed);
}

}  // namespace
}  // namespace dagda
