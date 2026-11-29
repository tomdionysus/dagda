//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The SimNodes fixture (0.5.0; the maintainer's ruling via Lir, 2026-11-23: functional runs
// now, exact replay later): a Dagda store on each of Dannan's simulated nodes, through the
// contract a hosted system holds. A register written on one node is read on the others; a
// node keeping no DATA backend opens and serves registers (Louhi's smallest node); a node whose
// restart lost its store comes back empty and catches up; a lease taken on one node is
// refused on another.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "dagda/context.h"
#include "dagda/test/fixtures/sim_nodes.h"

namespace dagda {
namespace {

using dannan::test::sim::NetworkFaults;
using dannan::test::sim::SimNodes;
using dannan::test::sim::Wipe;
using dannan::test::sim::World;

constexpr std::chrono::milliseconds deadline{10000};

store::Bytes bytes(std::string_view text) { return store::Bytes(text.begin(), text.end()); }

// One asynchronous call through the contract, its completion on the world's io, the world
// paced until it completes.
template <class T, class Call>
std::optional<T> call(World& world, Call&& start) {
  auto result = std::make_shared<std::optional<T>>();
  start(world.io.get_executor(), [result](T value) { *result = std::move(value); });
  if (!test::run_paced(world, [&] { return result->has_value(); })) return std::nullopt;
  return *result;
}

bool everyone_knows_everyone(SimNodes& nodes) {
  for (size_t i = 0; i < nodes.size(); ++i) {
    if (!nodes.up(i)) return false;
    const auto roster = nodes.node(i).context().nodes().active();
    for (size_t j = 0; j < nodes.size(); ++j)
      if (i != j && std::none_of(roster.begin(), roster.end(), [&](const auto& record) { return record.id == nodes.id(j); })) return false;
  }
  return true;
}

heads::SpaceId open_registers(World& world, test::SimStore& stores, size_t i) {
  const auto opened = call<SpaceOpened>(
      world, [&](auto executor, auto done) { stores.api(i).registers().open("test/sim", Context::Registers::defaults(), deadline, executor, done); });
  EXPECT_TRUE(opened && opened->opened) << (opened ? opened->why : "never answered");
  return opened ? opened->space : heads::SpaceId{};
}

std::optional<heads::Register> read(World& world, test::SimStore& stores, size_t i, const heads::SpaceId& space, std::string key) {
  const auto got = call<RegisterRead>(world, [&](auto executor, auto done) { stores.api(i).registers().get(space, key, deadline, executor, done); });
  return got && got->finished ? got->value : std::nullopt;
}

// Reads `key` on node `i` until it holds `value`, the world paced meanwhile: each attempt a
// converged read first, which asks the peers holding the space for their heads, as a host
// catching up does.
bool reads(World& world, test::SimStore& stores, size_t i, const heads::SpaceId& space, const std::string& key, const store::Bytes& value) {
  for (int attempt = 0; attempt < 200; ++attempt) {
    (void)call<HeadReadEvidence>(world, [&](auto executor, auto done) { stores.api(i).heads().read(space, HeadRead::converged, deadline, executor, done); });
    const auto found = read(world, stores, i, space, key);
    if (found && found->value == value) return true;
    test::run_paced(world, [] { return false; }, std::chrono::milliseconds(50));
  }
  return false;
}

TEST(SimStore, ARegisterWrittenOnOneNodeIsReadOnTheOthers) {
  World world(11);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  for (size_t i = 0; i < 3; ++i) ASSERT_TRUE(stores.up(i));

  // No node keeps a DATA backend: the smallest node, heads only, opens and serves registers.
  heads::SpaceId space;
  for (size_t i = 0; i < 3; ++i) space = open_registers(world, stores, i);

  const auto written = call<RegisterEvidence>(
      world, [&](auto executor, auto done) { stores.api(0).registers().commit(space, {heads::RegisterOp::put("k", bytes("v"))}, deadline, executor, done); });
  ASSERT_TRUE(written);
  ASSERT_TRUE(written->mutation.finished) << written->mutation.why;
  for (size_t i = 0; i < 3; ++i) EXPECT_TRUE(reads(world, stores, i, space, "k", bytes("v"))) << "node " << i << " never read it";
}

TEST(SimStore, ANodeWhoseRestartLostItsStoreComesBackEmptyAndCatchesUp) {
  World world(12);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 3; ++i) space = open_registers(world, stores, i);
  const auto written = call<RegisterEvidence>(
      world, [&](auto executor, auto done) { stores.api(0).registers().commit(space, {heads::RegisterOp::put("k", bytes("v"))}, deadline, executor, done); });
  ASSERT_TRUE(written && written->mutation.finished);
  ASSERT_TRUE(reads(world, stores, 2, space, "k", bytes("v")));

  nodes.restart(2, Wipe::store);
  ASSERT_TRUE(stores.up(2));
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  EXPECT_TRUE(std::filesystem::exists(stores.state(2))) << "the store opened again under the same path";
  (void)open_registers(world, stores, 2);
  EXPECT_TRUE(reads(world, stores, 2, space, "k", bytes("v"))) << "the emptied node never caught up";
}

TEST(SimStore, ALeaseTakenOnOneNodeIsRefusedOnAnother) {
  World world(13);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));

  const auto taken =
      call<lease::Acquisition>(world, [&](auto executor, auto done) { stores.api(0).leases().acquire("test", "writer", deadline, executor, done); });
  ASSERT_TRUE(taken);
  ASSERT_EQ(taken->outcome, lease::Acquisition::Outcome::taken) << taken->why;

  // Node 1 reads node 0's record (read waits on nothing; the space is opened on first use),
  // then its own acquire is refused while node 0 is present.
  ASSERT_TRUE(test::run_paced(world, [&] {
    const auto held = stores.api(1).leases().read("test", "writer");
    return held && held->holder == nodes.id(0);
  })) << "node 1 never read node 0's lease";
  const auto there =
      call<lease::Acquisition>(world, [&](auto executor, auto done) { stores.api(1).leases().acquire("test", "writer", deadline, executor, done); });
  ASSERT_TRUE(there);
  EXPECT_EQ(there->outcome, lease::Acquisition::Outcome::held_elsewhere) << there->why;
}

}  // namespace
}  // namespace dagda
