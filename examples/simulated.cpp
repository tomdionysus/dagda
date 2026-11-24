//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A store on each of three of Dannan's simulated nodes (dagda::test::SimStore): a register written
// on one node is read on another. The world moves only when the test steps it, so every call is
// the asynchronous form, its completion posted to the world's io, and the test steps the world
// with run_paced until the completion has run. A synchronous call would block the only thread
// that moves the world, and one that needs the network would never end.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "dagda/context.h"
#include "dagda/test/fixtures/sim_nodes.h"

namespace {

using dagda::Context;
using dannan::test::sim::NetworkFaults;
using dannan::test::sim::SimNodes;
using dannan::test::sim::World;

constexpr std::chrono::milliseconds deadline{10000};

dagda::store::Bytes bytes(std::string_view text) { return dagda::store::Bytes(text.begin(), text.end()); }

// One asynchronous call: `start` is given the world's executor and a completion; the world is
// stepped, paced to real time, until the completion has run. Empty if it never did.
template <class T, class Start>
std::optional<T> call(World& world, Start&& start) {
  auto result = std::make_shared<std::optional<T>>();
  start(world.io.get_executor(), [result](T value) { *result = std::move(value); });
  if (!dagda::test::run_paced(world, [&] { return result->has_value(); })) return std::nullopt;
  return *result;
}

// Every node's roster names every other node.
bool everyone_knows_everyone(SimNodes& nodes) {
  for (size_t i = 0; i < nodes.size(); ++i) {
    if (!nodes.up(i)) return false;
    const auto roster = nodes.node(i).context().nodes().active();
    for (size_t j = 0; j < nodes.size(); ++j)
      if (i != j && std::none_of(roster.begin(), roster.end(), [&](const auto& record) { return record.id == nodes.id(j); })) return false;
  }
  return true;
}

TEST(Example, Simulated) {
  // The world: one seed, its network delaying each message by up to 10 ms.
  World world(7);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  // Three nodes, not started yet, so the fixture can hook them first.
  SimNodes nodes(world, 3, faults, 0, 0, false);
  dagda::test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(dagda::test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));

  // The register space, opened on every node.
  dagda::heads::SpaceId space{};
  for (size_t i = 0; i < 3; ++i) {
    const auto opened = call<dagda::SpaceOpened>(
        world, [&](auto executor, auto done) { stores.api(i).registers().open("example/sim", Context::Registers::defaults(), deadline, executor, done); });
    ASSERT_TRUE(opened && opened->opened) << (opened ? opened->why : "never answered");
    space = opened->space;
  }

  // Node 0 writes.
  const auto written = call<dagda::RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(0).registers().commit(space, {dagda::heads::RegisterOp::put("greeting", bytes("hello"))}, deadline, executor, done);
  });
  ASSERT_TRUE(written);
  ASSERT_TRUE(written->mutation.finished) << written->mutation.why;

  // Node 2 reads. A register read answers the node's current view, so each attempt first makes a
  // converged read, which asks the peers holding the space for their heads; between attempts the
  // world runs on.
  bool seen = false;
  for (int attempt = 0; attempt < 200 && !seen; ++attempt) {
    (void)call<dagda::HeadReadEvidence>(
        world, [&](auto executor, auto done) { stores.api(2).heads().read(space, dagda::HeadRead::converged, deadline, executor, done); });
    const auto got =
        call<dagda::RegisterRead>(world, [&](auto executor, auto done) { stores.api(2).registers().get(space, "greeting", deadline, executor, done); });
    seen = got && got->finished && got->value && got->value->value == bytes("hello");
    if (!seen) dagda::test::run_paced(world, [] { return false; }, std::chrono::milliseconds(50));
  }
  EXPECT_TRUE(seen) << "node 2 never read node 0's register";
}

}  // namespace
