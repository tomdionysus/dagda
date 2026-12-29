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
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

#include "dagda/context.h"
#include "dagda/contract/shadow_claim.h"
#include "dagda/heads/exchange.h"
#include "dagda/heads/spaces.h"
#include "dagda/store/placement.h"
#include "dagda/test/fixtures/heads_space.h"
#include "dagda/test/fixtures/silent_peer.h"
#include "dagda/test/fixtures/sim_nodes.h"
#include "dannan/contract/hlc.h"
#include "dannan/encoding/base.h"
#include "dannan/test/fixtures/stepped_time.h"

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

// One call that blocks its caller, made on a thread of its own while this one paces the world.
template <class Call>
auto off_thread(World& world, Call start) {
  auto answer = std::async(std::launch::async, std::move(start));
  while (!test::run_paced(world, [&] { return answer.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }))
    ADD_FAILURE() << "the call has not answered in a minute";
  return answer.get();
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

// Whether each node sees every other as a holder of DATA: a claim and a placement ask only nodes
// whose extents advert has arrived, which may be after the node itself is known.
bool everyone_sees_the_holders(SimNodes& nodes) {
  if (!everyone_knows_everyone(nodes)) return false;
  for (size_t i = 0; i < nodes.size(); ++i)
    for (const auto& record : nodes.node(i).context().nodes().active())
      if (!record.adverts.contains(store::extents_advert)) return false;
  return true;
}

heads::SpaceId open_registers(World& world, test::SimStore& stores, size_t i, const std::string& name = "test/sim") {
  const auto opened = call<SpaceOpened>(
      world, [&](auto executor, auto done) { stores.api(i).registers().open(name, Context::Registers::defaults(), deadline, executor, done); });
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

// One converged read on node `i`; none if it never answered.
std::optional<HeadReadEvidence> converged(World& world, test::SimStore& stores, size_t i, const heads::SpaceId& space) {
  return call<HeadReadEvidence>(world, [&](auto executor, auto done) { stores.api(i).heads().read(space, HeadRead::converged, deadline, executor, done); });
}

// Whether node `i`'s record of node `j` says that `j` reads the keep-both form.
bool says_keep_both(SimNodes& nodes, size_t i, size_t j) {
  for (const auto& record : nodes.node(i).context().nodes().roster())
    if (record.id == nodes.id(j)) return (record.advert_u64(heads::forms_advert).value_or(0) & heads::forms_keep_both) != 0;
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

// The world is one thread's: the one that made the fixture. Stepped on another, what the nodes post
// to the world would touch it from there, or post itself again for ever; it says so by name instead.
TEST(SimStore, AWorldSteppedOffItsOwnThreadSaysSo) {
  World world(12);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));

  auto stepped = std::async(std::launch::async, [&]() -> std::string {
    try {
      (void)test::run_paced(world, [] { return false; }, std::chrono::seconds(5));
    } catch (const std::logic_error& error) {
      return error.what();
    }
    return "nothing was said";
  });
  EXPECT_NE(stepped.get().find("stepped on another thread"), std::string::npos);

  // Its own thread steps it on as before.
  EXPECT_FALSE(test::run_paced(world, [] { return false; }, std::chrono::milliseconds(50)));
}

// RegisterOptions::majority: a commit that finished outlives the node that made it, cut off at once;
// one that only its own node took is not finished, and says it stands there and at what version, so
// the host can write over it. After the heal the next commit finishes and the peers read it.
TEST(SimStore, AMajorityRegisterCommitOutlivesItsNodeAndOneCutOffSaysItStandsHereAlone) {
  World world(37);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  auto options = Context::Registers::defaults();
  options.majority = true;
  heads::SpaceId space;
  for (size_t i = 0; i < 3; ++i) {
    const auto opened = call<SpaceOpened>(
        world, [&](auto executor, auto done) { stores.api(i).registers().open("test/majority-registers", options, deadline, executor, done); });
    ASSERT_TRUE(opened && opened->opened) << (opened ? opened->why : "never answered");
    space = opened->space;
  }
  const auto put = [&](const char* value, heads::RegisterExpect expect = {}) {
    return call<RegisterEvidence>(world, [&](auto executor, auto done) {
      stores.api(0).registers().commit(space, {heads::RegisterOp::put("k", bytes(value), {}, {}, expect)}, deadline, executor, done);
    });
  };

  const auto first = put("first");
  nodes.network().partition({{0}, {1, 2}});
  ASSERT_TRUE(first && first->mutation.finished) << (first ? first->mutation.why : "never answered");
  EXPECT_FALSE(first->mutation.short_of_majority);
  EXPECT_TRUE(reads(world, stores, 1, space, "k", bytes("first")) || reads(world, stores, 2, space, "k", bytes("first")))
      << "a finished majority commit was lost with its node";
  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  for (size_t i = 0; i < 3; ++i) ASSERT_TRUE(reads(world, stores, i, space, "k", bytes("first")));

  // At once after the cut, so node 0 still counts all three as active.
  nodes.network().partition({{0}, {1, 2}});
  const auto alone = put("alone");
  ASSERT_TRUE(alone) << "never answered";
  EXPECT_FALSE(alone->mutation.finished);
  ASSERT_TRUE(alone->mutation.short_of_majority) << alone->mutation.why;
  EXPECT_EQ(alone->mutation.held, 1u);
  EXPECT_EQ(alone->mutation.needed, 2u);
  EXPECT_TRUE(alone->mutation.outcome);
  ASSERT_TRUE(alone->written.contains("k"));
  const auto here = read(world, stores, 0, space, "k");
  ASSERT_TRUE(here);
  EXPECT_EQ(here->value, bytes("alone"));
  EXPECT_EQ(here->version(), alone->written.at("k"));

  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto over = put("over", heads::RegisterExpect::at(alone->written.at("k")));
  ASSERT_TRUE(over && over->mutation.finished) << (over ? over->mutation.why : "never answered");
  for (size_t i = 1; i < 3; ++i) EXPECT_TRUE(reads(world, stores, i, space, "k", bytes("over"))) << "node " << i << " never read it";
}

// Three nodes in a row, the ends never connected: what one end commits reaches the other by the
// middle node's maintenance alone. Each end reads only its own current view, which asks no peer.
// Node 0 is the middle: the others bootstrap from it.
TEST(SimStore, ACommitAtOneEndOfThreeNodesInARowReachesTheOther) {
  World world(41);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.maintenance = true;
  test::SimStore stores(nodes, options);
  nodes.network().block(1, 2);
  nodes.network().block(2, 1);
  nodes.start_all();
  const auto knows = [&](size_t i, size_t j) {
    const auto roster = nodes.node(i).context().nodes().active();
    return std::any_of(roster.begin(), roster.end(), [&](const auto& record) { return record.id == nodes.id(j); });
  };
  ASSERT_TRUE(test::run_paced(world, [&] { return knows(0, 1) && knows(1, 0) && knows(0, 2) && knows(2, 0); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 3; ++i) space = open_registers(world, stores, i, "test/in-a-row");

  for (const auto& [from, to] : {std::pair<size_t, size_t>{1, 2}, std::pair<size_t, size_t>{2, 1}}) {
    const auto key = "from " + std::to_string(from);
    const auto put = call<RegisterEvidence>(world, [&, sender = from](auto executor, auto done) {
      stores.api(sender).registers().commit(space, {heads::RegisterOp::put(key, bytes("v"))}, deadline, executor, done);
    });
    ASSERT_TRUE(put && put->mutation.finished) << (put ? put->mutation.why : "never answered");
    bool held = false;
    for (int step = 0; step < 300 && !held; ++step) {
      test::run_paced(world, [] { return false; }, std::chrono::milliseconds(100));
      const auto found = read(world, stores, to, space, key);
      held = found && found->value == bytes("v");
    }
    EXPECT_TRUE(held) << "node " << to << " never held what node " << from << " committed";
  }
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

// A lease's majority is of the cluster's agreed members, not of the nodes a node can still hear
// (the maintainer, 2026-12-21): after a split both sides drop the other from their roster, and a
// count of what is left would let each side take the same lease.

// Every node knows every other, and has it in its agreed members.
bool everyone_is_a_member(SimNodes& nodes) {
  if (!everyone_knows_everyone(nodes)) return false;
  for (size_t i = 0; i < nodes.size(); ++i)
    if (nodes.node(i).context().nodes().members().size() != nodes.size()) return false;
  return true;
}

// Paces the world until node `i`'s roster holds `count` nodes, itself included.
bool roster_falls_to(World& world, SimNodes& nodes, size_t i, size_t count) {
  return test::run_paced(world, [&] { return nodes.node(i).context().nodes().active().size() == count; }, std::chrono::seconds(120));
}

std::optional<lease::Acquisition> acquire(World& world, test::SimStore& stores, size_t i, const std::string& name) {
  return call<lease::Acquisition>(world, [&](auto executor, auto done) { stores.api(i).leases().acquire("test", name, deadline, executor, done); });
}

// "Kept, not yet safe" (the maintainer, 2026-12-23): a register commit that stands says how many nodes
// were seen to hold it, how many its answer needed and how many members the cluster has, whether it
// finished or not and whether its space asks for a majority or not. A node cut off long enough to count
// itself alone keeps the write on its own disk and says 1 of 3: no answer claims more than is true.
TEST(SimStore, ARegisterCommitSaysHowManyNodesHoldItAndOfHowManyMembers) {
  World world(67);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_is_a_member(nodes); }));
  auto asking = Context::Registers::defaults();
  asking.majority = true;
  heads::SpaceId majority;
  heads::SpaceId plain;
  for (size_t i = 0; i < 3; ++i) {
    const auto first =
        call<SpaceOpened>(world, [&](auto executor, auto done) { stores.api(i).registers().open("test/evidence-majority", asking, deadline, executor, done); });
    ASSERT_TRUE(first && first->opened) << (first ? first->why : "never answered");
    majority = first->space;
    const auto second = call<SpaceOpened>(world, [&](auto executor, auto done) {
      stores.api(i).registers().open("test/evidence-plain", Context::Registers::defaults(), deadline, executor, done);
    });
    ASSERT_TRUE(second && second->opened) << (second ? second->why : "never answered");
    plain = second->space;
  }
  const auto put = [&](const heads::SpaceId& space, const char* value) {
    return call<RegisterEvidence>(world, [&](auto executor, auto done) {
      stores.api(0).registers().commit(space, {heads::RegisterOp::put("k", bytes(value))}, deadline, executor, done);
    });
  };

  // The cluster whole: a majority of three was needed and seen, and the answer says of how many.
  const auto whole = put(majority, "whole");
  ASSERT_TRUE(whole && whole->mutation.finished) << (whole ? whole->mutation.why : "never answered");
  EXPECT_GE(whole->mutation.held, 2u);
  EXPECT_LE(whole->mutation.held, 3u);
  EXPECT_EQ(whole->mutation.needed, 2u);
  EXPECT_EQ(whole->mutation.members, 3u);

  // No majority asked: this node's disk is all the answer needed, and all it saw hold the commit.
  const auto unasked = put(plain, "unasked");
  ASSERT_TRUE(unasked && unasked->mutation.finished) << (unasked ? unasked->mutation.why : "never answered");
  EXPECT_EQ(unasked->mutation.held, 1u);
  EXPECT_EQ(unasked->mutation.needed, 1u);
  EXPECT_EQ(unasked->mutation.members, 3u);

  // One member gone and counted gone: two of the three agreed members are still a majority, and say so.
  nodes.network().partition({{0, 1}, {2}});
  ASSERT_TRUE(roster_falls_to(world, nodes, 0, 2)) << "node 0 still lists the node it is cut off from";
  const auto two = put(majority, "two");
  ASSERT_TRUE(two && two->mutation.finished) << (two ? two->mutation.why : "never answered");
  EXPECT_EQ(two->mutation.held, 2u);
  EXPECT_EQ(two->mutation.needed, 2u);
  EXPECT_EQ(two->mutation.members, 3u);

  // Cut off from the last peer at once, before the roster says so: it stands here, short, 1 of 3.
  nodes.network().partition({{0}, {1, 2}});
  const auto cut = put(majority, "cut");
  ASSERT_TRUE(cut) << "never answered";
  ASSERT_TRUE(cut->mutation.short_of_majority) << cut->mutation.why;
  EXPECT_EQ(cut->mutation.held, 1u);
  EXPECT_EQ(cut->mutation.needed, 2u);
  EXPECT_EQ(cut->mutation.members, 3u);

  // Cut off long enough to count itself alone. A majority is of the agreed members, never of the nodes
  // in reach (the maintainer, 2026-12-24: "Count the agreed members"): the write is kept, and the answer
  // is short of majority, one disk of the two needed, of three members.
  ASSERT_TRUE(roster_falls_to(world, nodes, 0, 1)) << "node 0 still lists the nodes it is cut off from";
  const auto alone = put(majority, "alone");
  ASSERT_TRUE(alone) << "never answered";
  ASSERT_TRUE(alone->mutation.outcome) << alone->mutation.why;
  EXPECT_TRUE(alone->mutation.short_of_majority) << alone->mutation.why;
  EXPECT_FALSE(alone->mutation.finished);
  EXPECT_EQ(alone->mutation.held, 1u);
  EXPECT_EQ(alone->mutation.needed, 2u);
  EXPECT_EQ(alone->mutation.members, 3u);
  const auto alone_plain = put(plain, "alone");
  ASSERT_TRUE(alone_plain) << "never answered";
  ASSERT_TRUE(alone_plain->mutation.outcome) << alone_plain->mutation.why;
  EXPECT_EQ(alone_plain->mutation.held, 1u);
  EXPECT_EQ(alone_plain->mutation.needed, 1u);
  EXPECT_EQ(alone_plain->mutation.members, 3u);
}

// Three nodes with a register space that asks for a majority open on each; empty when any is not.
std::optional<heads::SpaceId> majority_registers(World& world, SimNodes& nodes, test::SimStore& stores, const std::string& name) {
  nodes.start_all();
  if (!test::run_paced(world, [&] { return everyone_is_a_member(nodes); })) return std::nullopt;
  auto options = Context::Registers::defaults();
  options.majority = true;
  std::optional<heads::SpaceId> space;
  for (size_t i = 0; i < nodes.size(); ++i) {
    const auto opened = call<SpaceOpened>(world, [&](auto executor, auto done) { stores.api(i).registers().open(name, options, deadline, executor, done); });
    if (!opened || !opened->opened) return std::nullopt;
    space = opened->space;
  }
  return space;
}

std::vector<heads::NodeId> in_order(std::vector<heads::NodeId> ids) {
  std::sort(ids.begin(), ids.end());
  return ids;
}

// A commit short of its majority says which members were not seen to hold it, and whether they were
// asked. Those this node no longer counts active were sent nothing.
TEST(SimStore, AShortCommitNamesTheMembersItWasNotOfferedTo) {
  World world(71);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  const auto space = majority_registers(world, nodes, stores, "test/not-offered");
  ASSERT_TRUE(space);
  const auto put = [&](const char* value) {
    return call<RegisterEvidence>(world, [&](auto executor, auto done) {
      stores.api(0).registers().commit(*space, {heads::RegisterOp::put("k", bytes(value))}, deadline, executor, done);
    });
  };

  // One away, and a majority without it: finished, and it names nobody.
  nodes.network().partition({{0, 1}, {2}});
  ASSERT_TRUE(roster_falls_to(world, nodes, 0, 2)) << "node 0 still lists the node it is cut off from";
  const auto two = put("two");
  ASSERT_TRUE(two && two->mutation.finished) << (two ? two->mutation.why : "never answered");
  EXPECT_TRUE(two->mutation.not_offered.empty());
  EXPECT_TRUE(two->mutation.unconfirmed.empty());

  nodes.network().partition({{0}, {1, 2}});
  ASSERT_TRUE(roster_falls_to(world, nodes, 0, 1)) << "node 0 still lists the nodes it is cut off from";
  const auto alone = put("alone");
  ASSERT_TRUE(alone) << "never answered";
  ASSERT_TRUE(alone->mutation.short_of_majority) << alone->mutation.why;
  EXPECT_EQ(alone->mutation.not_offered, in_order({nodes.id(1), nodes.id(2)}));
  EXPECT_TRUE(alone->mutation.unconfirmed.empty());
}

// Those it still counts active were offered the commit, and one that did not answer is named apart
// from one that was not asked.
TEST(SimStore, AShortCommitNamesTheMembersThatDidNotConfirmIt) {
  World world(73);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  const auto space = majority_registers(world, nodes, stores, "test/unconfirmed");
  ASSERT_TRUE(space);
  const auto put = [&](const char* value) {
    return call<RegisterEvidence>(world, [&](auto executor, auto done) {
      stores.api(0).registers().commit(*space, {heads::RegisterOp::put("k", bytes(value))}, deadline, executor, done);
    });
  };
  nodes.network().partition({{0, 1}, {2}});
  ASSERT_TRUE(roster_falls_to(world, nodes, 0, 2)) << "node 0 still lists the node it is cut off from";
  // The first commit on a founded space reads the peers, and the roster would fall while it waited
  // for them. One made on a commit asks nobody before its offer.
  const auto first = put("first");
  ASSERT_TRUE(first && first->mutation.finished) << (first ? first->mutation.why : "never answered");

  // Cut off from the last peer at once, before the roster says so.
  nodes.network().partition({{0}, {1, 2}});
  const auto cut = put("cut");
  ASSERT_TRUE(cut) << "never answered";
  ASSERT_TRUE(cut->mutation.short_of_majority) << cut->mutation.why;
  EXPECT_EQ(cut->mutation.unconfirmed, std::vector<heads::NodeId>{nodes.id(1)});
  EXPECT_EQ(cut->mutation.not_offered, std::vector<heads::NodeId>{nodes.id(2)});
  EXPECT_EQ(cut->mutation.held + cut->mutation.unconfirmed.size() + cut->mutation.not_offered.size(), cut->mutation.members);
}

TEST(SimStore, ANodeCutOffAloneTakesNoLeaseAndTheLargerSideDoes) {
  World world(51);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_is_a_member(nodes); }));

  nodes.network().partition({{0}, {1, 2}});
  ASSERT_TRUE(roster_falls_to(world, nodes, 0, 1)) << "node 0 still lists the nodes it is cut off from";
  ASSERT_TRUE(roster_falls_to(world, nodes, 1, 2)) << "node 1 still lists node 0";

  const auto alone = acquire(world, stores, 0, "writer");
  ASSERT_TRUE(alone) << "never answered";
  EXPECT_EQ(alone->outcome, lease::Acquisition::Outcome::failed) << lease::outcome_name(alone->outcome) << ": " << alone->why;
  EXPECT_FALSE(stores.api(0).leases().read("test", "writer")) << "a refused claim was written";

  const auto larger = acquire(world, stores, 1, "writer");
  ASSERT_TRUE(larger) << "never answered";
  EXPECT_EQ(larger->outcome, lease::Acquisition::Outcome::taken) << lease::outcome_name(larger->outcome) << ": " << larger->why;
  nodes.network().heal();
}

// Neither half of an even split is a majority, so neither takes it.
TEST(SimStore, NeitherHalfOfAnEvenSplitTakesALease) {
  World world(52);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 4, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_is_a_member(nodes); }));

  nodes.network().partition({{0, 1}, {2, 3}});
  for (size_t i = 0; i < 4; ++i) ASSERT_TRUE(roster_falls_to(world, nodes, i, 2)) << "node " << i << " still lists the other half";
  for (const size_t i : {size_t{0}, size_t{2}}) {
    const auto half = acquire(world, stores, i, "writer");
    ASSERT_TRUE(half) << "node " << i << " never answered";
    EXPECT_EQ(half->outcome, lease::Acquisition::Outcome::failed) << "node " << i << " " << lease::outcome_name(half->outcome) << ": " << half->why;
  }
  nodes.network().heal();
}

// The cost, and its way out: with one of two members gone no lease is taken, until an operator
// retires the one that has gone for good.
TEST(SimStore, OneOfTwoMembersTakesALeaseOnlyOnceTheOtherIsRetired) {
  World world(53);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_is_a_member(nodes); }));

  nodes.network().partition({{0}, {1}});
  ASSERT_TRUE(roster_falls_to(world, nodes, 0, 1)) << "node 0 still lists node 1";
  const auto before = acquire(world, stores, 0, "writer");
  ASSERT_TRUE(before) << "never answered";
  EXPECT_EQ(before->outcome, lease::Acquisition::Outcome::failed) << lease::outcome_name(before->outcome) << ": " << before->why;

  ASSERT_TRUE(nodes.node(0).context().nodes().retire(nodes.id(1)));
  const auto after = acquire(world, stores, 0, "writer");
  ASSERT_TRUE(after) << "never answered";
  EXPECT_EQ(after->outcome, lease::Acquisition::Outcome::taken) << lease::outcome_name(after->outcome) << ": " << after->why;
}

// A host's own majority space counts the agreed members as the lease space does (the maintainer,
// 2026-12-24: "Count the agreed members"; until then it counted the active nodes, and this case said
// so). A node long cut off keeps its commit and answers short of a majority; the larger side finishes;
// and the count follows the members: with the node that has gone retired, two of two are needed.
TEST(SimStore, AMajorityRegisterSpaceCountsTheAgreedMembersAndFollowsARetirement) {
  World world(54);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_is_a_member(nodes); }));
  auto options = Context::Registers::defaults();
  options.majority = true;
  heads::SpaceId space;
  for (size_t i = 0; i < 3; ++i) {
    const auto opened =
        call<SpaceOpened>(world, [&](auto executor, auto done) { stores.api(i).registers().open("test/active-majority", options, deadline, executor, done); });
    ASSERT_TRUE(opened && opened->opened) << (opened ? opened->why : "never answered");
    space = opened->space;
  }
  const auto put = [&](size_t i, const char* key) {
    return call<RegisterEvidence>(
        world, [&](auto executor, auto done) { stores.api(i).registers().commit(space, {heads::RegisterOp::put(key, bytes("v"))}, deadline, executor, done); });
  };

  nodes.network().partition({{0}, {1, 2}});
  ASSERT_TRUE(roster_falls_to(world, nodes, 0, 1)) << "node 0 still lists the nodes it is cut off from";
  ASSERT_TRUE(roster_falls_to(world, nodes, 1, 2)) << "node 1 still lists node 0";

  const auto alone = put(0, "alone");
  ASSERT_TRUE(alone) << "never answered";
  ASSERT_TRUE(alone->mutation.outcome) << alone->mutation.why;
  EXPECT_FALSE(alone->mutation.finished) << "one node of three finished a majority commit";
  EXPECT_TRUE(alone->mutation.short_of_majority) << alone->mutation.why;
  EXPECT_EQ(alone->mutation.held, 1u);
  EXPECT_EQ(alone->mutation.needed, 2u);
  EXPECT_EQ(alone->mutation.members, 3u);

  const auto larger = put(1, "larger");
  ASSERT_TRUE(larger) << "never answered";
  EXPECT_TRUE(larger->mutation.finished) << larger->mutation.why;
  EXPECT_EQ(larger->mutation.held, 2u);
  EXPECT_EQ(larger->mutation.needed, 2u);
  EXPECT_EQ(larger->mutation.members, 3u);

  ASSERT_TRUE(nodes.node(1).context().nodes().retire(nodes.id(0)));
  const auto after = put(1, "after");
  ASSERT_TRUE(after) << "never answered";
  EXPECT_TRUE(after->mutation.finished) << after->mutation.why;
  EXPECT_EQ(after->mutation.held, 2u);
  EXPECT_EQ(after->mutation.needed, 2u);
  EXPECT_EQ(after->mutation.members, 2u);
}

// A register space's hybrid clock on a wall the case moves, in place of the node's.
struct SteppedHlc {
  struct Ceiling final : dannan::contract::HlcCeiling {
    uint64_t value = 0;
    uint64_t load() override { return value; }
    void raise(uint64_t unix_ms) override { value = unix_ms; }
  };
  dannan::test::SteppedWall wall;
  Ceiling ceiling;
  dannan::contract::HybridClock clock;
  explicit SteppedHlc(uint64_t start_ms) : wall(start_ms), clock(wall, ceiling, std::chrono::seconds(5)) {}
};

// Keep-both's test 19: a head refused by HLC admission is merged once the wall passes its
// stamp, its write the value or a sibling. Node 0's space stamps a minute ahead of the others';
// cut off, it and node 1 each put the key. At the heal node 1 refuses node 0's head and keeps
// its own value alone; once its wall has passed the stamp it takes the head, and the key holds
// both writes, never node 0's dropped.
TEST(SimStore, AKeepBothHeadRefusedByAdmissionIsMergedOnceTheWallPassesItsStamp) {
  constexpr uint64_t start = 1793700000000ull;  // Behind the real wall: no node calls its own head ahead.
  std::vector<std::unique_ptr<SteppedHlc>> clocks;
  clocks.push_back(std::make_unique<SteppedHlc>(start + 60'000));
  clocks.push_back(std::make_unique<SteppedHlc>(start));
  clocks.push_back(std::make_unique<SteppedHlc>(start));
  World world(63);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  // The retry is maintenance's, with no event to wake it: the nodes run their own passes.
  test::SimStoreOptions store_options;
  store_options.maintenance = true;
  test::SimStore stores(nodes, store_options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_is_a_member(nodes); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 3; ++i) {
    auto options = Context::Registers::defaults();
    options.hlc = &clocks[i]->clock;
    const auto opened =
        call<SpaceOpened>(world, [&](auto executor, auto done) { stores.api(i).registers().open("test/admitted-later", options, deadline, executor, done); });
    ASSERT_TRUE(opened && opened->opened) << (opened ? opened->why : "never answered");
    space = opened->space;
  }
  const auto commit = [&](size_t node, heads::RegisterOp op) {
    return call<RegisterEvidence>(world,
                                  [&](auto executor, auto done) { stores.api(node).registers().commit(space, {std::move(op)}, deadline, executor, done); });
  };
  const auto read = [&](size_t node) {
    return call<RegisterRead>(world, [&](auto executor, auto done) { stores.api(node).registers().get(space, "k", deadline, executor, done); });
  };
  const auto holds = [](const std::optional<RegisterRead>& got, const std::vector<uint8_t>& value) {
    return got && got->finished &&
           ((got->value && got->value->value == value) ||
            std::any_of(got->siblings.begin(), got->siblings.end(), [&](const auto& sibling) { return sibling.value == value; }));
  };

  nodes.network().partition({{0}, {1, 2}});
  ASSERT_TRUE(roster_falls_to(world, nodes, 0, 1)) << "node 0 still lists the pair";
  ASSERT_TRUE(roster_falls_to(world, nodes, 1, 2)) << "node 1 still lists node 0";
  const auto ahead = commit(0, heads::RegisterOp::put("k", bytes("ahead")));
  ASSERT_TRUE(ahead && ahead->mutation.finished) << (ahead ? ahead->mutation.why : "never answered");
  const auto here = commit(1, heads::RegisterOp::put("k", bytes("here")));
  ASSERT_TRUE(here && here->mutation.finished) << (here ? here->mutation.why : "never answered");

  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto healed_at = world.now_ms();
  while (world.now_ms() - healed_at < 5000) test::run_paced(world, [] { return false; }, std::chrono::milliseconds(100));
  const auto refused = read(1);
  ASSERT_TRUE(refused && refused->finished);
  EXPECT_FALSE(holds(refused, bytes("ahead"))) << "node 1 took a head stamped a minute past its wall";
  EXPECT_TRUE(holds(refused, bytes("here")));

  // What each node held, for a failure: its heads, how its exchange stood and its clock's refusals.
  const auto evidence = [&] {
    std::string out;
    for (size_t i = 0; i < 3; ++i) {
      const auto held = stores.api(i).heads().heads(space);
      out += "\nnode " + std::to_string(i) + ": known=" + std::to_string(held.known) + " preferred=" + std::to_string(held.report.preferred.generation) +
             " usable=";
      for (const auto& head : held.report.usable) out += std::to_string(head.generation) + ":" + dannan::encoding::hex(head.hash.bytes).substr(0, 8) + " ";
      out += "stable=" + std::to_string(held.status.stable) + " holders=" + std::to_string(held.status.head_holders) + "/" +
             std::to_string(held.status.head_present) + " recovery=" + std::to_string(held.report.recovery_required) +
             " not_merged=" + std::to_string(clocks[i]->clock.stats().not_merged) + " events=" + std::to_string(held.convergence.events_received) +
             " runs=" + std::to_string(held.convergence.runs_scheduled) + "/" + std::to_string(held.convergence.runs_completed) +
             " epoch=" + std::to_string(held.convergence.requested_epoch) + "/" + std::to_string(held.convergence.completed_epoch) +
             " latest=" + std::to_string(held.convergence.latest_generation) + " scheduled=" + std::to_string(held.convergence.scheduled);
    }
    return out;
  };
  const auto before_the_wall = evidence();
  clocks[1]->wall.advance(std::chrono::milliseconds(61'000));
  clocks[2]->wall.advance(std::chrono::milliseconds(61'000));
  std::optional<RegisterRead> got;
  const auto passed_at = world.now_ms();
  while (world.now_ms() - passed_at < 90'000) {
    got = read(1);
    if (holds(got, bytes("ahead"))) break;
    test::run_paced(world, [] { return false; }, std::chrono::milliseconds(500));
  }
  ASSERT_TRUE(holds(got, bytes("ahead"))) << "node 1 never took node 0's head once its wall passed the stamp\nbefore the wall moved:" << before_the_wall
                                          << "\nat the end:" << evidence();
  EXPECT_TRUE(holds(got, bytes("here"))) << "node 1's own write was dropped at the merge";
  EXPECT_EQ(got->siblings.size(), 1u) << "the two writes are the value and one sibling";
}

// Keep-both's test 12: a tombstone past its window is not swept while a member is away. Node 2
// is cut off; the pair removes a key, waits past the window and writes again, which would sweep
// it; node 2 puts the key, never having seen the remove. At the heal both are kept, the put and
// the remove, one the value and the other its sibling. Swept, the put would come back alone.
TEST(SimStore, AKeepBothTombstonePastItsWindowIsNotSweptWhileAMemberIsAway) {
  World world(62);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_is_a_member(nodes); }));
  auto options = Context::Registers::defaults();
  options.form.tombstones = heads::TombstonePolicy::within(std::chrono::seconds(2));
  heads::SpaceId space;
  for (size_t i = 0; i < 3; ++i) {
    const auto opened =
        call<SpaceOpened>(world, [&](auto executor, auto done) { stores.api(i).registers().open("test/sweep-waits", options, deadline, executor, done); });
    ASSERT_TRUE(opened && opened->opened) << (opened ? opened->why : "never answered");
    space = opened->space;
  }
  const auto commit = [&](size_t node, heads::RegisterOp op) {
    return call<RegisterEvidence>(world,
                                  [&](auto executor, auto done) { stores.api(node).registers().commit(space, {std::move(op)}, deadline, executor, done); });
  };
  const auto before = commit(0, heads::RegisterOp::put("k", bytes("before")));
  ASSERT_TRUE(before && before->mutation.finished) << (before ? before->mutation.why : "never answered");
  for (size_t i = 0; i < 3; ++i) ASSERT_TRUE(reads(world, stores, i, space, "k", bytes("before"))) << "node " << i;

  nodes.network().partition({{2}, {0, 1}});
  ASSERT_TRUE(roster_falls_to(world, nodes, 0, 2)) << "node 0 still lists node 2";
  ASSERT_TRUE(roster_falls_to(world, nodes, 2, 1)) << "node 2 still lists the pair";
  const auto removed = commit(0, heads::RegisterOp::remove("k"));
  ASSERT_TRUE(removed && removed->mutation.finished) << (removed ? removed->mutation.why : "never answered");
  const auto removed_at = world.now_ms();
  while (world.now_ms() - removed_at < 4000) test::run_paced(world, [] { return false; }, std::chrono::milliseconds(100));
  const auto later = commit(0, heads::RegisterOp::put("other", bytes("o")));
  ASSERT_TRUE(later && later->mutation.finished) << (later ? later->mutation.why : "never answered");
  const auto theirs = commit(2, heads::RegisterOp::put("k", bytes("theirs")));
  ASSERT_TRUE(theirs && theirs->mutation.finished) << (theirs ? theirs->mutation.why : "never answered");

  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  std::optional<RegisterRead> got;
  for (int attempt = 0; attempt < 200; ++attempt) {
    (void)call<HeadReadEvidence>(world, [&](auto executor, auto done) { stores.api(0).heads().read(space, HeadRead::converged, deadline, executor, done); });
    got = call<RegisterRead>(world, [&](auto executor, auto done) { stores.api(0).registers().get(space, "k", deadline, executor, done); });
    const bool put_seen = got && got->finished &&
                          ((got->value && got->value->value == bytes("theirs")) ||
                           std::any_of(got->siblings.begin(), got->siblings.end(), [](const auto& sibling) { return sibling.value == bytes("theirs"); }));
    if (put_seen) break;
    test::run_paced(world, [] { return false; }, std::chrono::milliseconds(50));
  }
  ASSERT_TRUE(got && got->finished) << "node 0 never read the key";
  // The greater of the two is the value, whichever it is; the remove kept beside the put either way.
  ASSERT_EQ(got->siblings.size(), 1u) << "the remove was swept while node 2 was away, and the put came back alone";
  const auto& sibling = got->siblings.front();
  if (sibling.tombstone) {
    ASSERT_TRUE(got->value);
    EXPECT_EQ(got->value->value, bytes("theirs"));
  } else {
    EXPECT_EQ(sibling.value, bytes("theirs"));
    EXPECT_TRUE(!got->value || got->value->tombstone);
  }
}

// A long split with the same key written on both sides (the maintainer, 2026-12-23: "Kept, not
// yet safe"; nothing dropped at the heal). Three nodes, a majority register space, node 0 cut off
// from the pair until each side's roster holds only its own nodes. Each side then changes the same
// key on the condition that it still holds the version all three last agreed. The pair's commit
// finishes, 2 held of 2 needed; node 0's is kept and answered short, 1 held of 2. Once healed,
// every node holds both: each reads the same one value for the key, with the other beside it as
// its sibling, and neither is read nowhere. Before 0.9.0 the heal kept the greater and dropped the
// other without a word (this case as it was written first, 2026-12-23).
// With restart, keep-both's test 6: node 0 is then cut off and restarted between the heal and any
// settle, and reads the same value and sibling from its own disk.
void a_long_split_keeps_both(bool restart) {
  World world(61);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_is_a_member(nodes); }));
  auto options = Context::Registers::defaults();
  options.majority = true;
  heads::SpaceId space;
  for (size_t i = 0; i < 3; ++i) {
    const auto opened =
        call<SpaceOpened>(world, [&](auto executor, auto done) { stores.api(i).registers().open("test/split-keeps-both", options, deadline, executor, done); });
    ASSERT_TRUE(opened && opened->opened) << (opened ? opened->why : "never answered");
    space = opened->space;
  }
  const auto put = [&](size_t node, const std::string& key, const char* value, heads::RegisterExpect expect = {}) {
    return call<RegisterEvidence>(world, [&](auto executor, auto done) {
      stores.api(node).registers().commit(space, {heads::RegisterOp::put(key, bytes(value), {}, {}, expect)}, deadline, executor, done);
    });
  };

  const auto before = put(0, "k", "before");
  ASSERT_TRUE(before && before->mutation.finished) << (before ? before->mutation.why : "never answered");
  ASSERT_TRUE(before->written.contains("k"));
  const auto agreed_version = before->written.at("k");
  for (size_t i = 0; i < 3; ++i) ASSERT_TRUE(reads(world, stores, i, space, "k", bytes("before"))) << "node " << i;

  nodes.network().partition({{0}, {1, 2}});
  ASSERT_TRUE(roster_falls_to(world, nodes, 0, 1)) << "node 0 still lists the nodes it is cut off from";
  ASSERT_TRUE(roster_falls_to(world, nodes, 1, 2)) << "node 1 still lists node 0";
  ASSERT_TRUE(roster_falls_to(world, nodes, 2, 2)) << "node 2 still lists node 0";

  const auto alone = put(0, "k", "alone", heads::RegisterExpect::at(agreed_version));
  ASSERT_TRUE(alone) << "never answered";
  EXPECT_FALSE(alone->mutation.finished);
  EXPECT_TRUE(alone->mutation.short_of_majority) << alone->mutation.why;
  EXPECT_EQ(alone->mutation.held, 1u);
  EXPECT_EQ(alone->mutation.needed, 2u);
  ASSERT_TRUE(alone->written.contains("k")) << "the write kept on node 0 names its version";
  const auto pair = put(1, "k", "pair", heads::RegisterExpect::at(agreed_version));
  ASSERT_TRUE(pair) << "never answered";
  EXPECT_TRUE(pair->mutation.finished) << pair->mutation.why;
  EXPECT_EQ(pair->mutation.held, 2u);
  ASSERT_TRUE(pair->written.contains("k"));
  const auto only = put(0, "only", "on node 0");
  ASSERT_TRUE(only) << "never answered";
  EXPECT_TRUE(only->mutation.short_of_majority) << only->mutation.why;

  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto entry = [&](size_t i) {
    (void)call<HeadReadEvidence>(world, [&](auto executor, auto done) { stores.api(i).heads().read(space, HeadRead::converged, deadline, executor, done); });
    return call<RegisterRead>(world, [&](auto executor, auto done) { stores.api(i).registers().get(space, "k", deadline, executor, done); });
  };
  // Every node past the value all three agreed before the split, and the three reading alike.
  std::optional<RegisterRead> got[3];
  bool settled = false;
  for (int attempt = 0; attempt < 200 && !settled; ++attempt) {
    for (size_t i = 0; i < 3; ++i) got[i] = entry(i);
    settled = true;
    for (size_t i = 0; i < 3; ++i)
      settled = settled && got[i] && got[i]->finished && got[i]->value && got[i]->value->value != bytes("before") && got[i]->at.hash == got[0]->at.hash;
    if (!settled) test::run_paced(world, [] { return false; }, std::chrono::milliseconds(50));
  }
  ASSERT_TRUE(settled) << "the three never reached one head past the split";
  for (size_t i = 0; i < 3; ++i) {
    ASSERT_TRUE(got[i]->value) << "node " << i;
    EXPECT_EQ(got[i]->value->value, got[0]->value->value) << "node " << i << " reads another value than node 0";
    ASSERT_EQ(got[i]->siblings.size(), 1u) << "node " << i << " holds " << got[i]->siblings.size() << " siblings: the write the order placed second is gone";
    const auto& value = got[i]->value->value;
    const auto& sibling = got[i]->siblings[0].value;
    EXPECT_TRUE((value == bytes("alone") && sibling == bytes("pair")) || (value == bytes("pair") && sibling == bytes("alone")))
        << "node " << i << " reads " << std::string(value.begin(), value.end()) << " beside " << std::string(sibling.begin(), sibling.end());
    // The value is the greater by the order; the sibling keeps its own version.
    const auto first = got[i]->value->version();
    const auto second = got[i]->siblings[0].version();
    EXPECT_GT(first, second) << "node " << i;
    const auto versions = std::set<heads::RegisterVersion>{alone->written.at("k"), pair->written.at("k")};
    EXPECT_EQ((std::set<heads::RegisterVersion>{first, second}), versions) << "node " << i;
  }
  for (size_t i = 0; i < 3; ++i) EXPECT_TRUE(reads(world, stores, i, space, "only", bytes("on node 0"))) << "node " << i;
  if (!restart) return;

  // Cut off, so nothing it reads after the restart can come from a peer.
  nodes.network().partition({{0}, {1, 2}});
  nodes.restart(0);
  ASSERT_TRUE(stores.up(0));
  const auto reopened =
      call<SpaceOpened>(world, [&](auto executor, auto done) { stores.api(0).registers().open("test/split-keeps-both", options, deadline, executor, done); });
  ASSERT_TRUE(reopened && reopened->opened) << (reopened ? reopened->why : "never answered");
  // Still cut off: whatever it reads is from its own disk. A register read takes the head already
  // decoded and asks no one, and a node alone decodes nothing by itself, so its own head is read
  // first: every commit it made or accepted, no peer asked.
  std::optional<RegisterRead> again;
  for (int attempt = 0; attempt < 200; ++attempt) {
    const auto own =
        call<HeadReadEvidence>(world, [&](auto executor, auto done) { stores.api(0).heads().read(space, HeadRead::local, deadline, executor, done); });
    ASSERT_TRUE(own && own->finished) << "node 0 could not read its own head after its restart: " << (own ? own->why : "never answered");
    again = call<RegisterRead>(world, [&](auto executor, auto done) { stores.api(0).registers().get(space, "k", deadline, executor, done); });
    if (again && again->finished) break;
    test::run_paced(world, [] { return false; }, std::chrono::milliseconds(50));
  }
  ASSERT_TRUE(again && again->finished) << "node 0 could not read after its restart: " << (again ? again->why : "never answered");
  ASSERT_TRUE(again->value) << "node 0 read nothing for the key after its restart";
  EXPECT_EQ(again->value->value, got[0]->value->value);
  ASSERT_EQ(again->siblings.size(), 1u) << "the sibling was not on node 0's disk";
  EXPECT_EQ(again->siblings[0].value, got[0]->siblings[0].value);
  EXPECT_EQ(again->siblings[0].version(), got[0]->siblings[0].version());
}

TEST(SimStore, BothSidesOfALongSplitWriteTheSameKeyAndTheHealKeepsBoth) { a_long_split_keeps_both(false); }

TEST(SimStore, TheSiblingsOfALongSplitAreOnDiskAcrossARestartBeforeTheSettle) { a_long_split_keeps_both(true); }

// A register list runs on the node's clock (Dannan: a hosted system takes every clock from
// context.time()). Its budget's deadline is set on the node's time source, so the map checks it
// there too; checked against the process's steady clock, under the world's it stopped at once,
// visiting no key (Ilmarinen's finding, 2026-11-30).
TEST(SimStore, AListRunsOnTheNodesClock) {
  World world(14);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 3; ++i) space = open_registers(world, stores, i);
  const auto written = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(0).registers().commit(space, {heads::RegisterOp::put("p/1", bytes("a")), heads::RegisterOp::put("p/2", bytes("b"))}, deadline, executor, done);
  });
  ASSERT_TRUE(written && written->mutation.finished);

  const auto listed =
      call<RegisterList>(world, [&](auto executor, auto done) { stores.api(0).registers().list(space, "p/", {}, 100, deadline, executor, done); });
  ASSERT_TRUE(listed);
  ASSERT_TRUE(listed->finished) << listed->why;
  EXPECT_EQ(listed->page.items.size(), 2u);
}

// A register space commits on either side of a split: without SpaceSpec::majority a commit stands
// on its own node and the fold keeps the greater (stamp, node id) once the split heals. A node
// cut off from the rest, its space already past its founding, commits at once.
TEST(SimStore, ACommitOnOneSideOfASplitLands) {
  World world(15);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 3; ++i) space = open_registers(world, stores, i);
  const auto before = call<RegisterEvidence>(
      world, [&](auto executor, auto done) { stores.api(0).registers().commit(space, {heads::RegisterOp::put("k", bytes("one"))}, deadline, executor, done); });
  ASSERT_TRUE(before && before->mutation.finished);

  nodes.network().partition({{0}, {1, 2}});
  const auto split = call<RegisterEvidence>(
      world, [&](auto executor, auto done) { stores.api(0).registers().commit(space, {heads::RegisterOp::put("k", bytes("two"))}, deadline, executor, done); });
  // Healed before the nodes stop: a stop under the split waits on the replicator's offer to a
  // peer cut off, up to the exchange's call deadline (a finding of its own, 2026-11-30).
  nodes.network().heal();
  ASSERT_TRUE(split);
  EXPECT_TRUE(split->mutation.finished) << split->mutation.why;
}

// Two nodes that each wrote the same key under a split converge once it heals, by maintenance
// alone, within the bound the registers guide states (a pass after the heal's roster event and
// adverts; Lir's question, 2026-12-02): no host reads to pull it. The loser's watch posts the
// merge, and changed() from the head it held shows the winner's value replacing its own.
// A whole case's wall time, its teardown included: declared first, it is checked last, after the
// nodes have stopped. A stop waits for maintenance, so a call maintenance makes to a peer cut off,
// under the space's mutation lock, shows here (finding 1, 2026-12-02: about 300 s, the call
// deadline, where every such call should be bounded at 2.5 s).
struct TakesUnder {
  std::chrono::seconds bound;
  std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
  ~TakesUnder() { EXPECT_LT(std::chrono::steady_clock::now() - began, bound) << "the case, teardown included"; }
};

TEST(SimStore, ASplitsTwoWritesConvergeByMaintenanceAndTheLosersWatchShowsTheWinner) {
  const TakesUnder whole{std::chrono::seconds(120)};
  World world(18);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.maintenance = true;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 2; ++i) space = open_registers(world, stores, i);
  const auto first = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(0).registers().commit(space, {heads::RegisterOp::put("k", bytes("first"))}, deadline, executor, done);
  });
  ASSERT_TRUE(first && first->mutation.finished);
  ASSERT_TRUE(reads(world, stores, 1, space, "k", bytes("first")));

  nodes.network().partition({{0}, {1}});
  const store::Bytes written[2] = {bytes("zero"), bytes("one")};
  for (size_t i = 0; i < 2; ++i) {
    const auto split = call<RegisterEvidence>(
        world, [&](auto executor, auto done) { stores.api(i).registers().commit(space, {heads::RegisterOp::put("k", written[i])}, deadline, executor, done); });
    ASSERT_TRUE(split && split->mutation.finished) << (split ? split->mutation.why : "never answered");
  }
  // Each node follows the space from the head holding its own write.
  std::vector<heads::HeadMoved> moves[2];
  HeadWatch watches[2];
  for (size_t i = 0; i < 2; ++i) {
    const auto own = read(world, stores, i, space, "k");
    ASSERT_TRUE(own && own->value == written[i]);
    watches[i] = stores.api(i).heads().watch(space, world.io.get_executor(), [&moves, i](heads::HeadMoved move) { moves[i].push_back(move); });
    ASSERT_TRUE(watches[i].watching) << watches[i].why;
  }

  nodes.network().heal();
  // The heal's roster events and adverts leave demand; a pass (1 s) merges, a failed run is
  // retried within the settle (1 s) and at most 10 s after the first event.
  // Read at each node's current view only, which asks no peer, a tenth of a second of the world
  // apart, for fifteen seconds of it.
  std::optional<store::Bytes> agreed;
  for (int step = 0; step < 150 && !agreed; ++step) {
    test::run_paced(world, [] { return false; }, std::chrono::milliseconds(100));
    const auto zero = read(world, stores, 0, space, "k");
    const auto one = read(world, stores, 1, space, "k");
    if (zero && one && zero->value == one->value) agreed = zero->value;
  }
  ASSERT_TRUE(agreed) << "the two nodes never converged by maintenance";
  ASSERT_TRUE(*agreed == written[0] || *agreed == written[1]);
  const size_t loser = *agreed == written[0] ? 1 : 0;

  ASSERT_TRUE(test::run_paced(world, [&] { return !moves[loser].empty(); })) << "the loser's watch never posted the merge";
  const auto changes = call<RegisterChanges>(world, [&](auto executor, auto done) {
    stores.api(loser).registers().changed(space, moves[loser].front().before, moves[loser].back().after, "", {}, 100, deadline, executor, done);
  });
  ASSERT_TRUE(changes && changes->finished) << (changes ? changes->why : "never answered");
  ASSERT_EQ(changes->page.items.size(), 1u);
  EXPECT_EQ(changes->page.items[0].key, "k");
  ASSERT_TRUE(changes->page.items[0].before && changes->page.items[0].after);
  EXPECT_EQ(changes->page.items[0].before->value, written[loser]);
  EXPECT_EQ(changes->page.items[0].after->value, *agreed);
  for (size_t i = 0; i < 2; ++i) stores.api(i).heads().unwatch(space, watches[i].token);
}

// A call the network loses ends at its own no-progress watch, as the real client's does, not at
// its deadline: made on the world's thread and on another, as Dagda's own threads make theirs.
// Without it a history push cut by a split held maintenance for its five minutes, and the two
// nodes of ASplitHeldPastTheBackoffConvergesPromptlyOnceHealed could not agree in fifteen seconds.
TEST(SimStore, ACallTheNetworkLostEndsAtItsNoProgressWatch) {
  World world(20);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto roster = nodes.node(0).context().nodes().active();
  const auto peer = std::find_if(roster.begin(), roster.end(), [&](const auto& record) { return record.id == nodes.id(1); });
  ASSERT_TRUE(peer != roster.end());

  constexpr auto unhandled = dannan::net::message_type("test/unhandled");  // the peer answers it 501
  const auto start = [&](auto executor, auto done) {
    (void)nodes.node(0).context().routes().call(*peer, unhandled, {}, dannan::sched::FrameType::control, std::chrono::seconds(30), executor, done,
                                                dannan::net::CallWatch{std::chrono::milliseconds(500)});
  };
  const auto from_another_thread = [&](auto executor, auto done) { std::thread([&] { start(executor, done); }).join(); };

  const auto answered = call<dannan::net::CallOutcome>(world, start);
  ASSERT_TRUE(answered);
  EXPECT_TRUE(answered->reply) << "a call answered in time is not the watch's: " << answered->failure;

  nodes.network().partition({{0}, {1}});
  for (const bool threaded : {false, true}) {
    const auto began = world.now_ms();
    const auto lost = threaded ? call<dannan::net::CallOutcome>(world, from_another_thread) : call<dannan::net::CallOutcome>(world, start);
    ASSERT_TRUE(lost) << "never ended";
    EXPECT_FALSE(lost->reply);
    EXPECT_NE(lost->failure.find("no progress"), std::string::npos) << lost->failure;
    EXPECT_GE(world.now_ms() - began, 500u);
    EXPECT_LT(world.now_ms() - began, 5000u) << "held past its watch, towards its 30 s deadline";
  }
}

// A call to a node that is down fails, though the node comes back before the call's deadline, as a real
// connection is refused or reset. Left to its deadline, a copy sent as its peer stopped held the
// sender's one thread for owed work for minutes, and nothing else that was owed was paid.
TEST(SimStore, ACallToANodeThatIsDownFailsThoughTheNodeComesBack) {
  World world(21);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto roster = nodes.node(0).context().nodes().active();
  const auto peer = std::find_if(roster.begin(), roster.end(), [&](const auto& record) { return record.id == nodes.id(1); });
  ASSERT_TRUE(peer != roster.end());

  nodes.stop(1);
  std::optional<dannan::net::CallOutcome> ended;
  constexpr dannan::net::MessageType unhandled{60000};
  (void)nodes.node(0).context().routes().call(*peer, unhandled, {}, dannan::sched::FrameType::control, std::chrono::minutes(5), world.io.get_executor(),
                                              [&](dannan::net::CallOutcome outcome) { ended = std::move(outcome); });
  // Past the longest delay, so the call has arrived where nobody is.
  const auto sent = world.now_ms();
  ASSERT_TRUE(test::run_paced(world, [&] { return world.now_ms() > sent + 50; }));
  ASSERT_FALSE(ended) << "ended before the node was back: " << ended->failure;
  nodes.start(1);
  EXPECT_TRUE(test::run_paced(world, [&] { return ended.has_value(); }, std::chrono::seconds(10))) << "still unanswered with the node back";
  if (ended) {
    EXPECT_FALSE(ended->reply);
    EXPECT_NE(ended->failure.find("connection closed"), std::string::npos) << ended->failure;
  }
  // The call's outcome is this case's: no node is left to give it.
  nodes.stop(0);
}

// A split held long enough for maintenance's failed runs to double their backoff (30, 60, 120 s)
// converges just as promptly once healed: the heal's adverts and notices are the trigger, and the
// first pass after it is retried within the settle and at most convergence_max_delay after it,
// not when the backoff runs out (Lir's finding on 0.8.2: about 120 s).
TEST(SimStore, ASplitHeldPastTheBackoffConvergesPromptlyOnceHealed) {
  World world(19);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.maintenance = true;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 2; ++i) space = open_registers(world, stores, i);
  const auto first = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(0).registers().commit(space, {heads::RegisterOp::put("k", bytes("first"))}, deadline, executor, done);
  });
  ASSERT_TRUE(first && first->mutation.finished);
  ASSERT_TRUE(reads(world, stores, 1, space, "k", bytes("first")));

  nodes.network().partition({{0}, {1}});
  const store::Bytes written[2] = {bytes("zero"), bytes("one")};
  for (size_t i = 0; i < 2; ++i) {
    const auto split = call<RegisterEvidence>(
        world, [&](auto executor, auto done) { stores.api(i).registers().commit(space, {heads::RegisterOp::put("k", written[i])}, deadline, executor, done); });
    ASSERT_TRUE(split && split->mutation.finished) << (split ? split->mutation.why : "never answered");
  }
  // Held past three of maintenance's doublings of its retry backoff.
  (void)test::run_paced(world, [] { return false; }, std::chrono::seconds(240));

  nodes.network().heal();
  // convergence_max_delay (10 s) and a maintenance interval, read every tenth of a second of the
  // world for fifteen seconds of it.
  std::optional<store::Bytes> agreed;
  for (int step = 0; step < 150 && !agreed; ++step) {
    test::run_paced(world, [] { return false; }, std::chrono::milliseconds(100));
    const auto zero = read(world, stores, 0, space, "k");
    const auto one = read(world, stores, 1, space, "k");
    if (zero && one && zero->value == one->value) agreed = zero->value;
  }
  ASSERT_TRUE(agreed) << "the two nodes did not converge within 15 s of the world after the heal";
  EXPECT_TRUE(*agreed == written[0] || *agreed == written[1]);
}

testing::AssertionResult put_key(World& world, test::SimStore& stores, size_t i, const heads::SpaceId& space, std::string_view value) {
  const auto written = call<RegisterEvidence>(
      world, [&](auto executor, auto done) { stores.api(i).registers().commit(space, {heads::RegisterOp::put("k", bytes(value))}, deadline, executor, done); });
  if (!written) return testing::AssertionFailure() << "no answer";
  if (!written->mutation.finished) return testing::AssertionFailure() << "not finished: " << written->mutation.why;
  return testing::AssertionSuccess();
}

// Whether nodes 0 and 1 come to hold one value of "k" in every space of `spaces`, by maintenance
// alone, within fifteen seconds of the world: convergence_max_delay (10 s) and a maintenance
// interval. Read at each node's current view, which asks no peer.
bool agree_by_maintenance(World& world, test::SimStore& stores, const std::vector<heads::SpaceId>& spaces) {
  const auto began = world.now_ms();
  const auto agreed = [&](const heads::SpaceId& space) {
    const auto zero = read(world, stores, 0, space, "k");
    const auto one = read(world, stores, 1, space, "k");
    return zero && one && zero->value == one->value;
  };
  while (!std::all_of(spaces.begin(), spaces.end(), agreed)) {
    if (world.now_ms() - began > 15000) return false;
    test::run_paced(world, [] { return false; }, std::chrono::milliseconds(100));
  }
  testing::Test::RecordProperty("agreed_after_ms", static_cast<int>(world.now_ms() - began));
  return true;
}

// A heal converges within its bound whenever the split fell: before or after the space was founded,
// and held for moments or for seconds. Maintenance's availability survey, asking the peer as it was
// cut off, waited out its 30 s no-progress limit and no space converged meanwhile (Lir's finding,
// 2026-12-10: about 24 s after the heal).
struct SplitMoment {
  bool founded_before;
  int held_ms;
};
class AHealConverges : public testing::TestWithParam<SplitMoment> {};

TEST_P(AHealConverges, WithinItsBoundWheneverTheSplitFell) {
  World world(1);
  NetworkFaults faults;
  faults.max_delay_ms = 20;
  faults.in_order = true;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.maintenance = true;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 2; ++i) space = open_registers(world, stores, i);
  if (GetParam().founded_before) {
    ASSERT_TRUE(put_key(world, stores, 0, space, "first"));
    ASSERT_TRUE(reads(world, stores, 1, space, "k", bytes("first")));
  }

  nodes.network().partition({{0}, {1}});
  const auto split_at = world.now_ms();
  const auto founded = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(0).registers().commit(space, {heads::RegisterOp::put("k", bytes("founded"))}, deadline, executor, done);
  });
  ASSERT_TRUE(founded && founded->mutation.finished) << (founded ? founded->mutation.why : "never answered");
  while (world.now_ms() - split_at < 5000) test::run_paced(world, [] { return false; }, std::chrono::milliseconds(50));
  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));

  const auto answer = call<CaughtUp>(
      world, [&](auto executor, auto done) { stores.api(1).heads().caught_up(space, heads::Freshness::fresh, std::chrono::seconds(25), executor, done); });
  ASSERT_TRUE(answer) << "never answered";
  std::string behind;
  for (const auto& one : answer->behind) behind += " generation " + std::to_string(one.head.generation);
  EXPECT_TRUE(answer->finished) << answer->why;
  EXPECT_TRUE(answer->caught_up) << "at generation " << answer->at.generation << ", behind" << behind;
  // And by maintenance alone, at node 1's current view, which asks no peer.
  bool adopted = false;
  for (int step = 0; step < 150 && !adopted; ++step) {
    const auto found = read(world, stores, 1, space, "k");
    adopted = found && found->value == bytes("founded");
    if (!adopted) test::run_paced(world, [] { return false; }, std::chrono::milliseconds(100));
  }
  EXPECT_TRUE(adopted) << "node 1 had not adopted the founding 15 s of the world after the answer";
}

INSTANTIATE_TEST_SUITE_P(SimStore, AHealConverges,
                         testing::Values(SplitMoment{true, 100}, SplitMoment{true, 500}, SplitMoment{true, 1500}, SplitMoment{true, 6000},
                                         SplitMoment{false, 100}, SplitMoment{false, 500}, SplitMoment{false, 1500}, SplitMoment{false, 3000},
                                         SplitMoment{false, 6000}),
                         [](const auto& tested) {
                           return std::string(tested.param.founded_before ? "FoundedBefore" : "FoundedDuring") + "Held" + std::to_string(tested.param.held_ms) +
                                  "ms";
                         });

// A space open on both nodes and founded by neither is founded by node 0 alone while node 1 is cut
// off, so node 1 never hears the founding's notice. After the heal node 1 adopts the founded head by
// maintenance alone, and a fresh caught_up asked of it then answers true by its deadline: it waits
// for this node to catch up (Context::Heads::caught_up). Aonbharr's finding on 0.8.5: node 1 stayed
// at the genesis 40 s of the world after the heal, behind node 0's founding, and its fresh
// caught_up(25 s) answered false.
TEST(SimStore, AFollowerWhoseFounderFoundedInASplitAdoptsItsHeadOnceHealed) {
  World world(11);
  NetworkFaults faults;
  faults.max_delay_ms = 5;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.maintenance = true;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 2; ++i) space = open_registers(world, stores, i);

  nodes.network().partition({{0}, {1}});
  const auto split_at = world.now_ms();
  ASSERT_TRUE(put_key(world, stores, 0, space, "founded"));
  while (world.now_ms() - split_at < 5000) test::run_paced(world, [] { return false; }, std::chrono::milliseconds(50));
  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));

  const auto answer = call<CaughtUp>(
      world, [&](auto executor, auto done) { stores.api(1).heads().caught_up(space, heads::Freshness::fresh, std::chrono::seconds(25), executor, done); });
  ASSERT_TRUE(answer) << "never answered";
  std::string behind;
  for (const auto& one : answer->behind) behind += " generation " + std::to_string(one.head.generation);
  EXPECT_TRUE(answer->finished) << answer->why;
  EXPECT_TRUE(answer->caught_up) << "at generation " << answer->at.generation << ", behind" << behind;
  EXPECT_TRUE(agree_by_maintenance(world, stores, {space})) << "not within 15 s of the world after the answer";
}

// Aonbharr's shape exactly, maintenance off as a hosted system's fixture has it: node 1 opens the
// space while both are up, then node 0, cut off, opens it for the first time and founds it alone.
// After the heal node 1's fresh caught_up must answer true by its deadline, and node 1 must then read
// what node 0 holds at its current view.
TEST(SimStore, ANodeThatOpensASpaceOnlyWhileCutOffIsCaughtUpWithOnceHealed) {
  World world(11);
  NetworkFaults faults;
  faults.max_delay_ms = 5;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto space = open_registers(world, stores, 1);

  nodes.network().partition({{0}, {1}});
  ASSERT_EQ(open_registers(world, stores, 0), space);
  const auto split_at = world.now_ms();
  while (world.now_ms() - split_at < 5000) test::run_paced(world, [] { return false; }, std::chrono::milliseconds(50));
  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));

  const auto answer = call<CaughtUp>(
      world, [&](auto executor, auto done) { stores.api(1).heads().caught_up(space, heads::Freshness::fresh, std::chrono::seconds(25), executor, done); });
  ASSERT_TRUE(answer) << "never answered";
  std::string behind;
  for (const auto& one : answer->behind) behind += " generation " + std::to_string(one.head.generation);
  EXPECT_TRUE(answer->finished) << answer->why;
  EXPECT_TRUE(answer->caught_up) << "at generation " << answer->at.generation << ", behind" << behind;
  ASSERT_TRUE(put_key(world, stores, 0, space, "after"));
  const auto again = call<CaughtUp>(
      world, [&](auto executor, auto done) { stores.api(1).heads().caught_up(space, heads::Freshness::fresh, std::chrono::seconds(25), executor, done); });
  ASSERT_TRUE(again) << "never answered";
  EXPECT_TRUE(again->finished && again->caught_up) << again->why << " at generation " << again->at.generation;
}

// As above, but node 1 asks as Aonbharr's witness does (tenant_witness.cpp:114 at 5fccb34): a fresh
// caught_up of 2.5 s, a quarter of its 10 s deadline, again and again, reading nothing until one
// answers true, while node 0 stays passive. Aonbharr's probe on the candidate 0.8.6 (2026-12-14) saw
// node 1 report it lags node 0 for 30 s of such asks, and be caught up the moment a converged read
// was made: asking alone never brought node 0's head to it.
TEST(SimStore, ANodeThatOnlyAsksWhetherItIsCaughtUpAfterAHealCatchesUp) {
  World world(11);
  NetworkFaults faults;
  faults.max_delay_ms = 5;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto space = open_registers(world, stores, 1);

  nodes.network().partition({{0}, {1}});
  ASSERT_EQ(open_registers(world, stores, 0), space);
  const auto split_at = world.now_ms();
  while (world.now_ms() - split_at < 5000) test::run_paced(world, [] { return false; }, std::chrono::milliseconds(50));
  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));

  const auto healed_at = world.now_ms();
  std::optional<CaughtUp> last;
  size_t asks = 0;
  while (world.now_ms() - healed_at < 30000) {
    last = call<CaughtUp>(world, [&](auto executor, auto done) {
      stores.api(1).heads().caught_up(space, heads::Freshness::fresh, std::chrono::milliseconds(2500), executor, done);
    });
    ++asks;
    if (last && last->caught_up) break;
    test::run_paced(world, [] { return false; }, std::chrono::milliseconds(100));
  }
  ASSERT_TRUE(last) << "never answered";
  std::string behind;
  for (const auto& one : last->behind) behind += " generation " + std::to_string(one.head.generation);
  EXPECT_TRUE(last->finished) << last->why;
  EXPECT_TRUE(last->caught_up) << "after " << asks << " asks over 30 s, at generation " << last->at.generation << ", behind" << behind << ", unheard "
                               << last->unheard.size();
}

// Aonbharr's ATenantIsNotAddedWhileItsNodeIsCutOff as its intake runs it (tenant_intake.cpp:413-434 at
// 5fccb34): node 0, cut off, opens the space and tries the space's own lease four times, a try each
// retry; after the heal it takes the lease, and node 1 asks as the witness does, a fresh caught_up of
// 2.5 s again and again for 30 s of the world, reading nothing until one answers true.
TEST(SimStore, ANodeWhoseCutOffPeerTriedTheSpacesLeaseCatchesUpAfterTheHeal) {
  World world(11);
  NetworkFaults faults;
  faults.max_delay_ms = 5;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.configure = [](size_t, NodeOptions& node) {
    node.leases.absence = std::chrono::seconds(60);
    node.leases.rank_step = std::chrono::seconds(10);
  };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const std::string name = "aonbharr.tenants";
  const auto space = open_registers(world, stores, 1, name);

  nodes.network().partition({{0}, {1}});
  ASSERT_EQ(open_registers(world, stores, 0, name), space);
  std::string tries;
  for (int i = 0; i < 4; ++i) {
    const auto tried =
        call<lease::Acquisition>(world, [&](auto executor, auto done) { stores.api(0).leases().acquire(name, "change", deadline, executor, done); });
    tries += tried ? std::string(" ") + lease::outcome_name(tried->outcome) : std::string(" never");
    test::run_paced(world, [] { return false; }, std::chrono::milliseconds(500));
  }
  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto taken =
      call<lease::Acquisition>(world, [&](auto executor, auto done) { stores.api(0).leases().acquire(name, "change", deadline, executor, done); });
  ASSERT_TRUE(taken);
  tries += std::string(", healed: ") + lease::outcome_name(taken->outcome) + " " + taken->why;

  const auto healed_at = world.now_ms();
  std::optional<CaughtUp> last;
  size_t asks = 0;
  while (world.now_ms() - healed_at < 30000) {
    last = call<CaughtUp>(world, [&](auto executor, auto done) {
      stores.api(1).heads().caught_up(space, heads::Freshness::fresh, std::chrono::milliseconds(2500), executor, done);
    });
    ++asks;
    if (last && last->caught_up) break;
    test::run_paced(world, [] { return false; }, std::chrono::milliseconds(100));
  }
  ASSERT_TRUE(last) << "never answered";
  std::string behind;
  for (const auto& one : last->behind) behind += " generation " + std::to_string(one.head.generation);
  EXPECT_TRUE(last->finished) << last->why;
  EXPECT_TRUE(last->caught_up) << "lease tries:" << tries << "; after " << asks << " asks over 30 s, at generation " << last->at.generation << ", behind"
                               << behind << ", unheard " << last->unheard.size();
}

// As above, with Aonbharr's retry loop (names_tenant_intake_test.cpp retries() at 5fccb34, its probe of
// 2026-12-14): after the heal node 0 takes the space's lease and gives it back every 100 ms of the
// world, a round each, while node 1 asks a fresh caught_up of 2.5 s throughout. One of node 1's
// answers within 30 s of the world must be true.
TEST(SimStore, ANodeIsCaughtUpWithWhileItsPeerTakesAndGivesBackTheSpacesLeaseEveryRound) {
  World world(11);
  NetworkFaults faults;
  faults.max_delay_ms = 5;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.configure = [](size_t, NodeOptions& node) {
    node.leases.absence = std::chrono::seconds(60);
    node.leases.rank_step = std::chrono::seconds(10);
  };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const std::string name = "aonbharr.tenants";
  const auto space = open_registers(world, stores, 1, name);

  nodes.network().partition({{0}, {1}});
  ASSERT_EQ(open_registers(world, stores, 0, name), space);
  for (int i = 0; i < 4; ++i) {
    (void)call<lease::Acquisition>(world, [&](auto executor, auto done) { stores.api(0).leases().acquire(name, "change", deadline, executor, done); });
    test::run_paced(world, [] { return false; }, std::chrono::milliseconds(500));
  }
  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));

  auto answers = std::make_shared<std::vector<CaughtUp>>();
  auto asking = std::make_shared<bool>(false);
  size_t rounds = 0;
  size_t released = 0;
  const auto healed_at = world.now_ms();
  auto caught = [&] { return std::any_of(answers->begin(), answers->end(), [](const CaughtUp& one) { return one.caught_up; }); };
  while (world.now_ms() - healed_at < 30000 && !caught()) {
    if (!*asking) {
      *asking = true;
      stores.api(1).heads().caught_up(space, heads::Freshness::fresh, std::chrono::milliseconds(2500), world.io.get_executor(),
                                      [answers, asking](CaughtUp one) {
                                        answers->push_back(std::move(one));
                                        *asking = false;
                                      });
    }
    ++rounds;
    const auto taken =
        call<lease::Acquisition>(world, [&](auto executor, auto done) { stores.api(0).leases().acquire(name, "change", deadline, executor, done); });
    if (taken && taken->lease && taken->outcome == lease::Acquisition::Outcome::taken) {
      const auto gone = call<lease::Release>(
          world, [&](auto executor, auto done) { stores.api(0).leases().release(name, "change", *taken->lease, deadline, executor, done); });
      if (gone && gone->released) ++released;
    }
    test::run_paced(world, [] { return false; }, std::chrono::milliseconds(100));
  }
  std::string seen;
  for (const auto& one : *answers) {
    seen += "\n  " + std::string(one.caught_up ? "caught up" : "behind") + " at " + std::to_string(one.at.generation);
    for (const auto& b : one.behind) seen += " behind " + std::to_string(b.head.generation);
    if (!one.unheard.empty()) seen += " unheard " + std::to_string(one.unheard.size());
  }
  EXPECT_TRUE(caught()) << rounds << " rounds, " << released << " released, " << answers->size() << " answers:" << seen;
}

// Aonbharr's probe 2 (the candidate 0.8.6, 2026-12-14): its cut outlasts Dannan's dead_after, so each
// node's roster drops the other and takes it back at the heal. Node 0, cut off, opens the space and
// stands at a newer head; after the heal node 1 knows it is behind node 0's head and, asking only a
// fresh caught_up of 2.5 s again and again, must fetch it within 30 s of the world: nothing else
// reads, writes or sends a notice. With maintenance off (Aonbharr's fixture) and on (a production node).
void a_node_behind_a_peer_it_lost_fetches_its_head(bool maintenance) {
  World world(11);
  NetworkFaults faults;
  faults.max_delay_ms = 5;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.maintenance = maintenance;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto space = open_registers(world, stores, 1);

  nodes.network().partition({{0}, {1}});
  ASSERT_EQ(open_registers(world, stores, 0), space);
  (void)call<HeadReadEvidence>(world, [&](auto executor, auto done) { stores.api(0).heads().read(space, HeadRead::converged, deadline, executor, done); });
  auto alone = [&](size_t i) { return nodes.node(i).context().nodes().active().size() == 1; };
  ASSERT_TRUE(test::run_paced(world, [&] { return alone(0) && alone(1); }, std::chrono::seconds(120))) << "the rosters never dropped each other";
  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));

  const auto healed_at = world.now_ms();
  std::optional<CaughtUp> last;
  size_t asks = 0;
  while (world.now_ms() - healed_at < 30000) {
    last = call<CaughtUp>(world, [&](auto executor, auto done) {
      stores.api(1).heads().caught_up(space, heads::Freshness::fresh, std::chrono::milliseconds(2500), executor, done);
    });
    ++asks;
    if (last && last->caught_up) break;
    test::run_paced(world, [] { return false; }, std::chrono::milliseconds(100));
  }
  ASSERT_TRUE(last) << "never answered";
  std::string behind;
  for (const auto& one : last->behind) behind += " generation " + std::to_string(one.head.generation);
  EXPECT_TRUE(last->finished) << last->why;
  EXPECT_TRUE(last->caught_up) << "after " << asks << " asks over 30 s, at generation " << last->at.generation << ", behind" << behind << ", unheard "
                               << last->unheard.size();
  // One fetch path, never two: with maintenance on the convergence loop fetched, and no catch-up read ran.
  const auto* exchange = stores.node(1).spaces()->exchange(space);
  ASSERT_NE(exchange, nullptr);
  if (maintenance)
    EXPECT_EQ(exchange->catch_ups(), 0u) << "a catch-up read ran beside the convergence loop";
  else
    EXPECT_GE(exchange->catch_ups(), 1u) << "caught up without the catch-up read it is the only path to";
}

TEST(SimStore, ANodeBehindAPeerItLostFromItsRosterFetchesThePeersHeadAfterTheHeal) { a_node_behind_a_peer_it_lost_fetches_its_head(false); }

TEST(SimStore, ANodeBehindAPeerItLostFromItsRosterFetchesThePeersHeadAfterTheHealWithMaintenanceOn) { a_node_behind_a_peer_it_lost_fetches_its_head(true); }

// Aonbharr's NamesTenantWitness.ANodeCutOffNamesThePeersItDidNotHear (develop 021e87b3, 2026-12-14):
// three nodes hold the space; node 2 is cut off from the other two until its roster has dropped them.
// Its fresh caught_up must not be caught up: both are holders it did not hear (context.h, CaughtUp).
TEST(SimStore, ANodeCutOffFromEveryHolderIsNotCaughtUpAndNamesThemUnheard) {
  World world(11);
  NetworkFaults faults;
  faults.max_delay_ms = 5;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto space = open_registers(world, stores, 0);
  ASSERT_EQ(open_registers(world, stores, 1), space);
  ASSERT_EQ(open_registers(world, stores, 2), space);
  ASSERT_TRUE(put_key(world, stores, 0, space, "before"));

  nodes.network().partition({{0, 1}, {2}});
  ASSERT_TRUE(test::run_paced(
      world, [&] { return nodes.node(2).context().nodes().active().size() == 1; }, std::chrono::seconds(120)))
      << "node 2's roster never dropped its peers";
  const auto answer = call<CaughtUp>(world, [&](auto executor, auto done) {
    stores.api(2).heads().caught_up(space, heads::Freshness::fresh, std::chrono::milliseconds(2500), executor, done);
  });
  ASSERT_TRUE(answer) << "never answered";
  EXPECT_TRUE(answer->finished) << answer->why;
  EXPECT_FALSE(answer->caught_up) << "peers compared " << answer->peers_compared << ", unheard " << answer->unheard.size();
  EXPECT_EQ(answer->unheard.size(), 2u);
}

// The caught-up rule with a member down (the coordinator, 2026-12-14): three nodes hold the space and
// node 2 is cut off until node 0's roster drops it. Node 0 has heard every active holder and two of the
// three, itself counted: caught up, naming node 2 unheard.
TEST(SimStore, ANodeWithOneMemberOfThreeDownForGoodIsCaughtUpAndNamesItUnheard) {
  World world(11);
  NetworkFaults faults;
  faults.max_delay_ms = 5;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto space = open_registers(world, stores, 0);
  ASSERT_EQ(open_registers(world, stores, 1), space);
  ASSERT_EQ(open_registers(world, stores, 2), space);
  ASSERT_TRUE(put_key(world, stores, 0, space, "before"));

  nodes.network().partition({{0, 1}, {2}});
  ASSERT_TRUE(test::run_paced(
      world, [&] { return nodes.node(0).context().nodes().active().size() == 2; }, std::chrono::seconds(120)))
      << "node 0's roster never dropped node 2";
  const auto answer = call<CaughtUp>(world, [&](auto executor, auto done) {
    stores.api(0).heads().caught_up(space, heads::Freshness::fresh, std::chrono::milliseconds(2500), executor, done);
  });
  ASSERT_TRUE(answer) << "never answered";
  EXPECT_TRUE(answer->finished) << answer->why;
  EXPECT_TRUE(answer->caught_up) << "peers compared " << answer->peers_compared << ", unheard " << answer->unheard.size();
  EXPECT_EQ(answer->unheard, std::vector<heads::NodeId>{nodes.node(2).context().identity().id()});
}

// A member retired (Dannan's retire(), an operator's word that it has gone for good) is no longer a
// holder: node 0, with node 2 cut off and then retired, is caught up with nobody unheard.
TEST(SimStore, ARetiredMemberNoLongerCountsAsAHolder) {
  World world(11);
  NetworkFaults faults;
  faults.max_delay_ms = 5;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto space = open_registers(world, stores, 0);
  ASSERT_EQ(open_registers(world, stores, 1), space);
  ASSERT_EQ(open_registers(world, stores, 2), space);
  ASSERT_TRUE(put_key(world, stores, 0, space, "before"));

  nodes.network().partition({{0, 1}, {2}});
  ASSERT_TRUE(test::run_paced(
      world, [&] { return nodes.node(0).context().nodes().active().size() == 2; }, std::chrono::seconds(120)))
      << "node 0's roster never dropped node 2";
  ASSERT_TRUE(nodes.node(0).context().nodes().retire(nodes.node(2).context().identity().id()));
  const auto answer = call<CaughtUp>(world, [&](auto executor, auto done) {
    stores.api(0).heads().caught_up(space, heads::Freshness::fresh, std::chrono::milliseconds(2500), executor, done);
  });
  ASSERT_TRUE(answer) << "never answered";
  EXPECT_TRUE(answer->finished) << answer->why;
  EXPECT_TRUE(answer->caught_up) << "peers compared " << answer->peers_compared << ", unheard " << answer->unheard.size();
  EXPECT_TRUE(answer->unheard.empty());
}

// No loosening among live nodes: all three are active, and node 2 cannot answer within the call
// (cut off for less than dead_after). Node 0 has heard a majority but not every active holder: not
// caught up, naming node 2, until node 2 answers.
TEST(SimStore, ANodeIsNotCaughtUpWhileAnActiveHolderHasNotAnswered) {
  World world(11);
  NetworkFaults faults;
  faults.max_delay_ms = 5;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto space = open_registers(world, stores, 0);
  ASSERT_EQ(open_registers(world, stores, 1), space);
  ASSERT_EQ(open_registers(world, stores, 2), space);
  ASSERT_TRUE(put_key(world, stores, 0, space, "before"));

  nodes.network().partition({{0, 1}, {2}});
  const auto silent = call<CaughtUp>(world, [&](auto executor, auto done) {
    stores.api(0).heads().caught_up(space, heads::Freshness::fresh, std::chrono::milliseconds(500), executor, done);
  });
  ASSERT_EQ(nodes.node(0).context().nodes().active().size(), 3u) << "node 2 left the roster within the call: the case needs it active";
  ASSERT_TRUE(silent) << "never answered";
  EXPECT_TRUE(silent->finished) << silent->why;
  EXPECT_FALSE(silent->caught_up) << "caught up with an active holder unheard";
  EXPECT_EQ(silent->unheard, std::vector<heads::NodeId>{nodes.node(2).context().identity().id()});

  nodes.network().heal();
  const auto answered = call<CaughtUp>(world, [&](auto executor, auto done) {
    stores.api(0).heads().caught_up(space, heads::Freshness::fresh, std::chrono::milliseconds(2500), executor, done);
  });
  ASSERT_TRUE(answered) << "never answered";
  EXPECT_TRUE(answered->caught_up) << "peers compared " << answered->peers_compared << ", unheard " << answered->unheard.size();
  EXPECT_TRUE(answered->unheard.empty());
}

// The ordering the case above met on keep-both (whose sweep keeps the table, as the watch here does):
// an ask of node 2 sent into the cut is still in flight when the cut heals, for caught_up_call. A fresh
// call made then is not held by that ask, which began before it: the ask is replaced, and the call
// answers within a deadline shorter than the old ask's own.
TEST(SimStore, AnAskStillInFlightIntoAHealedCutDoesNotHoldAFreshCall) {
  World world(11);
  NetworkFaults faults;
  faults.max_delay_ms = 5;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto space = open_registers(world, stores, 0);
  ASSERT_EQ(open_registers(world, stores, 1), space);
  ASSERT_EQ(open_registers(world, stores, 2), space);
  ASSERT_TRUE(put_key(world, stores, 0, space, "before"));
  // The table is kept between the calls, so the ask into the cut outlives the first.
  const auto watch = stores.api(0).heads().watch_caught_up(space, world.io.get_executor(), [](CaughtUp) {});
  ASSERT_TRUE(watch.watching) << watch.why;

  nodes.network().partition({{0, 1}, {2}});
  const auto silent = call<CaughtUp>(world, [&](auto executor, auto done) {
    stores.api(0).heads().caught_up(space, heads::Freshness::fresh, std::chrono::milliseconds(300), executor, done);
  });
  ASSERT_TRUE(silent) << "never answered";
  ASSERT_FALSE(silent->caught_up) << "node 2 was heard through the cut: the case proves nothing";
  ASSERT_EQ(nodes.node(0).context().nodes().active().size(), 3u) << "node 2 left the roster: the case needs it active";

  nodes.network().heal();
  const auto answered = call<CaughtUp>(world, [&](auto executor, auto done) {
    stores.api(0).heads().caught_up(space, heads::Freshness::fresh, std::chrono::milliseconds(1000), executor, done);
  });
  ASSERT_TRUE(answered) << "never answered";
  EXPECT_TRUE(answered->caught_up) << "peers compared " << answered->peers_compared << ", unheard " << answered->unheard.size();
  EXPECT_TRUE(answered->unheard.empty());
  stores.api(0).heads().unwatch_caught_up(space, watch.token);
}

// Aonbharr's order as its fixture has it (names_tenant_intake_test.cpp, 0.8.5): node 1 opens the
// space while both are up; a cut and a heal pass with node 0 making no store call; once the nodes
// see each other again node 0 opens the space for the first time, takes a lease and commits at once.
// Node 1's fresh caught_up must then answer true by its deadline.
TEST(SimStore, ANodeThatOpensASpaceJustAfterAHealAndCommitsIsCaughtUpWith) {
  World world(11);
  NetworkFaults faults;
  faults.max_delay_ms = 5;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.configure = [](size_t, NodeOptions& node) {
    node.leases.absence = std::chrono::seconds(60);
    node.leases.rank_step = std::chrono::seconds(10);
  };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto space = open_registers(world, stores, 1);

  nodes.network().partition({{0}, {1}});
  const auto split_at = world.now_ms();
  while (world.now_ms() - split_at < 5000) test::run_paced(world, [] { return false; }, std::chrono::milliseconds(50));
  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));

  ASSERT_EQ(open_registers(world, stores, 0), space);
  const auto taken =
      call<lease::Acquisition>(world, [&](auto executor, auto done) { stores.api(0).leases().acquire("test", "writer", deadline, executor, done); });
  ASSERT_TRUE(taken);
  ASSERT_EQ(taken->outcome, lease::Acquisition::Outcome::taken) << taken->why;
  ASSERT_TRUE(put_key(world, stores, 0, space, "acme"));

  const auto answer = call<CaughtUp>(
      world, [&](auto executor, auto done) { stores.api(1).heads().caught_up(space, heads::Freshness::fresh, std::chrono::seconds(25), executor, done); });
  ASSERT_TRUE(answer) << "never answered";
  std::string behind;
  for (const auto& one : answer->behind) behind += " generation " + std::to_string(one.head.generation);
  EXPECT_TRUE(answer->finished) << answer->why;
  EXPECT_TRUE(answer->caught_up) << "at generation " << answer->at.generation << ", behind" << behind;
  EXPECT_TRUE(reads(world, stores, 1, space, "k", bytes("acme")));
}

// As above, with Aonbharr's witness (names/tenant_witness.cpp, 5fccb34): each node, asked by node 0's
// intake, runs a fresh caught_up, a converged read and a get, each of a quarter of 10 s, around the
// write and after it; the lease is the register space's own (lease/<name>). Node 1's fresh caught_up
// of 10 s must still answer true.
TEST(SimStore, ANodeThatOpensASpaceJustAfterAHealIsCaughtUpWithUnderAWitnessesReads) {
  World world(11);
  NetworkFaults faults;
  faults.max_delay_ms = 5;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.configure = [](size_t, NodeOptions& node) {
    node.leases.absence = std::chrono::seconds(60);
    node.leases.rank_step = std::chrono::seconds(10);
  };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const std::string name = "aonbharr.tenants";
  const auto space = open_registers(world, stores, 1, name);

  nodes.network().partition({{0}, {1}});
  const auto split_at = world.now_ms();
  while (world.now_ms() - split_at < 5000) test::run_paced(world, [] { return false; }, std::chrono::milliseconds(50));
  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));

  constexpr std::chrono::milliseconds step{2500};
  std::string seen;
  const auto witness = [&](size_t i, const char* when) {
    const auto with =
        call<CaughtUp>(world, [&](auto executor, auto done) { stores.api(i).heads().caught_up(space, heads::Freshness::fresh, step, executor, done); });
    seen += std::string("\n") + when + " node " + std::to_string(i) + ": caught_up " + (with ? (with->caught_up ? "true" : "false: " + with->why) : "never");
    if (!with || !with->caught_up) return;
    const auto head =
        call<HeadReadEvidence>(world, [&](auto executor, auto done) { stores.api(i).heads().read(space, HeadRead::converged, step, executor, done); });
    seen += head ? (head->finished ? (head->view ? ", a view" : ", no view") : ", read failed: " + head->why) : ", read never";
    if (!head || !head->view) return;
    const auto got = call<RegisterRead>(world, [&](auto executor, auto done) { stores.api(i).registers().get(space, "acme", step, executor, done); });
    seen += got ? (got->finished ? ", get" : ", get failed: " + got->why) : ", get never";
  };

  ASSERT_EQ(open_registers(world, stores, 0, name), space);
  const auto taken =
      call<lease::Acquisition>(world, [&](auto executor, auto done) { stores.api(0).leases().acquire(name, "change", deadline, executor, done); });
  ASSERT_TRUE(taken);
  ASSERT_EQ(taken->outcome, lease::Acquisition::Outcome::taken) << taken->why;
  witness(0, "before");
  witness(1, "before");
  const auto written = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(0).registers().commit(space, {heads::RegisterOp::put("acme", bytes("acme"), {}, {}, heads::RegisterExpect::absent())}, deadline, executor, done);
  });
  ASSERT_TRUE(written && written->mutation.finished) << (written ? written->mutation.why : "never answered");
  witness(0, "after");
  witness(1, "after");

  const auto answer =
      call<CaughtUp>(world, [&](auto executor, auto done) { stores.api(1).heads().caught_up(space, heads::Freshness::fresh, deadline, executor, done); });
  ASSERT_TRUE(answer) << "never answered" << seen;
  EXPECT_TRUE(answer->finished) << answer->why << seen;
  EXPECT_TRUE(answer->caught_up) << "at generation " << answer->at.generation << seen;
  EXPECT_TRUE(reads(world, stores, 1, space, "acme", bytes("acme"))) << seen;
}

// As above, and the cut-off node reads the space, which it has never opened, during the cut, as
// Aonbharr's ATenantIsNotAddedWhileItsNodeIsCutOff does (:496 at 5fccb34) before its witness and
// intake open it after the heal. On 0.8.5 and the candidate 0.8.6 that case never sees node 1
// caught up again (the pair, 2026-12-14).
TEST(SimStore, ANodeThatReadsASpaceItHasNotOpenedWhileCutOffIsCaughtUpWithAfterTheHeal) {
  World world(11);
  NetworkFaults faults;
  faults.max_delay_ms = 5;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.configure = [](size_t, NodeOptions& node) {
    node.leases.absence = std::chrono::seconds(60);
    node.leases.rank_step = std::chrono::seconds(10);
  };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const std::string name = "aonbharr.tenants";
  const auto space = open_registers(world, stores, 1, name);

  std::string seen;
  nodes.network().partition({{0}, {1}});
  // Aonbharr's case reads the space on the cut-off node, which has never opened it (names_tenant_intake_test.cpp:496
  // at 5fccb34): a converged read and a get, each of 10 s, during the cut.
  {
    const auto head =
        call<HeadReadEvidence>(world, [&](auto executor, auto done) { stores.api(0).heads().read(space, HeadRead::converged, deadline, executor, done); });
    seen += std::string("\ncut read on node 0: ") + (head ? (head->finished ? (head->view ? "a view" : "no view") : "failed: " + head->why) : "never");
    const auto got = call<RegisterRead>(world, [&](auto executor, auto done) { stores.api(0).registers().get(space, "acme", deadline, executor, done); });
    seen += got ? (got->finished ? (got->value ? ", a value" : ", no value") : ", get failed: " + got->why) : ", get never";
  }
  const auto split_at = world.now_ms();
  while (world.now_ms() - split_at < 5000) test::run_paced(world, [] { return false; }, std::chrono::milliseconds(50));
  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));

  constexpr std::chrono::milliseconds step{2500};
  const auto witness = [&](size_t i, const char* when) {
    const auto with =
        call<CaughtUp>(world, [&](auto executor, auto done) { stores.api(i).heads().caught_up(space, heads::Freshness::fresh, step, executor, done); });
    seen += std::string("\n") + when + " node " + std::to_string(i) + ": caught_up " + (with ? (with->caught_up ? "true" : "false: " + with->why) : "never");
    if (!with || !with->caught_up) return;
    const auto head =
        call<HeadReadEvidence>(world, [&](auto executor, auto done) { stores.api(i).heads().read(space, HeadRead::converged, step, executor, done); });
    seen += head ? (head->finished ? (head->view ? ", a view" : ", no view") : ", read failed: " + head->why) : ", read never";
    if (!head || !head->view) return;
    const auto got = call<RegisterRead>(world, [&](auto executor, auto done) { stores.api(i).registers().get(space, "acme", step, executor, done); });
    seen += got ? (got->finished ? ", get" : ", get failed: " + got->why) : ", get never";
  };

  ASSERT_EQ(open_registers(world, stores, 0, name), space);
  const auto taken =
      call<lease::Acquisition>(world, [&](auto executor, auto done) { stores.api(0).leases().acquire(name, "change", deadline, executor, done); });
  ASSERT_TRUE(taken);
  ASSERT_EQ(taken->outcome, lease::Acquisition::Outcome::taken) << taken->why;
  witness(0, "before");
  witness(1, "before");
  const auto written = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(0).registers().commit(space, {heads::RegisterOp::put("acme", bytes("acme"), {}, {}, heads::RegisterExpect::absent())}, deadline, executor, done);
  });
  ASSERT_TRUE(written && written->mutation.finished) << (written ? written->mutation.why : "never answered");
  witness(0, "after");
  witness(1, "after");

  const auto answer =
      call<CaughtUp>(world, [&](auto executor, auto done) { stores.api(1).heads().caught_up(space, heads::Freshness::fresh, deadline, executor, done); });
  ASSERT_TRUE(answer) << "never answered" << seen;
  EXPECT_TRUE(answer->finished) << answer->why << seen;
  EXPECT_TRUE(answer->caught_up) << "at generation " << answer->at.generation << seen;
  EXPECT_TRUE(reads(world, stores, 1, space, "acme", bytes("acme"))) << seen;
}

// A node that commits while its history pushes to one peer fail, then restarts and opens the
// space before its connections are back, still gets its first caught-up notice, and a converged
// read it makes then posts by its deadline. Ilmarinen's rehearsal on 0.8.5: after such a restart
// the per-space gate (watch_caught_up, then a converged read of 60 s) never finished for the one
// space opened first, with no warning, 278 s on.
TEST(SimStore, ANodeRestartedAfterItsHistoryPushesFailedPassesItsCaughtUpGate) {
  World world(13);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.maintenance = true;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 3; ++i) space = open_registers(world, stores, i);
  const auto first = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(2).registers().commit(space, {heads::RegisterOp::put("k", bytes("first"))}, deadline, executor, done);
  });
  ASSERT_TRUE(first && first->mutation.finished);
  ASSERT_TRUE(reads(world, stores, 0, space, "k", bytes("first")));

  // Node 2 commits with node 1's acceptance while node 0 is cut off: its pushes to node 0 fail.
  nodes.network().partition({{0}, {1, 2}});
  const auto last = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(2).registers().commit(space, {heads::RegisterOp::put("k", bytes("last"))}, deadline, executor, done);
  });
  ASSERT_TRUE(last && last->mutation.finished) << (last ? last->mutation.why : "never answered");
  test::run_paced(world, [] { return false; }, std::chrono::seconds(5));

  nodes.restart(2);
  ASSERT_TRUE(stores.up(2));
  (void)open_registers(world, stores, 2);
  nodes.network().heal();

  auto notices = std::make_shared<std::vector<CaughtUp>>();
  const auto watch = stores.api(2).heads().watch_caught_up(space, world.io.get_executor(), [notices](CaughtUp notice) { notices->push_back(notice); });
  ASSERT_TRUE(watch.watching) << watch.why;
  EXPECT_TRUE(test::run_paced(world, [&] { return !notices->empty(); }, std::chrono::seconds(60))) << "no caught-up notice within 60 s of the world";
  const auto converged = call<HeadReadEvidence>(
      world, [&](auto executor, auto done) { stores.api(2).heads().read(space, HeadRead::converged, std::chrono::seconds(60), executor, done); });
  ASSERT_TRUE(converged) << "the converged read never posted";
  EXPECT_TRUE(converged->finished) << converged->why;
  // Node 0 is asked only once it hears the others again. From Dannan 0.16.0 the simulated transport
  // closes a route silent for two seconds, as the real client's health pass does, and a route comes
  // back with the first exchange across it: the membership pass begun during the split first waits
  // out its exchange budget on the peers it could not reach. Until then node 0's converged read is a
  // majority of itself and asks nobody.
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); })) << "the roster was not whole again after the heal";
  EXPECT_TRUE(reads(world, stores, 0, space, "k", bytes("last"))) << "node 0 never caught up with the head node 2 kept";
  stores.api(2).heads().unwatch_caught_up(space, watch.token);
}

// One peer cut off in the middle of its exchanges holds back neither the peers that answer nor the
// other spaces: nodes 0 and 1 meet again at the moment node 2 goes, and agree on every space within
// the same bound while it stays away. Eight spaces, so that a wait each space pays in turn shows.
TEST(SimStore, TwoNodesThatMeetAgreeOnEverySpaceWhileAThirdIsCutOff) {
  World world(41);
  NetworkFaults faults;
  faults.max_delay_ms = 20;
  faults.in_order = true;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  // A deployed node's, past the bound: the fixture's 2 s would have node 2 dead, and asked nothing,
  // before its silence cost more than the first space.
  nodes.configure = [](size_t, dannan::NodeConfig& config) { config.dead_after = std::chrono::seconds(30); };
  test::SimStoreOptions options;
  options.maintenance = true;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  std::vector<heads::SpaceId> spaces(8);
  for (size_t i = 0; i < 3; ++i)
    for (size_t s = 0; s < spaces.size(); ++s) spaces[s] = open_registers(world, stores, i, "test/sim-" + std::to_string(s));

  nodes.network().partition({{0, 2}, {1}});
  for (const auto& space : spaces) {
    ASSERT_TRUE(put_key(world, stores, 0, space, "zero"));
    ASSERT_TRUE(put_key(world, stores, 1, space, "one"));
  }
  test::run_paced(world, [] { return false; }, std::chrono::milliseconds(500));
  // A partition only adds to what is cut: the first is healed, in the same moment of the world.
  nodes.network().heal();
  nodes.network().partition({{0, 1}, {2}});
  EXPECT_TRUE(agree_by_maintenance(world, stores, spaces)) << "not within 15 s of the world, node 2 still cut off";
  const auto met = nodes.node(0).context().nodes().active();
  EXPECT_TRUE(std::any_of(met.begin(), met.end(), [&](const auto& record) { return record.id == nodes.id(1); })) << "nodes 0 and 1 never met";
  EXPECT_TRUE(std::any_of(met.begin(), met.end(), [&](const auto& record) { return record.id == nodes.id(2); })) << "node 2 was dead, so nobody asked it";
  nodes.network().heal();
}

// Law 4: a stop does not wait on maintenance's survey of a peer cut off. The survey's own limit is
// 30 s of the world; the stop cancels the call.
TEST(SimStore, AStopDoesNotWaitOutASurveyOfAPeerCutOff) {
  World world(42);
  NetworkFaults faults;
  faults.max_delay_ms = 20;
  faults.in_order = true;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.maintenance = true;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 2; ++i) space = open_registers(world, stores, i);
  nodes.network().partition({{0}, {1}});
  // What node 0 now references is surveyed at its next pass, and node 1 answers nothing.
  ASSERT_TRUE(put_key(world, stores, 0, space, "zero"));
  test::run_paced(world, [] { return false; }, std::chrono::milliseconds(2500));

  const auto began = world.now_ms();
  nodes.stop(0);
  EXPECT_LT(world.now_ms() - began, 5000u) << "the stop waited on the peer cut off";
  nodes.network().heal();
}

// A majority commit on the two-node side of a three-node split lands whichever node is cut off,
// with maintenance on: the one reachable peer makes the majority, and neither the offer to the
// peer cut off nor maintenance's survey of it holds the commit past its caller's deadline.
// Ilmarinen's finding on b2d6ca3 (2026-12-02): cut 0, 1, 2 in turn in one world, each healed
// before the next; with node 2 cut, a commit on node 0 ran about 300 s, the call deadline.
TEST(SimStore, AMajorityCommitLandsWithAnyOneNodeCutOffInTurn) {
  const TakesUnder whole{std::chrono::seconds(120)};
  World world(23);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  // A tree-shaped space's nodes are objects: each store keeps DATA, as Ilmarinen's do.
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.maintenance = true;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  auto spec = test::founded_spec("test/majority");
  spec.majority = true;
  heads::SpaceId space;
  for (size_t i = 0; i < 3; ++i) {
    const auto opened = call<SpaceOpened>(world, [&](auto executor, auto done) { stores.api(i).heads().open(spec, deadline, executor, done); });
    ASSERT_TRUE(opened && opened->opened) << (opened ? opened->why : "never answered");
    space = opened->space;
  }
  const auto commit = [&](size_t on, const std::string& key) {
    return call<MutationEvidence>(world, [&](auto executor, auto done) {
      stores.api(on).heads().mutate_delta(
          space, test::neutral_mutation([key](test::NeutralEditing& editing) { editing.delta.upsert_keys[key] = test::make_group(1); }), deadline, executor,
          done);
    });
  };
  const auto first = commit(0, "first");
  ASSERT_TRUE(first && first->finished) << (first ? first->why : "never answered");

  for (size_t cut = 0; cut < 3; ++cut) {
    SCOPED_TRACE("cut off: node " + std::to_string(cut));
    const size_t on = (cut + 1) % 3;
    nodes.network().partition({{cut}, {on, (cut + 2) % 3}});
    const auto began = std::chrono::steady_clock::now();
    const auto here = commit(on, "cut-" + std::to_string(cut));
    const auto took = std::chrono::steady_clock::now() - began;
    nodes.network().heal();
    ASSERT_TRUE(here) << "on node " << on << ": never answered";
    EXPECT_TRUE(here->finished) << "on node " << on << ": " << here->why;
    EXPECT_LT(took, std::chrono::seconds(60)) << "on node " << on;
    ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  }
}

// The first commit in a new space, made under a split: what the space's founding asks of the
// peers the roster still lists, before it has dropped the ones cut off, must not outlast a
// caller's deadline. (Ilmarinen's finding, 2026-11-30: the commit hung to its 10 s deadline.)
TEST(SimStore, TheFirstCommitInANewSpaceUnderASplitLands) {
  World world(16);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 3; ++i) space = open_registers(world, stores, i);

  nodes.network().partition({{0}, {1, 2}});
  const auto split = call<RegisterEvidence>(
      world, [&](auto executor, auto done) { stores.api(0).registers().commit(space, {heads::RegisterOp::put("k", bytes("v"))}, deadline, executor, done); });
  nodes.network().heal();
  ASSERT_TRUE(split);
  EXPECT_TRUE(split->mutation.finished) << split->mutation.why;
}

// The first commit into a new space on either side of a two-node split made a moment ago finishes
// within a 5 s deadline (Lir's heal test, 2026-12-23: it took 5 s, the founding survey's 2.5 s and
// the founding record's offer to the peer cut off, 2.5 s more). Each side founds on its own (R3):
// the survey and the founding share the caller's deadline, and the founding waits on no peer.
TEST(SimStore, TheFirstCommitOnEachSideOfAFreshSplitFinishesWithinItsDeadline) {
  World world(19);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 2; ++i) space = open_registers(world, stores, i);
  nodes.network().partition({{0}, {1}});
  for (size_t on = 0; on < 2; ++on) {
    const auto start = world.now_ms();
    const auto written = call<RegisterEvidence>(world, [&](auto executor, auto done) {
      stores.api(on).registers().commit(space, {heads::RegisterOp::put("k" + std::to_string(on), bytes("v"))}, std::chrono::milliseconds(5000), executor, done);
    });
    const auto took = world.now_ms() - start;
    ASSERT_TRUE(written) << "on node " << on;
    EXPECT_EQ(written->mutation.settled, MutationSettled::finished) << "on node " << on << ": " << written->mutation.why;
    EXPECT_LT(took, 4000u) << "on node " << on << ": the founding survey, 2.5 s, and the commit";
  }
  nodes.network().heal();
}

// A deadline too short for the founding survey refuses the first commit, and the node founds
// nothing (the coordinator's condition, 2026-12-23): a peer it could not hear in that time may hold
// the space, so a founding here could fork it. The refusal says so in time, and the space is
// founded later from the peer that holds it.
TEST(SimStore, AFirstCommitWhoseDeadlineCutsTheFoundingSurveyShortIsRefusedAndFoundsNothing) {
  World world(20);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 2; ++i) space = open_registers(world, stores, i);
  nodes.network().partition({{0}, {1}});
  // Node 1 is still on node 0's roster, silent: its answer may yet say it holds the space. Once
  // node 0 counts it absent, founding alone is right (present nodes found), so the commit comes first.
  const auto roster = nodes.node(0).context().nodes().active();
  ASSERT_TRUE(std::any_of(roster.begin(), roster.end(), [&](const auto& record) { return record.id == nodes.id(1); }))
      << "node 1 left node 0's roster before the commit; the case needs it present and silent";
  const auto start = world.now_ms();
  const auto refused = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(0).registers().commit(space, {heads::RegisterOp::put("b", bytes("0"))}, std::chrono::milliseconds(1500), executor, done);
  });
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->mutation.settled, MutationSettled::refused) << refused->mutation.why;
  EXPECT_FALSE(refused->mutation.outcome);
  EXPECT_NE(refused->mutation.why.find("not founded"), std::string::npos) << refused->mutation.why;
  EXPECT_LT(world.now_ms() - start, 1500u) << "refused before the deadline, not answered by it";

  // Node 1 founds on its side, with time enough.
  const auto there = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(1).registers().commit(space, {heads::RegisterOp::put("a", bytes("1"))}, std::chrono::milliseconds(5000), executor, done);
  });
  ASSERT_TRUE(there && there->mutation.finished) << (there ? there->mutation.why : "never answered");
  // Nothing founded here, then or later: no work of that commit runs on past its answer.
  const auto settle_from = world.now_ms();
  ASSERT_TRUE(test::run_paced(world, [&] { return world.now_ms() - settle_from >= 10000; }));
  // The heads as held, which reads no peer and so founds nothing itself.
  const auto here = stores.api(0).heads().heads(space);
  ASSERT_TRUE(here.known) << here.why;
  EXPECT_LE(here.report.preferred.generation, 1u) << "node 0 founded the space it was refused";

  // Healed, node 0's next commit stands on node 1's history, not a founding of its own.
  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto after = call<RegisterEvidence>(
      world, [&](auto executor, auto done) { stores.api(0).registers().commit(space, {heads::RegisterOp::put("b", bytes("0"))}, deadline, executor, done); });
  ASSERT_TRUE(after && after->mutation.finished) << (after ? after->mutation.why : "never answered");
  const auto got = call<RegisterRead>(world, [&](auto executor, auto done) { stores.api(0).registers().get(space, "a", deadline, executor, done); });
  ASSERT_TRUE(got && got->finished);
  EXPECT_TRUE(got->value) << "node 0's commit did not stand on node 1's founding";
}

// Dannan caps the adverts a node carries (64 on 0.15.0), and each exchanged space takes two: its
// generation and its write copies. A space opened past the cap still opens and commits, by notice,
// but its peers no longer see its generation. The open says so; the space's status counts every
// refused advert with the last reason; and the warning is written at most once a minute, however
// often the space commits, on the world's clock. The minute is ExchangeOptions' default; the case
// runs with ten seconds of it, so the world need not be paced through a whole minute.
TEST(SimStore, ASpaceOpenedPastTheAdvertCapSaysSoAndWarnsAtMostOnceAMinute) {
  World world(21);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  constexpr size_t cap = 24;
  nodes.configure = [](size_t, dannan::NodeConfig& config) { config.roster_limits.records.max_adverts = cap; };
  EXPECT_EQ(heads::ExchangeOptions{}.advert_warn_interval, std::chrono::minutes(1));
  test::SimStoreOptions options;
  options.configure = [](size_t, NodeOptions& node) { node.exchange.advert_warn_interval = std::chrono::seconds(10); };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto adverts = [&] { return nodes.node(0).context().nodes().self().adverts.size(); };
  ASSERT_LT(adverts() + 2, cap) << "the node's own adverts leave no room for a space";
  const auto open_on_0 = [&](const std::string& name) {
    return call<SpaceOpened>(world,
                             [&](auto executor, auto done) { stores.api(0).registers().open(name, Context::Registers::defaults(), deadline, executor, done); });
  };
  // Filled to the cap. A space with room for both its adverts is not flagged.
  for (size_t s = 0; adverts() < cap; ++s) {
    ASSERT_LT(s, cap) << "the spaces took no adverts";
    const bool room = adverts() + 2 <= cap;
    const auto opened = open_on_0("test/fits-" + std::to_string(s));
    ASSERT_TRUE(opened && opened->opened) << (opened ? opened->why : "never answered");
    if (room) {
      EXPECT_FALSE(opened->adverts_refused) << opened->adverts_why;
    }
  }

  const auto over = open_on_0("test/over");
  ASSERT_TRUE(over && over->opened) << (over ? over->why : "never answered");
  EXPECT_TRUE(over->adverts_refused) << "the open did not say its adverts were refused";
  EXPECT_NE(over->adverts_why.find("advert"), std::string::npos) << over->adverts_why;
  (void)open_registers(world, stores, 1, "test/over");
  const auto at_open = stores.api(0).heads().heads(over->space);
  ASSERT_TRUE(at_open.known) << at_open.why;
  EXPECT_GE(at_open.status.adverts_refused, 2u) << "the generation and the write copies were both refused";
  EXPECT_FALSE(at_open.status.advert_refused_why.empty());

  // It commits all the same, three times inside the interval: each commit's generation is refused
  // again and counted, and no second warning is written.
  for (int i = 0; i < 3; ++i) ASSERT_TRUE(put_key(world, stores, 0, over->space, "v" + std::to_string(i)));
  const auto committed = stores.api(0).heads().heads(over->space);
  EXPECT_GT(committed.status.adverts_refused, at_open.status.adverts_refused) << "a commit's refused generation was not counted";
  EXPECT_EQ(committed.status.advert_warnings, 1u) << "warned more than once inside the interval";
  EXPECT_TRUE(reads(world, stores, 1, over->space, "k", bytes("v2"))) << "the peer did not see the commit by notice";

  // The interval on, by the world's clock, the next refusal warns once more.
  const auto from = world.now_ms();
  ASSERT_TRUE(test::run_paced(world, [&] { return world.now_ms() - from >= 11000; }));
  ASSERT_TRUE(put_key(world, stores, 0, over->space, "v3"));
  EXPECT_EQ(stores.api(0).heads().heads(over->space).status.advert_warnings, 2u);
}

// A node stops promptly whatever its peers do (law 4: an ordinary stop always works). Stopped in
// the middle of a split, with the head replicator offering a commit's claims to a peer cut off,
// the stop cancels that call rather than waiting out its deadline (it waited up to the exchange's
// five minutes, 2026-11-30).
TEST(SimStore, ANodeStopsPromptlyInTheMiddleOfASplit) {
  World world(17);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 3; ++i) space = open_registers(world, stores, i);
  const auto before = call<RegisterEvidence>(
      world, [&](auto executor, auto done) { stores.api(0).registers().commit(space, {heads::RegisterOp::put("k", bytes("one"))}, deadline, executor, done); });
  ASSERT_TRUE(before && before->mutation.finished);

  nodes.network().partition({{0}, {1, 2}});
  const auto split = call<RegisterEvidence>(
      world, [&](auto executor, auto done) { stores.api(0).registers().commit(space, {heads::RegisterOp::put("k", bytes("two"))}, deadline, executor, done); });
  ASSERT_TRUE(split && split->mutation.finished);
  // The replicator now offers the commit across the split, and nothing answers.
  (void)test::run_paced(world, [] { return false; }, std::chrono::milliseconds(500));

  const auto began = std::chrono::steady_clock::now();
  nodes.stop(0);
  const auto took = std::chrono::steady_clock::now() - began;
  EXPECT_LT(took, std::chrono::seconds(15)) << "the stop waited " << std::chrono::duration_cast<std::chrono::seconds>(took).count() << " s on a peer cut off";
  nodes.network().heal();
}

// Whether node `i` sees none of the others as present.
bool alone(SimNodes& nodes, size_t i) {
  const auto roster = nodes.node(i).context().nodes().active();
  return std::none_of(roster.begin(), roster.end(), [&](const auto& record) { return record.id != nodes.id(i); });
}

store::WriteEvidence write_persisted(World& world, test::SimStore& stores, size_t i, const store::Bytes& data, Durability level = Durability::persisted) {
  WriteOptions options;
  options.ack_level = level;
  const auto written =
      call<store::WriteEvidence>(world, [&](auto executor, auto done) { stores.api(i).objects().write(data, options, deadline, executor, done); });
  EXPECT_TRUE(written) << "the write never answered";
  return written.value_or(store::WriteEvidence{});
}

// The count node `i` publishes as `name`, as an operator reads it.
std::optional<uint64_t> published(SimNodes& nodes, test::SimStore& stores, size_t i, const std::string& name) {
  stores.node(i).publish_status();
  const auto snapshot = nodes.node(i).context().status().snapshot();
  const auto found = snapshot.values.find(name);
  if (found == snapshot.values.end()) return std::nullopt;
  return std::get<uint64_t>(found->second);
}

std::optional<store::Bytes> read_object(World& world, test::SimStore& stores, size_t i, const ObjectId& id) {
  const auto got = call<ReadResult>(world, [&](auto executor, auto done) { stores.api(i).objects().read(id, {}, deadline, executor, done); });
  if (!got || !got->object) return std::nullopt;
  return got->object->bytes;
}

// Owed copies (Ilmarinen's live cluster, the maintainer's decision, 2026-12-03): an object
// written `persisted` on a node alone owes its set the copies it could not make, and pays them
// when the members come back, so it is read after its writer goes. The copy count shows it.
TEST(SimStore, AnObjectWrittenAloneIsCopiedWhenItsPeersReturnAndReadAfterItsWriterGoes) {
  World world(31);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.keeps_backend = true;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));

  nodes.stop(0);
  nodes.stop(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return alone(nodes, 2); })) << "node 2 never saw its peers go";
  const auto data = bytes("a push taken by a node alone");
  const auto written = write_persisted(world, stores, 2, data);
  ASSERT_TRUE(written.met) << "the persisted write did not land here";
  const auto id = written.id;
  EXPECT_EQ(stores.node(2).store().owed_count(), 1u) << "the write records the copies it owes";
  EXPECT_EQ(published(nodes, stores, 2, "dagda.store.owed"), 1u);

  nodes.start(0);
  nodes.start(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  ASSERT_TRUE(test::run_paced(world, [&] { return stores.api(0).objects().has(id) && stores.api(1).objects().has(id); }))
      << "the owed copies never reached the returning nodes";
  ASSERT_TRUE(test::run_paced(world, [&] { return stores.node(2).store().owed_count() == 0; })) << "the debt was never paid";
  EXPECT_EQ(published(nodes, stores, 2, "dagda.store.owed"), 0u);

  const auto count =
      call<store::DistributedStore::CopyCount>(world, [&](auto executor, auto done) { stores.api(2).objects().copies(id, deadline, executor, done); });
  ASSERT_TRUE(count);
  EXPECT_EQ(count->wanted, 3u);
  EXPECT_EQ(count->held, 3u);
  EXPECT_TRUE(count->unanswered.empty());
  EXPECT_TRUE(count->absent.empty());
  EXPECT_FALSE(count->owed);

  nodes.stop(2);
  EXPECT_EQ(read_object(world, stores, 0, id), data) << "node 0 could not read it with its writer gone";
  EXPECT_EQ(read_object(world, stores, 1, id), data) << "node 1 could not read it with its writer gone";
}

// CONTROL owed copies (the maintainer's decision, 2026-12-06, Ilmarinen's check 7; contract 8): a
// CONTROL object offered and claimed on every node by a node alone owes the rest, and pays it,
// object and claim under the same dot, as the nodes come back; the CONTROL copy count shows it.
TEST(SimStore, AControlObjectOfferedAndClaimedAloneReachesEveryNodeWhenTheyReturn) {
  World world(33);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.keeps_backend = true;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));

  nodes.stop(0);
  nodes.stop(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return alone(nodes, 2); })) << "node 2 never saw its peers go";
  const auto data = bytes("a head space's node, written by a node alone");
  const auto id = store::object_id(data);
  ASSERT_TRUE(stores.api(2).control().put(id, data));
  // Alone, the offer asks no peer.
  (void)stores.api(2).control().offer({id});
  const contract::RetentionDot dot{nodes.id(2), 1};
  const auto claimed = call<ClaimEvidence>(world, [&](auto executor, auto done) {
    stores.api(2).claims().retain(contract::RetentionClass::control, {id}, dot, WriteScope{}, deadline, executor, done, Context::Claims::Scope::every_node);
  });
  ASSERT_TRUE(claimed) << "the claim never answered";
  EXPECT_TRUE(stores.api(2).claims().retained(contract::RetentionClass::control, id));
  EXPECT_GT(stores.node(2).store().control_owed_count(), 0u) << "the offer and the claim record what they owe";
  EXPECT_EQ(published(nodes, stores, 2, "dagda.store.owed_control"), stores.node(2).store().control_owed_count());

  nodes.start(0);
  nodes.start(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  ASSERT_TRUE(test::run_paced(world, [&] {
    for (size_t i = 0; i < 2; ++i)
      if (!stores.api(i).control().has(id) || !stores.api(i).claims().retained(contract::RetentionClass::control, id)) return false;
    return true;
  })) << "the owed object or claim never reached the returning nodes";
  ASSERT_TRUE(test::run_paced(world, [&] { return stores.node(2).store().control_owed_count() == 0; })) << "the debt was never paid";
  EXPECT_EQ(published(nodes, stores, 2, "dagda.store.owed_control"), 0u);

  const auto count =
      call<store::DistributedStore::CopyCount>(world, [&](auto executor, auto done) { stores.api(2).control().copies(id, deadline, executor, done); });
  ASSERT_TRUE(count);
  EXPECT_EQ(count->wanted, 3u);
  EXPECT_EQ(count->held, 3u);
  EXPECT_TRUE(count->unanswered.empty());
  EXPECT_TRUE(count->absent.empty());
  EXPECT_FALSE(count->owed);

  nodes.stop(2);
  EXPECT_EQ(stores.api(0).control().get(id), data);
  EXPECT_EQ(stores.api(1).control().get(id), data);
}

// The options the two cases below share: calls of two seconds, and the owed pass every second.
void owes_quickly(size_t, NodeOptions& node) {
  node.store.control_call = std::chrono::seconds(2);
  node.store.metadata_call = std::chrono::seconds(2);
  node.store.control_no_progress = std::chrono::seconds(2);
  node.store.owed_retry = std::chrono::seconds(1);
}

// A CONTROL debt outlives its node's own copy (the coordinator's agreement, 2026-12-16): a peer
// that does not answer has not said it lacks the object, so the debt stays, and is paid from that
// peer's copy once it can be reached.
TEST(SimStore, AControlDebtWhoseLocalCopyIsLostIsKeptWhileAPeerIsSilentAndPaidFromThatPeer) {
  World world(45);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  // A cut leaves the peers listed as present: nothing marks them dead during the case.
  nodes.configure = [](size_t, dannan::NodeConfig& config) { config.dead_after = std::chrono::seconds(600); };
  test::SimStoreOptions options;
  options.configure = owes_quickly;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto data = bytes("a node of a tree whose last copy is on a peer that is cut off");
  const auto id = store::object_id(data);
  ASSERT_TRUE(stores.api(0).control().put(id, data));
  ASSERT_TRUE(stores.api(1).control().put(id, data));

  // Neither peer's answers reach node 0, and nothing of node 0's reaches node 2.
  nodes.network().block(1, 0);
  nodes.network().block(2, 0);
  nodes.network().block(0, 2);
  const auto offered =
      call<store::ControlOffer>(world, [&](auto executor, auto done) { stores.api(0).control().offer({id}, std::chrono::milliseconds(2000), executor, done); });
  ASSERT_TRUE(offered) << "the offer never answered";
  ASSERT_GT(stores.node(0).store().control_owed_count(), 0u) << "the offer owes the peers it gave up on";
  stores.node(0).control().remove(id);
  ASSERT_FALSE(stores.api(0).control().has(id));

  // Several passes, each ending with no answer from either peer.
  EXPECT_FALSE(test::run_paced(
      world, [&] { return stores.node(0).store().control_owed_count() == 0; }, std::chrono::seconds(15)))
      << "the debt was forgotten on silence";

  nodes.network().heal();
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.api(0).control().has(id) && stores.api(2).control().has(id); }))
      << "node 1's copy never reached the others";
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.node(0).store().control_owed_count() == 0; })) << "the debt was never paid";
}

// The other half: a node that is away has not answered either, and a debt is given up once every
// node known has said it does not hold the object.
TEST(SimStore, AControlDebtIsForgottenOnceEveryNodeKnownHasSaidItDoesNotHoldTheObject) {
  World world(46);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.configure = owes_quickly;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  nodes.stop(2);
  ASSERT_TRUE(test::run_paced(world, [&] { return nodes.node(0).context().nodes().active().size() == 2; })) << "node 0 never saw node 2 go";

  const auto data = bytes("a node of a tree that no node holds any more");
  const auto id = store::object_id(data);
  ASSERT_TRUE(stores.api(0).control().put(id, data));
  const auto offered =
      call<store::ControlOffer>(world, [&](auto executor, auto done) { stores.api(0).control().offer({id}, std::chrono::milliseconds(2000), executor, done); });
  ASSERT_TRUE(offered) << "the offer never answered";
  ASSERT_GT(stores.node(0).store().control_owed_count(), 0u) << "the offer owes the node that is away";
  stores.node(0).control().remove(id);
  stores.node(1).control().remove(id);

  EXPECT_FALSE(test::run_paced(
      world, [&] { return stores.node(0).store().control_owed_count() == 0; }, std::chrono::seconds(10)))
      << "the debt was forgotten with a node away that may hold the object";

  nodes.start(2);
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.node(0).store().control_owed_count() == 0; }))
      << "every node said it does not hold the object, and the debt stayed";
}

// A writer restarted alone still knows its peers, from the roster it kept on disk: nothing it owes
// is paid while they are away, and it pays them when they come back.
TEST(SimStore, AWriterRestartedAloneKeepsItsDataDebtUntilItsPeersReturn) {
  World world(47);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.configure = owes_quickly;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  nodes.stop(0);
  nodes.stop(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return alone(nodes, 2); }));
  const auto written = write_persisted(world, stores, 2, bytes("owed by a writer that restarts alone"));
  ASSERT_TRUE(written.met);

  nodes.stop(2);
  nodes.start(2);
  ASSERT_TRUE(stores.up(2));
  // Many passes, with neither peer heard of since the start.
  EXPECT_FALSE(test::run_paced(
      world, [&] { return stores.node(2).store().owed_count() == 0; }, std::chrono::seconds(15)))
      << "the debt was forgotten by a writer restarted alone";

  nodes.start(0);
  ASSERT_TRUE(test::run_paced(world, [&] { return stores.api(0).objects().has(written.id); })) << "the first peer back was never paid";
  // One of the two is still unheard of.
  EXPECT_FALSE(test::run_paced(
      world, [&] { return stores.node(2).store().owed_count() == 0; }, std::chrono::seconds(15)))
      << "the debt was forgotten with a member still unheard of";

  nodes.start(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return stores.api(1).objects().has(written.id); })) << "the second peer back was never paid";
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.node(2).store().owed_count() == 0; })) << "the debt was never paid";
}

// A copy the write was acknowledged on, on a peer that is away while a register that names it is
// committed: the claim on that copy is owed, and made when the peer returns. Unclaimed, the copy
// rests on the grace and on the peer hearing the head. With `restarts` the writer stops in between
// and opens no space again, so what it owes can only come from its disk.
void a_claim_on_a_peer_away_is_made_on_its_return(uint64_t seed, bool restarts) {
  World world(seed);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.configure = owes_quickly;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto space = open_registers(world, stores, 2);
  const auto written = write_persisted(world, stores, 2, bytes("held by three before a register names it"));
  ASSERT_TRUE(written.met);
  ASSERT_TRUE(test::run_paced(world, [&] { return stores.api(0).objects().has(written.id) && stores.api(1).objects().has(written.id); }))
      << "the peers never held their copies";
  ASSERT_TRUE(test::run_paced(world, [&] { return stores.node(2).store().owed_count() == 0; })) << "copies were still owed";

  nodes.stop(0);
  nodes.stop(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return alone(nodes, 2); }));
  const auto named = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(2).registers().commit(space, {heads::RegisterOp::put("k", bytes("names it"), {written.id})}, deadline, executor, done);
  });
  ASSERT_TRUE(named) << "the commit never answered";
  ASSERT_TRUE(named->mutation.finished) << named->mutation.why;
  ASSERT_TRUE(stores.api(2).claims().retained(contract::RetentionClass::data, written.id)) << "the writer's own copy is claimed by the commit";
  if (restarts) {
    nodes.stop(2);
    nodes.start(2);
    ASSERT_TRUE(stores.up(2));
  }

  nodes.start(0);
  nodes.start(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  for (size_t i = 0; i < 2; ++i) {
    ASSERT_TRUE(stores.api(i).objects().has(written.id));
    EXPECT_TRUE(test::run_paced(world, [&] { return stores.api(i).claims().retained(contract::RetentionClass::data, written.id); }))
        << "node " << i << " holds a copy the register names, and was never given its claim";
  }
}

TEST(SimStore, AClaimOwedToAHolderThatWasAwayIsMadeWhenItReturns) { a_claim_on_a_peer_away_is_made_on_its_return(71, false); }

TEST(SimStore, AClaimOwedToAHolderThatWasAwayOutlivesTheWritersRestart) { a_claim_on_a_peer_away_is_made_on_its_return(72, true); }

// The peers are listed as present and what the writer sends them is lost: the attempt to claim on
// them ends unmade. It is made again once they can be reached, not logged and forgotten.
TEST(SimStore, AClaimWhoseAttemptFailedIsMadeOnceThePeersCanBeReached) {
  World world(73);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  // Nothing marks a peer dead during the case, so no return of theirs prompts the claim.
  nodes.configure = [](size_t, dannan::NodeConfig& config) { config.dead_after = std::chrono::seconds(600); };
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.configure = owes_quickly;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto space = open_registers(world, stores, 2);
  const auto written = write_persisted(world, stores, 2, bytes("held by three before a register names it"));
  ASSERT_TRUE(written.met);
  ASSERT_TRUE(test::run_paced(world, [&] { return stores.api(0).objects().has(written.id) && stores.api(1).objects().has(written.id); }))
      << "the peers never held their copies";
  ASSERT_TRUE(test::run_paced(world, [&] { return stores.node(2).store().owed_count() == 0; })) << "copies were still owed";

  nodes.network().block(2, 0);
  nodes.network().block(2, 1);
  const auto named = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(2).registers().commit(space, {heads::RegisterOp::put("k", bytes("names it"), {written.id})}, deadline, executor, done);
  });
  ASSERT_TRUE(named) << "the commit never answered";
  ASSERT_TRUE(named->mutation.finished) << named->mutation.why;
  const auto claimed = [&](size_t i) { return stores.api(i).claims().retained(contract::RetentionClass::data, written.id); };
  // Past the bound of one attempt, so the first has ended.
  EXPECT_FALSE(test::run_paced(world, [&] { return claimed(0) || claimed(1); }, std::chrono::seconds(30))) << "the cut did not hold";

  nodes.network().heal();
  for (size_t i = 0; i < 2; ++i)
    EXPECT_TRUE(test::run_paced(world, [&] { return claimed(i); })) << "node " << i << " was never given the claim whose first attempt failed";
}

// SimNodes has every node start from node 0, so two others never meet while it is still to come. For a case in
// which node 0 joins last, they start from node 1, and so does it.
void starts_from_node_1(SimNodes& nodes) {
  nodes.configure = [before = nodes.configure](size_t i, dannan::NodeConfig& config) {
    if (before) before(i, config);
    if (i != 1) config.bootstrap = {{"127.0.0.1", dannan::test::sim::SimNetwork::port_of(1)}};
  };
}

// The members node `i`'s status names under `line`; "no such line" when it has none.
std::string members_named(SimNodes& nodes, test::SimStore& stores, size_t i, const std::string& line) {
  stores.node(i).publish_status();
  const auto values = nodes.node(i).context().status().snapshot().values;
  const auto found = values.find("dagda.store." + line);
  return found == values.end() ? "no such line" : std::get<std::string>(found->second);
}

// A store's first pass over what it owes marks every member it knows of, once. That pass waits on the machine's
// clock and not the case's, so it may come after a member that joins later, whose claims the walk then makes
// whatever placed its copies. Only a walk that ends clears node 1's mark here, so the first pass is over by then.
void see_the_first_pass_out(World& world, SimNodes& nodes, test::SimStore& stores, const heads::SpaceId& space) {
  nodes.stop(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return alone(nodes, 2); }));
  const auto written = write_persisted(world, stores, 2, bytes("named while node 1 was away"));
  ASSERT_TRUE(written.met);
  const auto named = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(2).registers().commit(space, {heads::RegisterOp::put("away", bytes("names it"), {written.id})}, deadline, executor, done);
  });
  ASSERT_TRUE(named) << "the commit never answered";
  ASSERT_TRUE(named->mutation.finished) << named->mutation.why;
  ASSERT_TRUE(test::run_paced(world, [&] { return !members_named(nodes, stores, 2, "claims_behind").empty(); })) << "node 1 was never marked";
  nodes.start(1);
  // Whether node `i` has `peer` present, and with the advert of a node whose store is open.
  const auto sees = [&](size_t i, size_t peer) -> std::string {
    for (const auto& record : nodes.node(i).context().nodes().active())
      if (record.id == nodes.id(peer)) return record.adverts.contains(store::extents_advert) ? "with its store" : "with no store open";
    return "not at all";
  };
  EXPECT_TRUE(test::run_paced(world, [&] { return sees(2, 1) == "with its store"; })) << "node 1 never came back: node 2 sees it " << sees(2, 1);
  ASSERT_TRUE(test::run_paced(world, [&] { return members_named(nodes, stores, 2, "claims_behind").empty(); }))
      << "node 1 was never walked: node 2 sees it " << sees(2, 1) << ", it sees node 2 " << sees(1, 2) << "; owed copies "
      << stores.node(2).store().owed_count() << ", control " << stores.node(2).store().control_owed_count() << "; node 1 holds the copy "
      << stores.api(1).objects().has(written.id) << ", its claim " << stores.api(1).claims().retained(contract::RetentionClass::data, written.id);
}

// A member that joins after the commit is owed nothing for it, and is given a copy by repair. That
// copy carries the claims the node placing it holds: a node that never claimed an object never frees
// its copy, so unclaimed it would outlive the register that names it.
TEST(SimStore, ACopyRepairPlacesOnANewMemberIsClaimedThere) {
  World world(74);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.configure = owes_quickly;
  test::SimStore stores(nodes, options);
  starts_from_node_1(nodes);
  nodes.start(1);
  nodes.start(2);
  ASSERT_TRUE(
      test::run_paced(world, [&] { return nodes.node(1).context().nodes().active().size() == 2 && nodes.node(2).context().nodes().active().size() == 2; }));
  const auto space = open_registers(world, stores, 2);
  const auto written = write_persisted(world, stores, 2, bytes("named before the third member joined"));
  ASSERT_TRUE(written.met);
  const auto named = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(2).registers().commit(space, {heads::RegisterOp::put("k", bytes("names it"), {written.id})}, deadline, executor, done);
  });
  ASSERT_TRUE(named) << "the commit never answered";
  ASSERT_TRUE(named->mutation.finished) << named->mutation.why;
  ASSERT_TRUE(stores.api(2).claims().retained(contract::RetentionClass::data, written.id));
  ASSERT_NO_FATAL_FAILURE(see_the_first_pass_out(world, nodes, stores, space));

  nodes.start(0);
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  for (int pass = 0; pass < 20 && !stores.api(0).objects().has(written.id); ++pass) {
    auto repaired = std::async(std::launch::async, [&] { (void)stores.node(2).run_maintenance_once(); });
    ASSERT_TRUE(test::run_paced(world, [&] { return repaired.wait_for(std::chrono::seconds(0)) == std::future_status::ready; })) << "a pass never ended";
    repaired.get();
    // A pass starts a copy and does not wait for it, and moves the world on by hardly a millisecond.
    (void)test::run_paced(world, [&] { return stores.api(0).objects().has(written.id); }, std::chrono::seconds(1));
  }
  ASSERT_TRUE(stores.api(0).objects().has(written.id)) << "no copy was ever placed on the new member";
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.api(0).claims().retained(contract::RetentionClass::data, written.id); }))
      << "the copy placed on the new member has no claim";
}

// The same for a CONTROL object's offer and its claim on every node.
TEST(SimStore, AWriterRestartedAloneKeepsItsControlDebtsUntilItsPeersReturn) {
  World world(48);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.configure = owes_quickly;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  nodes.stop(0);
  nodes.stop(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return alone(nodes, 2); }));
  const auto data = bytes("a node of a tree, owed by a writer that restarts alone");
  const auto id = store::object_id(data);
  ASSERT_TRUE(stores.api(2).control().put(id, data));
  (void)stores.api(2).control().offer({id});
  const contract::RetentionDot dot{nodes.id(2), 1};
  const auto claimed = call<ClaimEvidence>(world, [&](auto executor, auto done) {
    stores.api(2).claims().retain(contract::RetentionClass::control, {id}, dot, WriteScope{}, deadline, executor, done, Context::Claims::Scope::every_node);
  });
  ASSERT_TRUE(claimed) << "the claim never answered";
  const auto owed = stores.node(2).store().control_owed_count();
  ASSERT_EQ(owed, 2u) << "the offer and the claim record what they owe";

  nodes.stop(2);
  nodes.start(2);
  ASSERT_TRUE(stores.up(2));
  ASSERT_TRUE(stores.api(2).control().has(id));
  EXPECT_FALSE(test::run_paced(
      world, [&] { return stores.node(2).store().control_owed_count() < owed; }, std::chrono::seconds(15)))
      << "a debt was forgotten by a writer restarted alone";

  nodes.start(0);
  nodes.start(1);
  EXPECT_TRUE(test::run_paced(world, [&] {
    for (size_t i = 0; i < 2; ++i)
      if (!stores.api(i).control().has(id) || !stores.api(i).claims().retained(contract::RetentionClass::control, id)) return false;
    return true;
  })) << "the owed object or claim never reached the returning nodes";
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.node(2).store().control_owed_count() == 0; })) << "the debts were never paid";
}

// What ends a debt to members that never return: the operator retires them, and the writer owes
// nothing more.
TEST(SimStore, AWriterRestartedAloneOwesNothingOnceItsPeersAreRetired) {
  World world(49);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.configure = owes_quickly;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  nodes.stop(0);
  nodes.stop(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return alone(nodes, 2); }));
  const auto written = write_persisted(world, stores, 2, bytes("owed to two nodes that never come back"));
  ASSERT_TRUE(written.met);

  nodes.stop(2);
  nodes.start(2);
  ASSERT_TRUE(stores.up(2));
  ASSERT_TRUE(nodes.node(2).context().nodes().retire(nodes.id(0)));
  ASSERT_TRUE(nodes.node(2).context().nodes().retire(nodes.id(1)));
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.node(2).store().owed_count() == 0; })) << "a debt to retired members stayed";
  EXPECT_TRUE(stores.api(2).objects().has(written.id));
  // No later write counts them either: the set is the writer alone, by both ways of asking.
  EXPECT_EQ(stores.node(2).store().replication_set(written.id).size(), 1u);
  EXPECT_EQ(stores.node(2).store().write_placement(written.id).set.size(), 1u);
}

// A CONTROL object put, offered and claimed on every node by node `i` while it is alone: it then
// owes the offer and the claim.
store::ObjectId owe_control_alone(World& world, SimNodes& nodes, test::SimStore& stores, size_t i, std::string_view text) {
  const auto data = bytes(std::string(text));
  const auto id = store::object_id(data);
  EXPECT_TRUE(stores.api(i).control().put(id, data));
  (void)stores.api(i).control().offer({id});
  const contract::RetentionDot dot{nodes.id(i), 1};
  const auto claimed = call<ClaimEvidence>(world, [&](auto executor, auto done) {
    stores.api(i).claims().retain(contract::RetentionClass::control, {id}, dot, WriteScope{}, deadline, executor, done, Context::Claims::Scope::every_node);
  });
  EXPECT_TRUE(claimed) << "the claim never answered";
  return id;
}

// The same for what is owed of a CONTROL object, its offer and its claim on every node.
TEST(SimStore, ControlDebtsToRetiredMembersEnd) {
  World world(50);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.configure = owes_quickly;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  nodes.stop(0);
  nodes.stop(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return alone(nodes, 2); }));
  const auto id = owe_control_alone(world, nodes, stores, 2, "a node of a tree owed to two nodes that never come back");
  ASSERT_EQ(stores.node(2).store().control_owed_count(), 2u) << "the offer and the claim record what they owe";

  ASSERT_TRUE(nodes.node(2).context().nodes().retire(nodes.id(0)));
  ASSERT_TRUE(nodes.node(2).context().nodes().retire(nodes.id(1)));
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.node(2).store().control_owed_count() == 0; })) << "debts to retired members stayed";
  EXPECT_TRUE(stores.api(2).control().has(id));

  // Nor does a later offer, claim or count name them or owe them anything.
  EXPECT_TRUE(stores.api(2).control().offer({id}).absent.empty());
  const auto count = stores.node(2).store().control_copies(id, deadline);
  EXPECT_EQ(count.wanted, 1u);
  EXPECT_TRUE(count.absent.empty());
  (void)owe_control_alone(world, nodes, stores, 2, "a node of a tree written when the others are retired");
  EXPECT_EQ(stores.node(2).store().control_owed_count(), 0u) << "a retired member was owed what was written since";
}

// A member away for longer than Dannan's horizon (NodeConfig::forget_after, 30 days) is no longer
// known, and is still a member: only an operator's retirement takes it out. The writer cannot say
// what it holds, so what is owed stays owed, and is paid when the member comes back. The horizon
// here is 5 s.
TEST(SimStore, WhatIsOwedToMembersForgottenAtTheHorizonIsPaidWhenTheyReturn) {
  World world(51);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  nodes.configure = [](size_t, dannan::NodeConfig& config) { config.forget_after = std::chrono::seconds(5); };
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.configure = owes_quickly;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  nodes.stop(0);
  nodes.stop(1);
  // Written while they are known and away, so that the debts are recorded.
  ASSERT_TRUE(test::run_paced(world, [&] { return alone(nodes, 2); }));
  const auto written = write_persisted(world, stores, 2, bytes("owed to two members past the horizon"));
  ASSERT_TRUE(written.met);
  const auto control = owe_control_alone(world, nodes, stores, 2, "a node of a tree owed to two members past the horizon");
  const auto& roster = nodes.node(2).context().nodes();
  ASSERT_EQ(roster.roster().size(), 3u) << "the peers were forgotten before the debts were made";
  ASSERT_EQ(stores.node(2).store().owed_count(), 1u);
  ASSERT_EQ(stores.node(2).store().control_owed_count(), 2u);
  ASSERT_TRUE(test::run_paced(world, [&] { return roster.roster().size() == 1; })) << "the peers were never forgotten";
  ASSERT_EQ(roster.members().size(), 3u) << "absence took a member out of the agreed roster";

  // Many passes, with neither peer known.
  EXPECT_FALSE(test::run_paced(
      world, [&] { return stores.node(2).store().owed_count() == 0; }, std::chrono::seconds(10)))
      << "the DATA debt was forgotten with its members";
  EXPECT_EQ(stores.node(2).store().control_owed_count(), 2u) << "a CONTROL debt was forgotten with its members";

  nodes.start(0);
  nodes.start(1);
  EXPECT_TRUE(test::run_paced(world, [&] {
    for (size_t i = 0; i < 2; ++i)
      if (!stores.api(i).objects().has(written.id) || !stores.api(i).control().has(control)) return false;
    return true;
  })) << "what was owed never reached the returning members";
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.node(2).store().owed_count() == 0 && stores.node(2).store().control_owed_count() == 0; }))
      << "the debts were never paid";
}

// What is written once the members away are past the horizon is owed to them as well: the writer
// knows nobody else, and still knows it has members it has not reached.
TEST(SimStore, WhatIsWrittenPastTheHorizonIsOwedToTheForgottenMembers) {
  World world(52);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  nodes.configure = [](size_t, dannan::NodeConfig& config) { config.forget_after = std::chrono::seconds(5); };
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.configure = owes_quickly;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  nodes.stop(0);
  nodes.stop(1);
  // Dannan forgets only a peer past dead_after (30 s) as well as the horizon, and the pacing keeps
  // the world's time behind real time: each wait has its own bound.
  ASSERT_TRUE(test::run_paced(world, [&] { return alone(nodes, 2); }));
  const auto& roster = nodes.node(2).context().nodes();
  ASSERT_TRUE(test::run_paced(world, [&] { return roster.roster().size() == 1; })) << "the peers were never forgotten";
  ASSERT_EQ(roster.members().size(), 3u) << "absence took a member out of the agreed roster";

  const auto written = write_persisted(world, stores, 2, bytes("written with every other member past the horizon"));
  EXPECT_EQ(stores.node(2).store().owed_count(), 1u) << "the DATA write owes nobody";
  const auto control = owe_control_alone(world, nodes, stores, 2, "a node of a tree written with every other member past the horizon");
  EXPECT_EQ(stores.node(2).store().control_owed_count(), 2u) << "the offer and the claim owe nobody";
  std::vector<dannan::identity::NodeId> away{nodes.id(0), nodes.id(1)};
  std::sort(away.begin(), away.end());
  EXPECT_EQ(stores.api(2).control().offer({control}).absent, away);
  const auto count = stores.node(2).store().control_copies(control, deadline);
  EXPECT_EQ(count.wanted, 3u);
  EXPECT_EQ(count.absent, away);

  nodes.start(0);
  nodes.start(1);
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.node(2).store().owed_count() == 0 && stores.node(2).store().control_owed_count() == 0; }))
      << "the debts were never paid";
  for (size_t i = 0; i < 2; ++i) {
    EXPECT_TRUE(stores.api(i).objects().has(written.id)) << i;
    EXPECT_TRUE(stores.api(i).control().has(control)) << i;
  }
}

// Whether node `i` has `peer` in its active roster, with the advert of a node that holds DATA or without it.
bool sees_live(SimNodes& nodes, size_t i, size_t peer, bool holder) {
  const auto roster = nodes.node(i).context().nodes().active();
  return std::any_of(roster.begin(), roster.end(),
                     [&](const auto& record) { return record.id == nodes.id(peer) && record.adverts.contains(store::extents_advert) == holder; });
}

// The order behind AnObjectsOwedCopiesOutliveItsWritersRestart's failures (2026-12-21): a peer known
// by a record made before its store opened is in no replication set, so the debt ended when the
// other peer was paid, and the first never had its copy. Forced here: node 0 is last heard of while
// its store is unopened, and comes back after node 1 has been paid.
TEST(SimStore, ADebtWaitsForAMemberLastHeardOfBeforeItsStoreOpened) {
  World world(53);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  bool recovering = false;
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.configure = owes_quickly;
  options.opens_later = [&](size_t i) { return i == 0 && recovering; };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_sees_the_holders(nodes); }));
  nodes.stop(0);
  nodes.stop(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return alone(nodes, 2); }));
  recovering = true;
  nodes.start(0);
  ASSERT_TRUE(test::run_paced(world, [&] { return sees_live(nodes, 2, 0, false); })) << "node 0 was never heard of with its store unopened";
  nodes.stop(0);
  ASSERT_TRUE(test::run_paced(world, [&] { return alone(nodes, 2); }));

  const auto written = write_persisted(world, stores, 2, bytes("owed to a node last heard of while it recovered"));
  ASSERT_TRUE(written.met);
  ASSERT_EQ(stores.node(2).store().owed_count(), 1u);
  nodes.start(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return stores.api(1).objects().has(written.id); })) << "the first peer back was never paid";
  EXPECT_FALSE(test::run_paced(
      world, [&] { return stores.node(2).store().owed_count() == 0; }, std::chrono::seconds(15)))
      << "the debt was forgotten with a holder yet to be paid";

  recovering = false;
  nodes.start(0);
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.api(0).objects().has(written.id); })) << "the second peer back was never paid";
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.node(2).store().owed_count() == 0; })) << "the debt was never paid";
}

// A node whose store is still opening is present and takes no copy yet: what is written meanwhile is
// owed to it, and paid once it has opened.
TEST(SimStore, WhatIsWrittenWhileAMembersStoreOpensIsOwedToIt) {
  World world(54);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.configure = owes_quickly;
  options.opens_later = [](size_t i) { return i == 0; };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return sees_live(nodes, 2, 0, false) && sees_live(nodes, 2, 1, true); }));

  const auto written = write_persisted(world, stores, 2, bytes("written while node 0's store opens"));
  ASSERT_TRUE(written.met);
  EXPECT_EQ(stores.node(2).store().owed_count(), 1u) << "the write owes nobody";
  EXPECT_FALSE(test::run_paced(
      world, [&] { return stores.node(2).store().owed_count() == 0; }, std::chrono::seconds(10)))
      << "the debt was forgotten while the store opened";

  stores.open(0);
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.api(0).objects().has(written.id); })) << "the node was never paid once it opened";
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.node(2).store().owed_count() == 0; })) << "the debt was never paid";
}

// A member that runs Dannan alone will never hold DATA: it is owed nothing, here or away, or every
// write in a cluster with fewer holders than the copies kept would leave a debt for ever.
TEST(SimStore, AMemberThatRunsNoStoreIsOwedNothing) {
  World world(55);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.configure = owes_quickly;
  options.runs_store = [](size_t i) { return i != 0; };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return sees_live(nodes, 2, 0, false) && sees_live(nodes, 2, 1, true); }));
  ASSERT_TRUE(write_persisted(world, stores, 2, bytes("written beside a member with no store")).met);
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.node(2).store().owed_count() == 0; })) << "a member with no store was owed a copy";

  nodes.stop(0);
  nodes.stop(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return alone(nodes, 2); }));
  const auto written = write_persisted(world, stores, 2, bytes("written with both away"));
  ASSERT_TRUE(written.met);
  EXPECT_EQ(stores.node(2).store().owed_count(), 1u);
  nodes.start(1);
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.api(1).objects().has(written.id); })) << "the holder back was never paid";
  EXPECT_TRUE(test::run_paced(world, [&] { return stores.node(2).store().owed_count() == 0; })) << "a debt to a member with no store stayed";
}

// Three nodes whose stores keep DATA, node 2 the one that writes and commits, for the claims it owes.
struct ClaimsOwed {
  explicit ClaimsOwed(uint64_t seed, test::SimStoreOptions given = {}, size_t retain_batch = 0, bool every_node = true, size_t placed_claims = 0)
      : world(seed), nodes(world, 3, faults(), 0, 0, false), stores(over_silence(), options(std::move(given), retain_batch, placed_claims)) {
    if (every_node) {
      nodes.start_all();
    } else {
      starts_from_node_1(nodes);
      nodes.start(1);
      nodes.start(2);
    }
  }

  static NetworkFaults faults() {
    NetworkFaults out;
    out.max_delay_ms = 10;
    return out;
  }
  // The nodes, with what node 2 sends going through `silent`: set before the stores take their hooks.
  SimNodes& over_silence() {
    nodes.configure = [this](size_t i, dannan::NodeConfig& config) {
      if (i != 2) return;
      config.transport = [this, transport = config.transport](dannan::net::TransportHooks hooks) { return silent.over(transport(std::move(hooks))); };
    };
    return nodes;
  }
  static test::SimStoreOptions options(test::SimStoreOptions out, size_t retain_batch, size_t placed_claims) {
    out.keeps_backend = true;
    out.configure = [retain_batch, placed_claims](size_t i, NodeOptions& node) {
      owes_quickly(i, node);
      if (retain_batch) node.store.retain_batch = retain_batch;
      if (placed_claims) node.store.placed_claims = placed_claims;
    };
    return out;
  }

  bool until(const std::function<bool()>& predicate, std::chrono::milliseconds limit = std::chrono::minutes(2)) {
    return test::run_paced(world, predicate, limit);
  }
  // `count` objects that nodes 1 and 2 hold and node 2 has named, and node 0 come for the first time after:
  // a member that no claim is owed to until a copy is placed on it.
  std::vector<store::ObjectId> named_before_node_0_joins(size_t count) {
    std::vector<store::ObjectId> out;
    EXPECT_TRUE(until([&] { return sees_live(nodes, 2, 1, true) && sees_live(nodes, 1, 2, true); }));
    const auto space = open_registers(world, stores, 2);
    for (size_t k = 0; k < count; ++k) out.push_back(write_persisted(world, stores, 2, before_the_join(k)).id);
    name(space, "k", out);
    EXPECT_TRUE(until([&] { return claimed_on(1, out) == out.size() && status("claims_behind").empty(); })) << "never claimed on the two";
    see_the_first_pass_out(world, nodes, stores, space);
    nodes.start(0);
    EXPECT_TRUE(until([&] { return everyone_knows_everyone(nodes); }));
    EXPECT_EQ(claimed_on(0, out), 0u);
    return out;
  }
  static store::Bytes before_the_join(size_t k) { return bytes("named before the third member joined, number " + std::to_string(k)); }
  size_t held_on(size_t i, const std::vector<store::ObjectId>& ids) {
    return static_cast<size_t>(std::count_if(ids.begin(), ids.end(), [&](const auto& id) { return stores.api(i).objects().has(id); }));
  }
  // `count` objects held by every node.
  std::vector<store::ObjectId> held_by_all(size_t count) {
    std::vector<store::ObjectId> out;
    for (size_t k = 0; k < count; ++k) out.push_back(write_persisted(world, stores, 2, bytes("held by three, number " + std::to_string(k))).id);
    EXPECT_TRUE(until([&] {
      for (const auto& id : out)
        if (!stores.api(0).objects().has(id) || !stores.api(1).objects().has(id)) return false;
      return stores.node(2).store().owed_count() == 0;
    })) << "the peers never held their copies";
    return out;
  }
  void both_peers_leave() {
    nodes.stop(0);
    nodes.stop(1);
    ASSERT_TRUE(until([&] { return alone(nodes, 2); }));
  }
  void name(const heads::SpaceId& space, const std::string& key, const std::vector<store::ObjectId>& ids) {
    const auto named = call<RegisterEvidence>(world, [&](auto executor, auto done) {
      stores.api(2).registers().commit(space, {heads::RegisterOp::put(key, bytes("names them"), ids)}, deadline, executor, done);
    });
    ASSERT_TRUE(named) << "the commit never answered";
    ASSERT_TRUE(named->mutation.finished) << named->mutation.why;
  }
  size_t claimed_on(size_t i, const std::vector<store::ObjectId>& ids) {
    return static_cast<size_t>(
        std::count_if(ids.begin(), ids.end(), [&](const auto& id) { return stores.api(i).claims().retained(contract::RetentionClass::data, id); }));
  }
  // The members node 2's status names under `line`.
  std::string status(const std::string& line) { return members_named(nodes, stores, 2, line); }
  std::string names(std::vector<size_t> members) {
    std::vector<dannan::identity::NodeId> ids;
    for (const auto i : members) ids.push_back(nodes.id(i));
    std::sort(ids.begin(), ids.end());
    std::string out;
    for (const auto& id : ids) out += (out.empty() ? "" : ",") + dannan::identity::to_string(id);
    return out;
  }

  // The calls that make a claim, sent to the silent member and lost.
  size_t claims_lost() const {
    return silent.asked(store::message::retain_objects) + silent.asked(store::message::repeat_claims) + silent.asked(store::message::repeat_object);
  }

  // Unarmed, it loses nothing. Armed, the member named never gets a claim from node 2.
  test::SilentPeer silent{{store::message::retain_objects, store::message::repeat_claims, store::message::repeat_object}, {store::message::put_object}};
  World world;
  SimNodes nodes;
  test::SimStore stores;
};

// The walk of a member that was away goes one object a step here, so that it can be met half way.
TEST(SimStore, AWalkOfTheClaimsOwedCutByARestartIsFinishedAfterIt) {
  ClaimsOwed c(75, {}, 1);
  ASSERT_TRUE(c.until([&] { return everyone_knows_everyone(c.nodes); }));
  const auto space = open_registers(c.world, c.stores, 2);
  const auto ids = c.held_by_all(8);
  c.both_peers_leave();
  c.name(space, "k", ids);

  c.nodes.start(0);
  ASSERT_TRUE(c.until([&] { return c.claimed_on(0, ids) > 0; })) << "no claim was made on the member that returned";
  ASSERT_LT(c.claimed_on(0, ids), ids.size()) << "the walk was not met half way";
  c.nodes.stop(2);
  ASSERT_LT(c.claimed_on(0, ids), ids.size()) << "the walk ended before the restart";
  c.nodes.start(2);
  EXPECT_TRUE(c.until([&] { return c.claimed_on(0, ids) == ids.size(); })) << c.claimed_on(0, ids) << " of " << ids.size() << " claims made";
}

TEST(SimStore, ACommitMadeWhileAMemberIsWalkedIsClaimedThereToo) {
  ClaimsOwed c(76, {}, 1);
  ASSERT_TRUE(c.until([&] { return everyone_knows_everyone(c.nodes); }));
  const auto space = open_registers(c.world, c.stores, 2);
  auto ids = c.held_by_all(9);
  const std::vector<store::ObjectId> later{ids.back()};
  ids.pop_back();
  c.both_peers_leave();
  c.name(space, "k", ids);

  c.nodes.start(0);
  ASSERT_TRUE(c.until([&] { return c.claimed_on(0, ids) > 0; })) << "no claim was made on the member that returned";
  ASSERT_LT(c.claimed_on(0, ids), ids.size()) << "the walk was not met half way";
  c.name(space, "later", later);
  EXPECT_TRUE(c.until([&] { return c.claimed_on(0, ids) == ids.size(); })) << "the walk was not finished";
  EXPECT_TRUE(c.until([&] { return c.claimed_on(0, later) == 1; })) << "the commit made during the walk is not claimed";
}

// A store that is still opening answers as a member with no store does. It is waited for.
TEST(SimStore, AClaimOwedToAMemberWhoseStoreIsStillOpeningIsMadeOnceItIsOpen) {
  bool recovering = false;
  test::SimStoreOptions options;
  options.opens_later = [&](size_t i) { return i == 0 && recovering; };
  ClaimsOwed c(77, options);
  ASSERT_TRUE(c.until([&] { return everyone_knows_everyone(c.nodes); }));
  const auto space = open_registers(c.world, c.stores, 2);
  const auto ids = c.held_by_all(1);
  c.both_peers_leave();
  c.name(space, "k", ids);

  recovering = true;
  c.nodes.start(0);
  ASSERT_TRUE(c.until([&] { return sees_live(c.nodes, 2, 0, false); }));
  EXPECT_FALSE(c.until([&] { return c.status("claims_behind") != c.names({0, 1}); }, std::chrono::seconds(10)))
      << "behind while its store opens: " << c.status("claims_behind");
  c.stores.open(0);
  EXPECT_TRUE(c.until([&] { return c.claimed_on(0, ids) == 1; })) << "the claim was never made once the store was open";
  EXPECT_TRUE(c.until([&] { return c.status("claims_behind") == c.names({1}); })) << c.status("claims_behind");
}

TEST(SimStore, AMemberThatRunsNoStoreIsNamedApartFromTheMembersBehindOnClaims) {
  test::SimStoreOptions options;
  options.runs_store = [](size_t i) { return i != 0; };
  ClaimsOwed c(78, options);
  ASSERT_TRUE(c.until([&] { return sees_live(c.nodes, 2, 0, false) && sees_live(c.nodes, 2, 1, true); }));
  const auto space = open_registers(c.world, c.stores, 2);
  const auto written = write_persisted(c.world, c.stores, 2, bytes("written beside a member with no store"));
  ASSERT_TRUE(c.until([&] { return c.stores.api(1).objects().has(written.id); }));
  c.name(space, "k", {written.id});
  EXPECT_TRUE(c.until([&] { return c.claimed_on(1, {written.id}) == 1; }));
  EXPECT_TRUE(c.until([&] { return c.status("claims_no_store") == c.names({0}) && c.status("claims_behind").empty(); }))
      << "no store: " << c.status("claims_no_store") << "; behind: " << c.status("claims_behind");
}

TEST(SimStore, AMemberRetiredIsOwedNoClaims) {
  ClaimsOwed c(79);
  ASSERT_TRUE(c.until([&] { return everyone_knows_everyone(c.nodes); }));
  const auto space = open_registers(c.world, c.stores, 2);
  const auto ids = c.held_by_all(1);
  c.both_peers_leave();
  c.name(space, "k", ids);
  EXPECT_TRUE(c.until([&] { return c.status("claims_behind") == c.names({0, 1}); })) << c.status("claims_behind");
  ASSERT_TRUE(c.nodes.node(2).context().nodes().retire(c.nodes.id(0)));
  EXPECT_TRUE(c.until([&] { return c.status("claims_behind") == c.names({1}) && c.status("claims_unknown").empty(); }))
      << "behind: " << c.status("claims_behind") << "; unknown: " << c.status("claims_unknown");
}

// Test 17 of the collection rule's rethink: the walk makes a claim that names its space there by name, and the
// member writes its own shadow. The shadow here is no author's claim to pass on.
TEST(SimStore, AWalkMakesAClaimThatNamesItsSpaceByNameAndSendsNoShadow) {
  constexpr auto data = contract::RetentionClass::data;
  ClaimsOwed c(82);
  ASSERT_TRUE(c.until([&] { return everyone_knows_everyone(c.nodes); }));
  const auto space = open_registers(c.world, c.stores, 2);
  const auto ids = c.held_by_all(2);
  c.both_peers_leave();
  const contract::NamedClaim claim{space, contract::ClaimKind::put, dannan::identity::NodeId{{7}}, 3};
  ASSERT_TRUE(c.stores.node(2).claims().retain_named(data, {{claim, {ids[1]}}}).empty());
  // The commit is what marks both members behind.
  c.name(space, "k", {ids[0]});

  c.nodes.start(0);
  ASSERT_TRUE(c.until([&] { return c.status("claims_behind") == c.names({1}); })) << "never walked: " << c.status("claims_behind");
  EXPECT_EQ(c.claimed_on(0, {ids[0]}), 1u);
  EXPECT_EQ(c.stores.node(0).claims().named_claims(data, ids[1]), c.stores.node(2).claims().named_claims(data, ids[1]))
      << "the claim that names its space was not made there";
  for (const size_t i : {size_t{0}, size_t{2}}) {
    const auto adds = c.stores.node(i).claims().claims(data, ids[1]).adds;
    EXPECT_EQ(adds.size(), 1u) << "node " << i;
    EXPECT_TRUE(adds.contains(contract::shadow_origin)) << "node " << i << ": no shadow";
  }
}

// Test 17: a member retired leaves what its claims hold, though the claim's author is that member's own id.
TEST(SimStore, AMemberRetiredLeavesTheShadowAndTheObjectOfItsNamedClaim) {
  constexpr auto data = contract::RetentionClass::data;
  ClaimsOwed c(83);
  ASSERT_TRUE(c.until([&] { return everyone_knows_everyone(c.nodes); }));
  const auto space = open_registers(c.world, c.stores, 2);
  const auto ids = c.held_by_all(2);
  c.both_peers_leave();
  auto& claims = c.stores.node(2).claims();
  ASSERT_TRUE(claims.retain_named(data, {{{space, contract::ClaimKind::commit, c.nodes.id(0), 3}, {ids[1]}}}).empty());
  const auto before = claims.named_claims(data, ids[1]);
  c.name(space, "k", {ids[0]});
  ASSERT_TRUE(c.until([&] { return c.status("claims_behind") == c.names({0, 1}); })) << c.status("claims_behind");

  ASSERT_TRUE(c.nodes.node(2).context().nodes().retire(c.nodes.id(0)));
  ASSERT_TRUE(c.until([&] { return c.status("claims_behind") == c.names({1}); })) << "the retirement was never seen";
  EXPECT_EQ(claims.named_claims(data, ids[1]), before);
  EXPECT_TRUE(claims.claims(data, ids[1]).adds.contains(contract::shadow_origin)) << "no shadow";
  EXPECT_TRUE(claims.retained(data, ids[1]));
  EXPECT_TRUE(c.stores.api(2).objects().has(ids[1]));
}

// A member retired, and the node stopped before its next owed pass took the mark away: no roster names the
// member and the node has not seen it since it started. The same is left when a crash loses a join, which
// is written late, so the mark is kept and named and not taken for a retirement.
TEST(SimStore, AMemberMarkedThatNoRosterNamesIsNamedApartAndTheOthersAreClaimedOn) {
  ClaimsOwed c(81);
  ASSERT_TRUE(c.until([&] { return everyone_knows_everyone(c.nodes); }));
  const auto space = open_registers(c.world, c.stores, 2);
  const auto ids = c.held_by_all(1);
  c.both_peers_leave();
  c.name(space, "k", ids);
  // No step of the world between these two, so no pass.
  ASSERT_TRUE(c.nodes.node(2).context().nodes().retire(c.nodes.id(0)));
  c.nodes.stop(2);
  c.nodes.start(2);
  // Alone, so that no peer's word of the member reaches it.
  ASSERT_FALSE(c.nodes.node(2).context().nodes().members().contains(c.nodes.id(0)));
  EXPECT_TRUE(c.until([&] { return c.status("claims_unknown") == c.names({0}) && c.status("claims_behind") == c.names({1}); }))
      << "unknown: " << c.status("claims_unknown") << "; behind: " << c.status("claims_behind");

  c.nodes.start(1);
  EXPECT_TRUE(c.until([&] { return c.claimed_on(1, ids) == 1; })) << "the member that returned was never claimed on";
  // A retirement is one node's own: a peer that still counts the member may bring it back to the roster
  // here. It is named under the one line or the other, by the roster, and the mark is kept either way.
  EXPECT_TRUE(c.until([&] {
    const bool member = c.nodes.node(2).context().nodes().members().contains(c.nodes.id(0));
    return c.status(member ? "claims_behind" : "claims_unknown") == c.names({0}) && c.status(member ? "claims_unknown" : "claims_behind").empty();
  })) << "unknown: "
      << c.status("claims_unknown") << "; behind: " << c.status("claims_behind");
}

// What a store of 0.8.6 is at its first open on this version: claims, and no record of what the members
// are owed. No one knows which were lost, so every member is walked once.
TEST(SimStore, AStoreWithClaimsAndNoRecordOfWhatIsOwedClaimsThemOnEveryMember) {
  ClaimsOwed c(80);
  ASSERT_TRUE(c.until([&] { return everyone_knows_everyone(c.nodes); }));
  const auto space = open_registers(c.world, c.stores, 2);
  const auto ids = c.held_by_all(3);
  c.both_peers_leave();
  c.name(space, "k", ids);
  c.nodes.stop(2);
  EXPECT_TRUE(std::filesystem::remove(c.stores.state(2) / "ledger" / "claim-debts.bin")) << "there was no record to take away";
  c.nodes.start(2);
  c.nodes.start(0);
  c.nodes.start(1);
  for (size_t i = 0; i < 2; ++i)
    EXPECT_TRUE(c.until([&] { return c.claimed_on(i, ids) == ids.size(); })) << "node " << i << " has " << c.claimed_on(i, ids) << " of " << ids.size();
  EXPECT_TRUE(c.until([&] { return c.status("claims_behind").empty(); })) << c.status("claims_behind");
}

// The members are marked at the first open alone. Both opens are looked at with the peers away, where a mark
// made stays to be seen: the first shows it, the next shows none.
TEST(SimStore, AStoreWhoseRecordOfWhatIsOwedWasBegunMarksNobodyAtItsNextOpen) {
  ClaimsOwed c(87);
  ASSERT_TRUE(c.until([&] { return everyone_knows_everyone(c.nodes); }));
  const auto space = open_registers(c.world, c.stores, 2);
  const auto ids = c.held_by_all(1);
  c.name(space, "k", ids);
  ASSERT_TRUE(c.until([&] { return c.claimed_on(0, ids) == 1 && c.claimed_on(1, ids) == 1 && c.status("claims_behind").empty(); }));
  c.both_peers_leave();
  c.nodes.stop(2);
  ASSERT_TRUE(std::filesystem::remove(c.stores.state(2) / "ledger" / "claim-debts.bin")) << "there was no record to take away";
  c.nodes.start(2);
  ASSERT_TRUE(c.until([&] { return c.status("claims_behind") == c.names({0, 1}); })) << "the first open marked: " << c.status("claims_behind");
  c.nodes.start(0);
  c.nodes.start(1);
  ASSERT_TRUE(c.until([&] { return c.status("claims_behind").empty(); })) << c.status("claims_behind");

  c.both_peers_leave();
  c.nodes.stop(2);
  c.nodes.start(2);
  EXPECT_FALSE(c.until([&] { return !c.status("claims_behind").empty(); }, std::chrono::seconds(10))) << "marked again: " << c.status("claims_behind");
}

// A write of what is held and named already places it on the members it lacks, the new one here.
TEST(SimStore, ACopyARepeatedWritePlacesOnANewMemberIsClaimedThere) {
  ClaimsOwed c(82, {}, 0, false);
  const auto ids = c.named_before_node_0_joins(1);
  (void)write_persisted(c.world, c.stores, 2, ClaimsOwed::before_the_join(0));
  ASSERT_TRUE(c.until([&] { return c.held_on(0, ids) == 1; })) << "the write placed no copy on the new member";
  EXPECT_TRUE(c.until([&] { return c.claimed_on(0, ids) == 1; })) << "the copy the write placed has no claim";
}

// Test 17 of the collection rule's rethink: the claims sent after a placed copy lands name their space as they do here.
TEST(SimStore, ACopyAWritePlacesTakesTheNamedClaimsAfterItAndNoShadow) {
  constexpr auto data = contract::RetentionClass::data;
  ClaimsOwed c(85, {}, 0, false);
  const auto ids = c.named_before_node_0_joins(1);
  auto& claims = c.stores.node(2).claims();
  const contract::NamedClaim claim{heads::SpaceId{{9}}, contract::ClaimKind::put, dannan::identity::NodeId{{7}}, 3};
  ASSERT_TRUE(claims.retain_named(data, {{claim, {ids[0]}}}).empty());
  (void)write_persisted(c.world, c.stores, 2, ClaimsOwed::before_the_join(0));
  ASSERT_TRUE(c.until([&] { return c.held_on(0, ids) == 1; })) << "the write placed no copy on the new member";
  ASSERT_TRUE(c.until([&] { return c.claimed_on(0, ids) == 1; })) << "the copy the write placed has no claim";
  auto& there = c.stores.node(0).claims();
  EXPECT_TRUE(c.until([&] { return there.named_claims(data, ids[0]) == claims.named_claims(data, ids[0]); }))
      << "the claim that names its space was not made there";
  // The register's own claim, which names no space, and the member's one shadow.
  EXPECT_EQ(there.claims(data, ids[0]).adds.size(), 2u);
  EXPECT_TRUE(there.claims(data, ids[0]).adds.contains(contract::shadow_origin)) << "no shadow";
}

// The copies whose claims are still to be made are kept in memory up to a bound. Past it the member is walked.
TEST(SimStore, CopiesPlacedPastTheBoundOnThoseToClaimAreClaimedByTheWalk) {
  ClaimsOwed c(83, {}, 0, false, 1);
  const auto ids = c.named_before_node_0_joins(8);
  for (size_t k = 0; k < ids.size(); ++k) (void)write_persisted(c.world, c.stores, 2, ClaimsOwed::before_the_join(k));
  ASSERT_TRUE(c.until([&] { return c.held_on(0, ids) == ids.size(); })) << "the writes placed no copies on the new member";
  EXPECT_TRUE(c.until([&] { return c.claimed_on(0, ids) == ids.size(); })) << c.claimed_on(0, ids) << " of " << ids.size() << " claims made";
  EXPECT_TRUE(c.until([&] { return c.status("claims_behind").empty(); })) << c.status("claims_behind");
}

// The member is marked before the copy goes, so a node stopped between the copy and its claim still owes it.
// The copy is a durable write's own, which goes without the object's older claims: a copy the node sends of its own accord carries them.
// The node starts again on the record as it was when the copy left: a mark made later, as the claim is sent, does not count.
TEST(SimStore, ACopyPlacedByANodeStoppedBeforeItsClaimIsClaimedAfterTheRestart) {
  ClaimsOwed c(84, {}, 0, false);
  const auto ids = c.named_before_node_0_joins(1);
  const auto record = c.stores.state(2) / "ledger" / "claim-debts.bin";
  std::optional<std::string> as_the_copy_left;
  // The other member's claims may go first, and are not what is tested.
  c.silent.named(c.nodes.id(0));
  c.silent.before_each([&](dannan::net::MessageType type) {
    if (type != store::message::put_object || as_the_copy_left) return;
    std::ifstream in(record, std::ios::binary);
    as_the_copy_left.emplace(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  });
  c.silent.arm();
  (void)write_persisted(c.world, c.stores, 2, ClaimsOwed::before_the_join(0), Durability::durable);
  ASSERT_TRUE(c.until([&] { return c.held_on(0, ids) == 1; })) << "the write placed no copy on the new member";
  ASSERT_TRUE(as_the_copy_left && !as_the_copy_left->empty()) << "there was no record when the copy left";
  c.nodes.stop(2);
  ASSERT_EQ(c.claimed_on(0, ids), 0u) << "claimed before the node could be stopped";
  {
    std::ofstream out(record, std::ios::binary | std::ios::trunc);
    out << *as_the_copy_left;
    ASSERT_TRUE(out.flush());
  }
  c.silent.release();
  c.nodes.start(2);
  EXPECT_TRUE(c.until([&] { return c.claimed_on(0, ids) == 1; })) << "the claim was lost with the restart";
}

// The claim that follows a copy is lost on its way: the member stays owed, and gets it with no restart.
TEST(SimStore, AClaimLostAfterItsCopyWasPlacedIsMadeAgain) {
  ClaimsOwed c(88, {}, 0, false);
  const auto ids = c.named_before_node_0_joins(1);
  c.silent.named(c.nodes.id(0));
  c.silent.arm();
  (void)write_persisted(c.world, c.stores, 2, ClaimsOwed::before_the_join(0), Durability::durable);
  ASSERT_TRUE(c.until([&] { return c.held_on(0, ids) == 1 && c.claims_lost() > 0; })) << "the copy's claim was never sent";
  ASSERT_EQ(c.claimed_on(0, ids), 0u) << "the claim was not lost";
  c.silent.release();
  EXPECT_TRUE(c.until([&] { return c.claimed_on(0, ids) == 1; })) << "the lost claim was never made again";
  EXPECT_TRUE(c.until([&] { return c.status("claims_behind").empty(); })) << c.status("claims_behind");
}

// Three nodes and a space whose values name CONTROL objects, for what becomes of the CONTROL objects a commit
// makes or names. Maintenance runs; no case reads the space on the node it asks about.
struct CommittedControl {
  // `declares`: the space's heads record that its values say all they reference, so the collector answers for it.
  // A host need not, and one on a live cluster does not: its members are owed what its heads name all the same.
  CommittedControl(uint64_t seed, bool declares, bool every_node = true)
      : world(seed), nodes(world, 3, ClaimsOwed::faults(), 0, 0, false), stores(nodes, options()), _to_declare(declares) {
    spec.values_say_references = declares;
    if (!every_node) starts_from_node_1(nodes);
    if (every_node) nodes.start(0);
    nodes.start(1);
    nodes.start(2);
  }
  static test::SimStoreOptions options() {
    test::SimStoreOptions out;
    out.keeps_backend = true;
    out.maintenance = true;
    out.configure = owes_quickly;
    return out;
  }
  bool until(const std::function<bool()>& predicate, std::chrono::milliseconds limit = std::chrono::minutes(2)) {
    return test::run_paced(world, predicate, limit);
  }
  void open(size_t i) {
    const auto opened = call<SpaceOpened>(world, [&](auto executor, auto done) { stores.api(i).heads().open(spec, deadline, executor, done); });
    ASSERT_TRUE(opened && opened->opened) << "on node " << i << ": " << (opened ? opened->why : "never answered");
    space = opened->space;
  }
  // The spec only lets a commit say it; a head that says it is what declares the space (RegisterReachability).
  void declare() {
    const auto change = test::neutral_mutation([](test::NeutralEditing& editing) { editing.set_note(test::declared_note, "yes"); });
    const auto made =
        call<MutationEvidence>(world, [&](auto executor, auto done) { stores.api(2).heads().mutate_delta(space, change, deadline, executor, done); });
    ASSERT_TRUE(made && made->finished) << "the declaration: " << (made ? made->why : "never answered");
    _to_declare = false;
  }
  // `count` commits on node 2, each of one key whose value names a CONTROL object only node 2 has.
  void commit(size_t count) {
    if (_to_declare) ASSERT_NO_FATAL_FAILURE(declare());
    for (size_t k = 0; k < count; ++k) {
      const auto number = std::to_string(_made++);
      const auto data = bytes("named by the value of key " + number);
      const auto id = store::object_id(data);
      ASSERT_TRUE(stores.api(2).control().put(id, data));
      values.push_back(id);
      const auto change = test::neutral_mutation([number, id](test::NeutralEditing& editing) {
        test::NeutralRef ref;
        ref.span = 1;
        ref.id = id;
        ref.control = true;
        auto item = test::make_group(1);
        item.refs = {ref};
        editing.delta.upsert_keys["key " + number] = item;
      });
      const auto made =
          call<MutationEvidence>(world, [&](auto executor, auto done) { stores.api(2).heads().mutate_delta(space, change, deadline, executor, done); });
      ASSERT_TRUE(made && made->finished) << "commit " << number << ": " << (made ? made->why : "never answered");
    }
  }
  // The nodes of the tree of node 2's head, which node 2 holds.
  std::vector<ObjectId> tree() {
    std::vector<ObjectId> out;
    auto* opened = stores.node(2).spaces()->find(space);
    const auto view = opened ? opened->current() : std::nullopt;
    if (!view) {
      ADD_FAILURE() << "node 2 has no view of the space";
      return out;
    }
    opened->spec().tree->collect_nodes(*opened->fields(*view).root, *opened->reader(), out);
    EXPECT_FALSE(out.empty());
    return out;
  }
  uint64_t generation(size_t i) {
    auto* opened = stores.node(i).spaces()->find(space);
    return opened ? opened->current_generation() : 0;
  }
  size_t held_on(size_t i, const std::vector<ObjectId>& ids) {
    return static_cast<size_t>(std::count_if(ids.begin(), ids.end(), [&](const auto& id) { return stores.api(i).control().has(id); }));
  }
  // Node `i` comes to node 2's head, and then to every CONTROL object that head names.
  void reaches(size_t i) {
    SCOPED_TRACE("node " + std::to_string(i));
    ASSERT_TRUE(until([&] { return generation(i) == generation(2); })) << "at generation " << generation(i) << " of " << generation(2);
    const auto nodes_named = tree();
    EXPECT_TRUE(until([&] { return held_on(i, nodes_named) == nodes_named.size(); }))
        << held_on(i, nodes_named) << " of the tree's " << nodes_named.size() << " nodes";
    EXPECT_TRUE(until([&] { return held_on(i, values) == values.size(); }))
        << held_on(i, values) << " of the " << values.size() << " objects the values name" << standing(i);
  }
  // For a failure's message: who holds the values' objects, and what node `i` publishes of its repair and collection.
  std::string standing(size_t i) {
    std::ostringstream out;
    for (size_t at = 0; at < 3; ++at) out << "\n  node " << at << " holds " << (stores.up(at) ? std::to_string(held_on(at, values)) : "nothing, it is down");
    stores.node(i).publish_status();
    for (const auto& [name, value] : nodes.node(i).context().status().snapshot().values)
      if (name.starts_with("dagda.repair.") || name.starts_with("dagda.gc.") || name.starts_with("dagda.store.control_missing"))
        std::visit([&, &name = name](const auto& shown) { out << "\n  " << name << " = " << shown; }, value);
    return out.str();
  }
  // For a failure's message: whether node `i` holds and claims the CONTROL object.
  std::string stands(size_t i, const ObjectId& id) {
    return std::string(held_on(i, {id}) ? "held" : "not held") +
           (stores.api(i).claims().retained(contract::RetentionClass::control, id) ? ", claimed" : ", not claimed");
  }
  std::optional<uint64_t> count(size_t i, const std::string& name) { return published(nodes, stores, i, "dagda." + name); }

  World world;
  SimNodes nodes;
  test::SimStore stores;
  heads::SpaceSpec spec = test::founded_spec("test/control");
  heads::SpaceId space;
  std::vector<ObjectId> values;

 private:
  size_t _made = 0;
  bool _to_declare;
};

// The gap found on a live cluster (the coordinator, 2026-12-27): a commit's CONTROL objects were sent once, to
// the peers present, and a peer that was away held the head and not what it names.
void control_reaches_a_member_that_was_away(bool declares) {
  CommittedControl c(91, declares);
  ASSERT_TRUE(c.until([&] { return everyone_knows_everyone(c.nodes); }));
  for (size_t i = 0; i < 3; ++i) ASSERT_NO_FATAL_FAILURE(c.open(i));
  ASSERT_NO_FATAL_FAILURE(c.commit(1));
  c.nodes.stop(0);
  ASSERT_TRUE(c.until([&] { return roster_falls_to(c.world, c.nodes, 2, 2); })) << "node 2 still lists node 0";
  ASSERT_NO_FATAL_FAILURE(c.commit(8));

  c.nodes.start(0);
  ASSERT_NO_FATAL_FAILURE(c.open(0));
  c.reaches(0);
}
TEST(SimStore, TheControlObjectsOfCommitsReachAMemberThatWasAway) { control_reaches_a_member_that_was_away(false); }
TEST(SimStore, TheControlObjectsOfCommitsReachAMemberThatWasAwayInADeclaredSpace) { control_reaches_a_member_that_was_away(true); }

void control_reaches_a_member_that_joins(bool declares) {
  CommittedControl c(92, declares, false);
  ASSERT_TRUE(c.until([&] { return sees_live(c.nodes, 2, 1, true) && sees_live(c.nodes, 1, 2, true); }));
  ASSERT_NO_FATAL_FAILURE(c.open(1));
  ASSERT_NO_FATAL_FAILURE(c.open(2));
  ASSERT_NO_FATAL_FAILURE(c.commit(8));
  ASSERT_TRUE(c.until([&] { return c.count(2, "store.owed_control") == 0u; })) << "node 2 still owes a member";

  c.nodes.start(0);
  ASSERT_TRUE(c.until([&] { return everyone_knows_everyone(c.nodes); }));
  ASSERT_NO_FATAL_FAILURE(c.open(0));
  c.reaches(0);
}
TEST(SimStore, AMemberThatJoinsAfterTheCommitsGetsEveryControlObjectTheHeadNames) { control_reaches_a_member_that_joins(false); }
TEST(SimStore, AMemberThatJoinsAfterTheCommitsGetsEveryControlObjectTheHeadNamesInADeclaredSpace) { control_reaches_a_member_that_joins(true); }

void control_reaches_the_peers_of_a_stopped_author(bool declares) {
  CommittedControl c(93, declares);
  ASSERT_TRUE(c.until([&] { return everyone_knows_everyone(c.nodes); }));
  for (size_t i = 0; i < 3; ++i) ASSERT_NO_FATAL_FAILURE(c.open(i));
  ASSERT_NO_FATAL_FAILURE(c.commit(1));
  c.nodes.network().partition({{0, 1}, {2}});
  ASSERT_NO_FATAL_FAILURE(c.commit(8));
  const auto written = c.generation(2);
  c.nodes.stop(2);
  c.nodes.network().heal();
  ASSERT_LT(c.held_on(0, c.values) + c.held_on(1, c.values), c.values.size()) << "delivered before the stop, so nothing is tested";

  c.nodes.start(2);
  ASSERT_NO_FATAL_FAILURE(c.open(2));
  // Restarted, it decodes its head some time after the open.
  ASSERT_TRUE(c.until([&] {
    auto* opened = c.stores.node(2).spaces()->find(c.space);
    return opened && opened->current().has_value();
  })) << "node 2 never decoded its head";
  ASSERT_GE(c.generation(2), written) << "node 2 lost its commits";
  c.reaches(0);
  c.reaches(1);
}
TEST(SimStore, AnAuthorStoppedBeforeItDeliversLeavesNoPeerWithoutItsControlObjects) { control_reaches_the_peers_of_a_stopped_author(false); }
TEST(SimStore, AnAuthorStoppedBeforeItDeliversLeavesNoPeerWithoutItsControlObjectsInADeclaredSpace) { control_reaches_the_peers_of_a_stopped_author(true); }

// What a member lacks is counted while it lacks it, so an operator sees it, and repair brings it with no read.
void control_lacked_is_counted_and_repaired(bool declares) {
  CommittedControl c(94, declares);
  ASSERT_TRUE(c.until([&] { return everyone_knows_everyone(c.nodes); }));
  for (size_t i = 0; i < 3; ++i) ASSERT_NO_FATAL_FAILURE(c.open(i));
  ASSERT_NO_FATAL_FAILURE(c.commit(4));
  ASSERT_NO_FATAL_FAILURE(c.reaches(0));
  const auto node = c.tree().front();
  const auto value = c.values.front();
  c.nodes.network().partition({{0}, {1, 2}});
  c.stores.node(0).control().remove(node);
  c.stores.node(0).control().remove(value);
  EXPECT_TRUE(c.until([&] { return c.count(0, "store.control_missing") == 2u; }))
      << "missing " << c.count(0, "store.control_missing").value_or(999) << " of a tree of " << c.tree().size() << "\n  the node: " << c.stands(0, node)
      << "\n  the value: " << c.stands(0, value) << c.standing(0);

  c.nodes.network().heal();
  EXPECT_TRUE(c.until([&] { return c.held_on(0, {node, value}) == 2; })) << "node " << c.held_on(0, {node}) << ", value " << c.held_on(0, {value});
  EXPECT_TRUE(c.until([&] { return c.count(0, "store.control_missing") == 0u; })) << "still counted once here";
}
TEST(SimStore, AControlObjectAMemberLacksIsCountedAndRepairedWithNoRead) { control_lacked_is_counted_and_repaired(false); }
TEST(SimStore, AControlObjectAMemberLacksIsCountedAndRepairedWithNoReadInADeclaredSpace) { control_lacked_is_counted_and_repaired(true); }

// A peer that does not take a head's offer was only ever noted at debug. It is counted, for the operator.
TEST(SimStore, AHeadOfferAPeerDoesNotTakeIsCounted) {
  CommittedControl c(95, false);
  ASSERT_TRUE(c.until([&] { return everyone_knows_everyone(c.nodes); }));
  for (size_t i = 0; i < 3; ++i) ASSERT_NO_FATAL_FAILURE(c.open(i));
  ASSERT_NO_FATAL_FAILURE(c.commit(1));
  EXPECT_EQ(c.count(2, "heads.test/control.head_offers_deferred"), 0u);
  c.nodes.network().partition({{0}, {1, 2}});
  ASSERT_NO_FATAL_FAILURE(c.commit(1));
  EXPECT_TRUE(c.until([&] { return c.count(2, "heads.test/control.head_offers_deferred").value_or(0) > 0; })) << "no count of the offer node 0 never took";
}

// The other way round: the new member's own repair fetches the copy. No node pushed it, so none owes it a
// claim, and the new member takes those of the node the copy came from.
TEST(SimStore, ACopyRepairPullsOntoANewMemberIsClaimedThere) {
  ClaimsOwed c(85, {}, 0, false);
  const auto ids = c.named_before_node_0_joins(3);
  // A node fetches what the spaces open on it name, so the new member opens the space and has its head first.
  const auto space = open_registers(c.world, c.stores, 0);
  ASSERT_TRUE(reads(c.world, c.stores, 0, space, "k", bytes("names them"))) << "the new member never had the space's head";
  ASSERT_EQ(c.held_on(0, ids), 0u) << "a copy came before any repair";
  for (int pass = 0; pass < 20 && c.held_on(0, ids) < ids.size(); ++pass) {
    auto repaired = std::async(std::launch::async, [&] { (void)c.stores.node(0).run_maintenance_once(); });
    ASSERT_TRUE(c.until([&] { return repaired.wait_for(std::chrono::seconds(0)) == std::future_status::ready; })) << "a pass never ended";
    repaired.get();
    (void)c.until([&] { return c.held_on(0, ids) == ids.size(); }, std::chrono::seconds(1));
  }
  ASSERT_EQ(c.held_on(0, ids), ids.size()) << "the new member fetched no copies";
  EXPECT_EQ(c.stores.node(1).store().repair_diagnostics().copies_pushed + c.stores.node(2).store().repair_diagnostics().copies_pushed, 0u)
      << "a copy was pushed";
  EXPECT_EQ(c.claimed_on(0, ids), ids.size()) << "copies fetched and not claimed";
}

TEST(SimStore, ACopyAskedForOnANewMemberIsClaimedThere) {
  ClaimsOwed c(86, {}, 0, false);
  const auto ids = c.named_before_node_0_joins(1);
  const auto made = call<store::DataLocal>(
      c.world, [&](auto executor, auto done) { c.stores.api(0).objects().ensure_local(ids.front(), {}, std::chrono::seconds(30), executor, done); });
  ASSERT_TRUE(made) << "never answered";
  ASSERT_EQ(c.held_on(0, ids), 1u) << "no copy was made";
  EXPECT_EQ(c.claimed_on(0, ids), 1u) << "a copy made and not claimed";
}

// One peer's silence holds back nothing owed to another (Ilmarinen's finding and seam, 2026-12-21):
// node 2 owes both its peers, they come back, and the first one asked never answers. The other is
// paid while that call still waits; the silent one, which has not said what it holds, is sent
// nothing but the question and stays owed until it answers.
class OwedPastASilentPeer : public ::testing::Test {
 protected:
  static constexpr std::chrono::milliseconds at_once{2500};  // well inside a call's own deadline
  static constexpr std::chrono::milliseconds call_deadline{5000};
  using Type = dannan::net::MessageType;

  OwedPastASilentPeer(std::set<Type> held = {store::message::have_object, store::message::put_object, store::message::have_control_objects,
                                             store::message::put_control_object, store::message::retain_objects, store::message::repeat_claims,
                                             store::message::repeat_object},
                      std::chrono::milliseconds retry = std::chrono::seconds(8))
      : silent(std::move(held), {store::message::have_object, store::message::put_object, store::message::put_control_object, store::message::retain_objects,
                                 store::message::repeat_claims, store::message::repeat_object}),
        world(50),
        nodes(world, 3, faults(), 0, 0, false) {
    nodes.configure = [this](size_t i, dannan::NodeConfig& config) {
      if (i != 2) return;
      config.transport = [this, transport = config.transport](dannan::net::TransportHooks hooks) { return silent.over(transport(std::move(hooks))); };
    };
    test::SimStoreOptions options;
    options.keeps_backend = true;
    options.configure = [retry](size_t, NodeOptions& node) {
      node.store.control_call = call_deadline;
      node.store.metadata_call = call_deadline;
      node.store.control_no_progress = call_deadline;
      node.store.call_no_progress = call_deadline;
      node.store.owed_retry = retry;
      // Only the owed pass brings the copies.
      node.store.prompt_retry = std::chrono::hours(1);
    };
    stores.emplace(nodes, options);
  }
  static NetworkFaults faults() {
    NetworkFaults out;
    out.max_delay_ms = 10;
    return out;
  }

  void node_two_alone() {
    nodes.start_all();
    ASSERT_TRUE(test::run_paced(world, [&] { return everyone_sees_the_holders(nodes); }));
    nodes.stop(0);
    nodes.stop(1);
    ASSERT_TRUE(test::run_paced(world, [&] { return alone(nodes, 2); })) << "node 2 never saw its peers go";
  }
  // The peers back, and the one that is not silent paid while the other's call still waits.
  void the_other_is_paid_at_once(const std::function<bool(size_t)>& paid) {
    silent.arm();
    nodes.start(0);
    nodes.start(1);
    ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes) && silent.peer(); })) << "the owed pass asked nobody";
    quiet = *silent.peer() == nodes.id(0) ? 0 : 1;
    EXPECT_TRUE(test::run_paced(world, [&] { return paid(1 - quiet); }, at_once)) << "the peer that answers waited on the one that does not";
  }
  // Until the silent call's deadline is past, and what a pass does after it is done.
  void the_silence_outlasts_the_call() {
    (void)test::run_paced(world, [] { return false; }, call_deadline + std::chrono::milliseconds(1000));
  }
  size_t owed() { return stores->node(2).store().owed_count() + stores->node(2).store().control_owed_count(); }
  void the_silent_one_is_paid_once_it_answers(const std::function<bool(size_t)>& paid) {
    EXPECT_GT(owed(), 0u) << "the debt was forgotten on silence";
    silent.release();
    EXPECT_TRUE(test::run_paced(world, [&] { return paid(quiet) && paid(1 - quiet); })) << "a peer was never paid";
    EXPECT_TRUE(test::run_paced(world, [&] { return owed() == 0; })) << "the debt was never paid";
  }

  test::SilentPeer silent;
  World world;
  SimNodes nodes;
  std::optional<test::SimStore> stores;
  size_t quiet = 0;
};

TEST_F(OwedPastASilentPeer, ADataCopyReachesTheOtherAndTheSilentOneIsSentNothing) {
  node_two_alone();
  const auto written = write_persisted(world, *stores, 2, bytes("owed to a peer that answers and to one that does not"));
  ASSERT_TRUE(written.met);
  ASSERT_EQ(stores->node(2).store().owed_count(), 1u);
  const auto paid = [&](size_t i) { return stores->api(i).objects().has(written.id); };
  the_other_is_paid_at_once(paid);
  the_silence_outlasts_the_call();
  EXPECT_GT(silent.asked(store::message::have_object), 0u);
  EXPECT_EQ(silent.asked(store::message::put_object), 0u) << "silence was taken for not holding it, and the object sent";
  EXPECT_EQ(silent.asked(store::message::repeat_object), 0u) << "silence was taken for not holding it, and the object sent with its claims";
  the_silent_one_is_paid_once_it_answers(paid);
}

TEST_F(OwedPastASilentPeer, AControlOfferReachesTheOtherAndTheSilentOneIsSentNothing) {
  node_two_alone();
  const auto data = bytes("a node of a tree, offered by a node alone");
  const auto id = store::object_id(data);
  ASSERT_TRUE(stores->api(2).control().put(id, data));
  (void)stores->api(2).control().offer({id});
  ASSERT_EQ(stores->node(2).store().control_owed_count(), 1u);
  const auto paid = [&](size_t i) { return stores->api(i).control().has(id); };
  the_other_is_paid_at_once(paid);
  the_silence_outlasts_the_call();
  EXPECT_EQ(silent.asked(store::message::put_control_object), 0u) << "silence was taken for lacking it, and the object sent";
  the_silent_one_is_paid_once_it_answers(paid);
}

TEST_F(OwedPastASilentPeer, AControlClaimReachesTheOtherAndTheSilentOneIsSentNothing) {
  node_two_alone();
  const auto data = bytes("a node of a tree, claimed by a node alone");
  const auto id = store::object_id(data);
  ASSERT_TRUE(stores->api(2).control().put(id, data));
  const contract::RetentionDot dot{nodes.id(2), 1};
  const auto claimed = call<ClaimEvidence>(world, [&](auto executor, auto done) {
    stores->api(2).claims().retain(contract::RetentionClass::control, {id}, dot, WriteScope{}, deadline, executor, done, Context::Claims::Scope::every_node);
  });
  ASSERT_TRUE(claimed) << "the claim never answered";
  ASSERT_GT(stores->node(2).store().control_owed_count(), 0u);
  const auto paid = [&](size_t i) { return stores->api(i).control().has(id) && stores->api(i).claims().retained(contract::RetentionClass::control, id); };
  the_other_is_paid_at_once(paid);
  the_silence_outlasts_the_call();
  EXPECT_EQ(silent.asked(store::message::put_control_object), 0u) << "silence was taken for lacking it, and the object sent";
  EXPECT_EQ(silent.asked(store::message::retain_objects), 0u) << "a peer was sent a claim it does not judge";
  // The claim is itself the question, and the member says whether it stands there.
  EXPECT_GT(silent.asked(store::message::repeat_claims), 0u);
  EXPECT_EQ(silent.carried(data), 0u) << "silence was taken for lacking it, and the object sent beside the claim";
  the_silent_one_is_paid_once_it_answers(paid);
}

// Ilmarinen's own case: only the DATA check goes unanswered, and what waited on it was the CONTROL
// object owed to the other peer.
class OwedPastASilentCheck : public OwedPastASilentPeer {
 protected:
  OwedPastASilentCheck() : OwedPastASilentPeer({store::message::have_object}) {}
};

TEST_F(OwedPastASilentCheck, AControlObjectReachesTheOtherWhileADataCheckGoesUnanswered) {
  node_two_alone();
  const auto written = write_persisted(world, *stores, 2, bytes("a pack, owed to both"));
  ASSERT_TRUE(written.met);
  const auto data = bytes("its index, owed to both");
  const auto id = store::object_id(data);
  ASSERT_TRUE(stores->api(2).control().put(id, data));
  (void)stores->api(2).control().offer({id});
  ASSERT_GT(stores->node(2).store().owed_count(), 0u);
  ASSERT_GT(stores->node(2).store().control_owed_count(), 0u);
  const auto paid = [&](size_t i) { return stores->api(i).control().has(id) && stores->api(i).objects().has(written.id); };
  the_other_is_paid_at_once(paid);
  the_silence_outlasts_the_call();
  EXPECT_EQ(silent.asked(store::message::put_object), 0u) << "silence was taken for not holding it, and the object sent";
  EXPECT_EQ(silent.asked(store::message::repeat_object), 0u) << "silence was taken for not holding it, and the object sent with its claims";
  the_silent_one_is_paid_once_it_answers(paid);
}

// One object a peer never answers for keeps the rest of what it is owed waiting for a pass, not for
// ever: the next one begins after it. The object is the first in the order the debts are read.
TEST_F(OwedPastASilentCheck, AnObjectNeverAnsweredForDoesNotHoldBackTheRest) {
  node_two_alone();
  std::set<store::ObjectId> ids;
  for (const char* each : {"one of three owed", "another of three owed", "the last of three owed"}) {
    const auto written = write_persisted(world, *stores, 2, bytes(each));
    ASSERT_TRUE(written.met);
    ids.insert(written.id);
  }
  ASSERT_EQ(stores->node(2).store().owed_count(), 3u);
  const auto first = *ids.begin();
  silent.only(store::Bytes(first.bytes.begin(), first.bytes.end()));
  silent.arm();
  nodes.start(0);
  nodes.start(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes) && silent.peer(); })) << "the owed pass never asked about the first";
  quiet = *silent.peer() == nodes.id(0) ? 0 : 1;
  const auto rest_held = [&] { return std::all_of(std::next(ids.begin()), ids.end(), [&](const auto& id) { return stores->api(quiet).objects().has(id); }); };
  EXPECT_TRUE(test::run_paced(world, rest_held)) << "each pass stopped at the object not answered for";
  EXPECT_FALSE(stores->api(quiet).objects().has(first));
  the_silent_one_is_paid_once_it_answers([&](size_t i) { return stores->api(i).objects().has(first); });
}

// The claims that follow a copy to a peer: they go unanswered.
class OwedPastASilentClaim : public OwedPastASilentPeer {
 protected:
  OwedPastASilentClaim() : OwedPastASilentPeer({store::message::repeat_claims}) {}
};

TEST_F(OwedPastASilentClaim, ACopyReachesTheOtherWhileTheClaimsOfOneThatLandedGoUnanswered) {
  node_two_alone();
  const auto written = write_persisted(world, *stores, 2, bytes("named by a node alone, and owed to both"));
  ASSERT_TRUE(written.met);
  const auto space = open_registers(world, *stores, 2);
  const auto named = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores->api(2).registers().commit(space, {heads::RegisterOp::put("k", bytes("names it"), {written.id})}, deadline, executor, done);
  });
  ASSERT_TRUE(named) << "the commit never answered";
  ASSERT_TRUE(named->mutation.finished) << named->mutation.why;

  silent.arm();
  nodes.start(0);
  ASSERT_TRUE(test::run_paced(world, [&] { return stores->api(0).objects().has(written.id) && silent.peer(); }))
      << "no copy landed, or its claims were not made";
  ASSERT_EQ(*silent.peer(), nodes.id(0));
  // Whoever is to ask it has asked it by then.
  (void)test::run_paced(world, [] { return false; }, std::chrono::milliseconds(200));
  nodes.start(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return sees_live(nodes, 2, 1, true); }));
  EXPECT_TRUE(test::run_paced(world, [&] { return stores->api(1).objects().has(written.id); }, at_once)) << "a copy waited on another peer's claims";

  silent.release();
  const auto claimed = [&](size_t i) { return stores->api(i).claims().retained(contract::RetentionClass::data, written.id); };
  EXPECT_TRUE(test::run_paced(world, [&] { return claimed(0) && claimed(1); })) << "a copy was never claimed where it landed";
}

// The retry is far off here: whatever brings a pass is a peer's return.
class OwedToAQuietPeer : public OwedPastASilentPeer {
 protected:
  OwedToAQuietPeer() : OwedPastASilentPeer({store::message::have_object}, std::chrono::hours(1)) {}
};

// A peer that did not answer is not asked again because another one came back: every such question
// costs a call's whole deadline. Its own return asks it.
TEST_F(OwedToAQuietPeer, AnotherPeersReturnDoesNotAskItAgainAndItsOwnDoes) {
  node_two_alone();
  const auto first = write_persisted(world, *stores, 2, bytes("owed to both, and one of them is quiet"));
  ASSERT_TRUE(first.met);
  the_other_is_paid_at_once([&](size_t i) { return stores->api(i).objects().has(first.id); });
  the_silence_outlasts_the_call();
  const size_t other = 1 - quiet;
  nodes.stop(other);
  ASSERT_TRUE(test::run_paced(world, [&] {
    const auto roster = nodes.node(2).context().nodes().active();
    return std::none_of(roster.begin(), roster.end(), [&](const auto& record) { return record.id == nodes.id(other); });
  })) << "node 2 never saw the other go";
  const auto second = write_persisted(world, *stores, 2, bytes("owed to the other, which comes back"));
  ASSERT_TRUE(second.met);
  the_silence_outlasts_the_call();
  const auto asked = silent.asked(store::message::have_object);
  ASSERT_GT(asked, 0u);

  nodes.start(other);
  ASSERT_TRUE(test::run_paced(world, [&] { return stores->api(other).objects().has(second.id); })) << "the other's return paid it nothing";
  (void)test::run_paced(world, [] { return false; }, at_once);
  EXPECT_EQ(silent.asked(store::message::have_object), asked) << "asked again on another peer's return";

  silent.release();
  nodes.stop(quiet);
  ASSERT_TRUE(test::run_paced(world, [&] {
    const auto roster = nodes.node(2).context().nodes().active();
    return std::none_of(roster.begin(), roster.end(), [&](const auto& record) { return record.id == nodes.id(quiet); });
  })) << "node 2 never saw the quiet one go";
  nodes.start(quiet);
  EXPECT_TRUE(test::run_paced(world, [&] { return stores->api(quiet).objects().has(first.id); })) << "its own return did not ask it";
  EXPECT_TRUE(test::run_paced(world, [&] { return owed() == 0; })) << "the debts were never paid";
}

// Ilmarinen's finding (2026-12-14): Control::offer took no deadline and asked each peer in turn,
// a presence probe and then the graph, so under a one-way cut a caller was held the two call
// bounds per peer, one peer after another (about 340 s each at the defaults). With the caller's
// deadline every peer is asked at once, the offer answers by that deadline, and the peers it gave
// up on are named and owed (contract version 9).
TEST(SimStore, AControlOfferUnderAOneWayCutAnswersByItsDeadlineNamingThePeersGivenUpOn) {
  World world(34);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  // A one-way cut leaves the peers listed as present: nothing marks them dead during the case.
  nodes.configure = [](size_t, dannan::NodeConfig& config) { config.dead_after = std::chrono::seconds(600); };
  test::SimStoreOptions options;
  options.configure = [](size_t, NodeOptions& node) {
    node.store.control_call = std::chrono::seconds(10);
    node.store.metadata_call = std::chrono::seconds(10);
  };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto data = bytes("a node of a tree, offered under a one-way cut");
  const auto id = store::object_id(data);
  ASSERT_TRUE(stores.api(0).control().put(id, data));

  // Node 0's messages reach its peers; nothing of theirs reaches node 0.
  nodes.network().block(1, 0);
  nodes.network().block(2, 0);
  const std::chrono::milliseconds bound{2000};
  const auto began = world.now_ms();
  const auto offered = call<store::ControlOffer>(world, [&](auto executor, auto done) { stores.api(0).control().offer({id}, bound, executor, done); });
  const auto took = world.now_ms() - began;
  nodes.network().heal();
  ASSERT_TRUE(offered) << "the offer never answered";
  // The deadline and the margin that covers only the executor; serially it took 40 s here.
  EXPECT_LT(took, static_cast<uint64_t>(bound.count()) + 1000u) << "the offer outlasted its caller's deadline";
  EXPECT_EQ(offered->held_by, 1u);
  std::vector<dannan::identity::NodeId> peers{nodes.id(1), nodes.id(2)};
  std::sort(peers.begin(), peers.end());
  EXPECT_EQ(offered->given_up, peers) << "the offer must name both peers it gave up on";
  EXPECT_TRUE(offered->absent.empty());
  EXPECT_GT(stores.node(0).store().control_owed_count(), 0u) << "what it gave up on is owed";
}

// The same finding in the claim a commit makes: Claims::retain took a deadline that only answered
// the caller, while the store's work went on asking each peer in turn on one of the store's
// workers. The deadline now bounds the work: the peers are asked side by side, it answers by the
// deadline as finished, and names the peers it gave up on, which are owed (contract version 9).
TEST(SimStore, AControlClaimUnderAOneWayCutEndsItsWorkByItsDeadlineNamingThePeersGivenUpOn) {
  World world(35);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  // A one-way cut leaves the peers listed as present: nothing marks them dead during the case.
  nodes.configure = [](size_t, dannan::NodeConfig& config) { config.dead_after = std::chrono::seconds(600); };
  test::SimStoreOptions options;
  options.configure = [](size_t, NodeOptions& node) {
    node.store.control_call = std::chrono::seconds(10);
    node.store.metadata_call = std::chrono::seconds(10);
  };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto data = bytes("a node of a tree, claimed under a one-way cut");
  const auto id = store::object_id(data);
  ASSERT_TRUE(stores.api(0).control().put(id, data));

  // Node 0's messages reach its peers; nothing of theirs reaches node 0.
  nodes.network().block(1, 0);
  nodes.network().block(2, 0);
  const std::chrono::milliseconds bound{2000};
  const contract::RetentionDot dot{nodes.id(0), 1};
  const auto began = world.now_ms();
  const auto claimed = call<ClaimEvidence>(world, [&](auto executor, auto done) {
    stores.api(0).claims().retain(contract::RetentionClass::control, {id}, dot, WriteScope{}, bound, executor, done, Context::Claims::Scope::every_node);
  });
  const auto took = world.now_ms() - began;
  nodes.network().heal();
  ASSERT_TRUE(claimed) << "the claim never answered";
  EXPECT_LT(took, static_cast<uint64_t>(bound.count()) + 1000u) << "the claim outlasted its caller's deadline";
  // Finished: the store's own work ended by the deadline, not only the answer to the caller.
  EXPECT_TRUE(claimed->finished) << claimed->why;
  EXPECT_TRUE(claimed->held_here);
  std::vector<dannan::identity::NodeId> peers{nodes.id(1), nodes.id(2)};
  std::sort(peers.begin(), peers.end());
  EXPECT_EQ(claimed->given_up, peers) << "the claim must name both peers it gave up on";
  EXPECT_TRUE(claimed->owed);
  EXPECT_TRUE(stores.api(0).claims().retained(contract::RetentionClass::control, id));
  EXPECT_GT(stores.node(0).store().control_owed_count(), 0u) << "what it gave up on is owed";
}

// Deadline item 3 (the coordinator, 2026-12-14): the DATA claim took the caller's deadline and did
// not use it. Holders were asked what they hold one round after another, each round given the whole
// presence bound, so a one-way cut held a store worker long past the deadline, and a holder that
// would have answered was not claimed on. The deadline bounds the work, a silent holder leaves time
// for the others, and it is named (contract version 9).
TEST(SimStore, ADataClaimUnderAOneWayCutEndsItsWorkByItsDeadlineAndClaimsWhereItCan) {
  World world(37);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  // A one-way cut leaves the peers listed as present: nothing marks them dead during the case.
  nodes.configure = [](size_t, dannan::NodeConfig& config) { config.dead_after = std::chrono::seconds(600); };
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.configure = [](size_t, NodeOptions& node) {
    node.store.control_call = std::chrono::seconds(10);
    node.store.presence_call = std::chrono::seconds(10);
    // Every holder is claimed on, so every one is asked, whatever order they rank in.
    node.store.write_copies = 3;
  };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_sees_the_holders(nodes); }));
  const auto data = bytes("an object three nodes hold, claimed under a one-way cut");
  const auto id = store::object_id(data);
  for (size_t i = 0; i < 3; ++i) ASSERT_TRUE(stores.api(i).objects().put_here(id, data));
  const std::chrono::milliseconds bound{2000};
  const auto claim = [&](uint64_t sequence) {
    const contract::RetentionDot dot{nodes.id(0), sequence};
    return call<ClaimEvidence>(world, [&](auto executor, auto done) {
      stores.api(0).claims().retain(contract::RetentionClass::data, {id}, dot, WriteScope{}, bound, executor, done);
    });
  };

  // Node 1 hears and is not heard; node 2 is well.
  nodes.network().block(1, 0);
  auto began = world.now_ms();
  const auto one_silent = claim(1);
  auto took = world.now_ms() - began;
  ASSERT_TRUE(one_silent) << "the claim never answered";
  EXPECT_LT(took, static_cast<uint64_t>(bound.count()) + 1000u) << "the claim outlasted its caller's deadline";
  EXPECT_TRUE(one_silent->finished) << one_silent->why;
  EXPECT_TRUE(one_silent->unheld.empty());
  EXPECT_EQ(one_silent->given_up, std::vector<dannan::identity::NodeId>{nodes.id(1)}) << "the claim must name the holder that did not answer";
  EXPECT_TRUE(stores.api(0).claims().retained(contract::RetentionClass::data, id));
  EXPECT_TRUE(stores.api(2).claims().retained(contract::RetentionClass::data, id)) << "a silent holder cost the claim on one that answers";

  // Neither peer is heard: the claim here still stands, and both are named.
  nodes.network().block(2, 0);
  began = world.now_ms();
  const auto both_silent = claim(2);
  took = world.now_ms() - began;
  nodes.network().heal();
  ASSERT_TRUE(both_silent) << "the claim never answered";
  EXPECT_LT(took, static_cast<uint64_t>(bound.count()) + 1000u) << "the claim outlasted its caller's deadline";
  EXPECT_TRUE(both_silent->finished) << both_silent->why;
  EXPECT_TRUE(both_silent->unheld.empty()) << "this node holds it";
  std::vector<dannan::identity::NodeId> peers{nodes.id(1), nodes.id(2)};
  std::sort(peers.begin(), peers.end());
  EXPECT_EQ(both_silent->given_up, peers);
}

// Deadline item 4 (the coordinator, 2026-12-14): a read asked one holder at a time, and one that
// kept its session and never answered used up the caller's whole deadline with a holder that
// answers never asked. A reader moves on to the next while it still has time (contract version 9).
TEST(SimStore, AReadUnderAOneWayCutIsServedByTheHolderThatAnswers) {
  World world(38);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  // A one-way cut leaves the peer listed as present: nothing marks it dead during the case.
  nodes.configure = [](size_t, dannan::NodeConfig& config) { config.dead_after = std::chrono::seconds(600); };
  test::SimStoreOptions options;
  options.keeps_backend = true;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_sees_the_holders(nodes); }));
  const std::chrono::milliseconds bound{4000};
  // Each holder silent in turn, over several objects and stripes: whichever is asked first, the
  // silent one is, at least once.
  size_t number = 0;
  for (const size_t silent : {1u, 2u}) {
    for (size_t stripe = 0; stripe < 3; ++stripe) {
      const auto data = bytes("an object two others hold, number " + std::to_string(number++));
      const auto id = store::object_id(data);
      ASSERT_TRUE(stores.api(1).objects().put_here(id, data));
      ASSERT_TRUE(stores.api(2).objects().put_here(id, data));
      nodes.network().block(silent, 0);
      ReadOptions reading;
      reading.stripe = stripe;
      const auto began = world.now_ms();
      const auto read = call<ReadResult>(world, [&](auto executor, auto done) { stores.api(0).objects().read(id, reading, bound, executor, done); });
      const auto took = world.now_ms() - began;
      nodes.network().heal();
      ASSERT_TRUE(read) << "the read never answered";
      EXPECT_LT(took, static_cast<uint64_t>(bound.count()) + 1000u) << "the read outlasted its caller's deadline";
      ASSERT_TRUE(read->object) << "node " << silent << " is silent and the other holder was not asked in time (stripe " << stripe << ")";
      EXPECT_EQ(read->object->bytes, data);
    }
  }
}

// The same for an object made local, and what is named when no holder answers.
TEST(SimStore, ADataFetchUnderAOneWayCutEndsByItsDeadlineNamingThePeersGivenUpOn) {
  World world(39);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  nodes.configure = [](size_t, dannan::NodeConfig& config) { config.dead_after = std::chrono::seconds(600); };
  test::SimStoreOptions options;
  options.keeps_backend = true;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_sees_the_holders(nodes); }));
  const auto data = bytes("an object two others hold, made local under a one-way cut");
  const auto id = store::object_id(data);
  for (const size_t i : {1u, 2u}) {
    ASSERT_TRUE(stores.api(i).objects().put_here(id, data));
    nodes.network().block(i, 0);
  }
  const std::chrono::milliseconds bound{2000};
  std::vector<dannan::identity::NodeId> peers{nodes.id(1), nodes.id(2)};
  std::sort(peers.begin(), peers.end());
  const auto make_local = [&] {
    return call<store::DataLocal>(world, [&](auto executor, auto done) { stores.api(0).objects().ensure_local(id, {}, bound, executor, done); });
  };

  auto began = world.now_ms();
  const auto cut = make_local();
  ASSERT_TRUE(cut) << "the fetch never answered";
  EXPECT_LT(world.now_ms() - began, static_cast<uint64_t>(bound.count()) + 1000u) << "the fetch outlasted its caller's deadline";
  EXPECT_FALSE(cut->held);
  EXPECT_FALSE(cut->why.empty());
  EXPECT_EQ(cut->given_up, peers) << "both holders are asked within the deadline, and both are named";

  began = world.now_ms();
  const auto read = call<ReadResult>(world, [&](auto executor, auto done) { stores.api(0).objects().read(id, {}, bound, executor, done); });
  ASSERT_TRUE(read) << "the read never answered";
  EXPECT_LT(world.now_ms() - began, static_cast<uint64_t>(bound.count()) + 1000u) << "the read outlasted its caller's deadline";
  EXPECT_FALSE(read->object);
  EXPECT_EQ(read->end, store::ReadEnd::timed_out);
  EXPECT_EQ(read->given_up, peers);

  // One holder heard again: the other's silence does not cost the object. Nobody waits for the
  // fetches above any more, so this one asks the holders itself and joins neither, though the
  // calls they made are still untold (the simulated transport tells them only at their timeout).
  nodes.network().heal();
  nodes.network().block(1, 0);
  const auto one = make_local();
  nodes.network().heal();
  ASSERT_TRUE(one) << "the fetch never answered";
  EXPECT_TRUE(one->held) << one->why;
  EXPECT_TRUE(one->given_up.empty());
  EXPECT_TRUE(stores.api(0).objects().has(id));
}

// Deadline item 5 (the coordinator, 2026-12-14): the calls over every node asked one after another,
// each with the whole bound of a call, so a one-way cut held the caller that long once per peer.
// The forms with a deadline ask all at once and name each node by what it did.
TEST(SimStore, APutOnOrEraseFromEveryNodeUnderAOneWayCutEndsByItsDeadlineNamingEachNode) {
  World world(43);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  // A one-way cut leaves the peer listed as present: nothing marks it dead during the case.
  nodes.configure = [](size_t, dannan::NodeConfig& config) { config.dead_after = std::chrono::seconds(600); };
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.configure = [](size_t, NodeOptions& node) {
    node.store.delete_call = std::chrono::seconds(10);
    // A claim reaches every holder.
    node.store.write_copies = 3;
  };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_sees_the_holders(nodes); }));
  using Ids = std::vector<dannan::identity::NodeId>;
  const auto sorted = [](Ids ids) {
    std::sort(ids.begin(), ids.end());
    return ids;
  };
  const std::chrono::milliseconds bound{2000};
  const auto limit = static_cast<uint64_t>(bound.count()) + 1000u;
  auto& store = stores.node(0).store();
  const auto put = [&](const store::Bytes& data) {
    return off_thread(world, [&store, &data, bound] { return store.replicate_all(store::object_id(data), data, bound); });
  };
  const auto erase = [&](const store::ObjectId& id) { return off_thread(world, [&store, id, bound] { return store.erase_all(id, bound); }); };
  const auto everyone = sorted({nodes.id(0), nodes.id(1), nodes.id(2)});

  // All heard: every node takes it. Asked again until each is known to host.
  const auto data = bytes("an object put on every node and erased from every node");
  const auto id = store::object_id(data);
  store::SpreadEvidence spread;
  for (size_t tries = 0; tries < 20 && spread.done != everyone; ++tries) spread = put(data);
  ASSERT_EQ(spread.done, everyone);
  EXPECT_TRUE(spread.complete());

  // Node 1 hears and is not heard.
  nodes.network().block(1, 0);
  const auto second = bytes("a second object, put under a one-way cut");
  auto began = world.now_ms();
  spread = put(second);
  EXPECT_LT(world.now_ms() - began, limit) << "the put on every node outlasted its deadline";
  EXPECT_EQ(spread.done, sorted({nodes.id(0), nodes.id(2)})) << "a silent node cost one that answers";
  EXPECT_EQ(spread.given_up, Ids{nodes.id(1)});
  EXPECT_TRUE(spread.refused.empty());
  EXPECT_TRUE(stores.api(0).objects().has(store::object_id(second)));
  EXPECT_TRUE(stores.api(2).objects().has(store::object_id(second)));

  began = world.now_ms();
  spread = erase(store::object_id(second));
  EXPECT_LT(world.now_ms() - began, limit) << "the erase outlasted its deadline";
  EXPECT_EQ(spread.done, sorted({nodes.id(0), nodes.id(2)}));
  EXPECT_EQ(spread.given_up, Ids{nodes.id(1)});
  EXPECT_FALSE(stores.api(2).objects().has(store::object_id(second)));

  // Neither peer is heard: one deadline for both.
  nodes.network().block(2, 0);
  const auto third = bytes("a third object, put while neither peer is heard");
  began = world.now_ms();
  spread = put(third);
  EXPECT_LT(world.now_ms() - began, limit) << "two silent nodes cost more than one deadline";
  EXPECT_EQ(spread.done, Ids{nodes.id(0)});
  EXPECT_EQ(spread.given_up, sorted({nodes.id(1), nodes.id(2)}));
  nodes.network().heal();

  // Claimed, every node refuses the erase and keeps its copy.
  const auto claimed = call<ClaimEvidence>(world, [&](auto executor, auto done) {
    stores.api(0).claims().retain(contract::RetentionClass::data, {id}, contract::RetentionDot{nodes.id(0), 1}, WriteScope{}, deadline, executor, done);
  });
  ASSERT_TRUE(claimed && claimed->finished);
  ASSERT_TRUE(claimed->given_up.empty());
  spread = erase(id);
  EXPECT_TRUE(spread.done.empty());
  EXPECT_TRUE(spread.given_up.empty());
  EXPECT_EQ(spread.refused.size(), 3u);
  for (size_t i = 0; i < 3; ++i) EXPECT_TRUE(stores.api(i).objects().has(id)) << i;
}

// Deadline item 6: what one peer holds, asked with a deadline. No answer is not "it does not hold it".
TEST(SimStore, AskingWhatASilentPeerHoldsEndsByTheDeadlineAndSaysItDidNotAnswer) {
  World world(44);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 2, faults, 0, 0, false);
  nodes.configure = [](size_t, dannan::NodeConfig& config) { config.dead_after = std::chrono::seconds(600); };
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.configure = [](size_t, NodeOptions& node) {
    node.store.control_call = std::chrono::seconds(10);
    node.store.presence_call = std::chrono::seconds(10);
  };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto data = bytes("an object one peer holds");
  const auto id = store::object_id(data);
  const auto absent = store::object_id(bytes("an object nobody holds"));
  ASSERT_TRUE(stores.api(1).objects().put_here(id, data));
  const auto roster = nodes.node(0).context().nodes().active();
  const auto found = std::find_if(roster.begin(), roster.end(), [&](const auto& record) { return record.id == nodes.id(1); });
  ASSERT_NE(found, roster.end());
  const auto peer = *found;
  const std::chrono::milliseconds bound{2000};
  const auto limit = static_cast<uint64_t>(bound.count()) + 1000u;
  auto& store = stores.node(0).store();
  const auto has = [&](const store::ObjectId& one) { return off_thread(world, [&store, &peer, one, bound] { return store.has_on(peer, one, bound); }); };
  const auto valid = [&] {
    return off_thread(world, [&store, &peer, ids = std::vector<store::ObjectId>{id, absent}, bound] { return store.valid_on(peer, ids, bound); });
  };

  EXPECT_EQ(has(id), std::optional<bool>(true));
  EXPECT_EQ(has(absent), std::optional<bool>(false));
  const std::map<store::ObjectId, bool> both{{id, true}, {absent, false}};
  EXPECT_EQ(valid(), both);

  nodes.network().block(1, 0);
  auto began = world.now_ms();
  EXPECT_EQ(has(id), std::nullopt) << "a peer that did not answer was said not to hold the object";
  EXPECT_LT(world.now_ms() - began, limit);
  began = world.now_ms();
  EXPECT_TRUE(valid().empty());
  EXPECT_LT(world.now_ms() - began, limit);
  nodes.network().heal();
}

// Deadline item 6: a put on a node that hosts no extents goes elsewhere, by the caller's deadline.
TEST(SimStore, APutHereThatGoesElsewhereUnderAOneWayCutEndsByItsDeadline) {
  World world(45);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  nodes.configure = [](size_t, dannan::NodeConfig& config) { config.dead_after = std::chrono::seconds(600); };
  test::SimStoreOptions options;
  options.keeps_backend = true;
  options.configure = [](size_t i, NodeOptions& node) {
    if (i == 0) node.pool.backends.clear();
  };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const std::chrono::milliseconds bound{2000};
  const auto limit = static_cast<uint64_t>(bound.count()) + 1000u;
  auto& objects = stores.api(0).objects();
  const auto frame = dannan::sched::FrameType::loader;
  const auto put = [&](const store::Bytes& data) {
    return off_thread(world, [&objects, &data, bound] { return objects.put_here(store::object_id(data), data, frame, bound); });
  };
  const auto first = bytes("an object put from a node that hosts none");
  // Asked again until the peers are known to host.
  bool landed = false;
  for (size_t tries = 0; tries < 20 && !landed; ++tries) landed = put(first);
  ASSERT_TRUE(landed);

  nodes.network().block(1, 0);
  nodes.network().block(2, 0);
  auto began = world.now_ms();
  EXPECT_FALSE(put(bytes("an object no peer is heard to take")));
  EXPECT_LT(world.now_ms() - began, limit) << "the put outlasted its caller's deadline";
  const auto deferred = bytes("a deferred object no peer is heard to take");
  began = world.now_ms();
  const auto evidence =
      off_thread(world, [&objects, &deferred, bound] { return objects.put_deferred_here(store::object_id(deferred), deferred, frame, bound); });
  EXPECT_LT(world.now_ms() - began, limit) << "the deferred put outlasted its caller's deadline";
  EXPECT_FALSE(evidence.met);
  EXPECT_EQ(evidence.holders(), 0u);
  nodes.network().heal();
}

// Deadline item 2 (the coordinator, 2026-12-14): Control::ensure_local asked each peer in turn,
// each call given the full per-peer bound, so a one-way cut held the caller and a store worker
// that bound once per peer. The form with a deadline asks every present peer at once and ends
// its work by the deadline, naming the peers asked and those it gave up on (contract version 9).
TEST(SimStore, AControlFetchUnderAOneWayCutEndsByItsDeadlineNamingThePeersGivenUpOn) {
  World world(36);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  // A one-way cut leaves the peers listed as present: nothing marks them dead during the case.
  nodes.configure = [](size_t, dannan::NodeConfig& config) { config.dead_after = std::chrono::seconds(600); };
  test::SimStoreOptions options;
  options.configure = [](size_t, NodeOptions& node) {
    node.store.control_call = std::chrono::seconds(10);
    node.store.metadata_call = std::chrono::seconds(10);
  };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  const auto data = bytes("a node of a tree only the peers hold, fetched under a one-way cut");
  const auto id = store::object_id(data);
  ASSERT_TRUE(stores.api(1).control().put(id, data));
  ASSERT_TRUE(stores.api(2).control().put(id, data));

  // Node 0's messages reach its peers; nothing of theirs reaches node 0.
  nodes.network().block(1, 0);
  nodes.network().block(2, 0);
  const std::chrono::milliseconds bound{2000};
  const auto began = world.now_ms();
  const auto fetched = call<store::ControlLocal>(world, [&](auto executor, auto done) { stores.api(0).control().ensure_local(id, bound, executor, done); });
  const auto took = world.now_ms() - began;
  nodes.network().heal();
  ASSERT_TRUE(fetched) << "the fetch never answered";
  EXPECT_LT(took, static_cast<uint64_t>(bound.count()) + 1000u) << "the fetch outlasted its caller's deadline";
  EXPECT_FALSE(fetched->held);
  std::vector<dannan::identity::NodeId> peers{nodes.id(1), nodes.id(2)};
  std::sort(peers.begin(), peers.end());
  EXPECT_EQ(fetched->asked, peers) << "the fetch must name the peers it asked";
  EXPECT_EQ(fetched->given_up, peers) << "the fetch must name both peers it gave up on";
  EXPECT_FALSE(fetched->why.empty());

  // Healed, the same call fetches it, and a second answers held with no peer asked.
  const auto healed = call<store::ControlLocal>(world, [&](auto executor, auto done) { stores.api(0).control().ensure_local(id, bound, executor, done); });
  ASSERT_TRUE(healed);
  EXPECT_TRUE(healed->held);
  EXPECT_TRUE(healed->given_up.empty());
  const auto again = call<store::ControlLocal>(world, [&](auto executor, auto done) { stores.api(0).control().ensure_local(id, bound, executor, done); });
  ASSERT_TRUE(again);
  EXPECT_TRUE(again->held);
  EXPECT_TRUE(again->asked.empty());
}

// The debt is durable: the writer restarts before its peers come back, and still pays it.
TEST(SimStore, AnObjectsOwedCopiesOutliveItsWritersRestart) {
  World world(32);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.keeps_backend = true;
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));

  nodes.stop(0);
  nodes.stop(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return alone(nodes, 2); }));
  const auto data = bytes("owed across a restart");
  const auto written = write_persisted(world, stores, 2, data);
  ASSERT_TRUE(written.met);
  const auto id = written.id;

  nodes.stop(2);
  nodes.start(2);
  ASSERT_TRUE(stores.up(2));
  // The order that lost the debt: the owed pass runs before any peer is heard of. Held here until
  // passes have run, so no run of this case leaves that order to chance.
  EXPECT_FALSE(test::run_paced(
      world, [&] { return stores.node(2).store().owed_count() == 0; }, std::chrono::seconds(15)))
      << "the debt was forgotten by a writer that knew only itself";
  EXPECT_EQ(stores.node(2).store().owed_count(), 1u) << "the debt was lost in the restart";
  nodes.start(0);
  nodes.start(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  ASSERT_TRUE(test::run_paced(world, [&] { return stores.api(0).objects().has(id) && stores.api(1).objects().has(id); }))
      << "the owed copies never reached the returning nodes";

  nodes.stop(2);
  EXPECT_EQ(read_object(world, stores, 0, id), data);
}

// Keep-both case 20 (c) and (d) at the host's calls: every node advertises that it reads the
// keep-both form. Node 2 withdraws the word, as an older Dagda shows; a keep-both space founded
// by default on node 0 is refused, naming node 2, on the open's answer and the commit's, with
// nothing written; a reform of a later-write-wins space is refused alike. Once node 2 says it
// again, both go.
TEST(SimStore, AKeepBothFoundingAndAReformWaitForEveryMemberToSayItReadsTheForm) {
  World world(83);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  for (size_t i = 0; i < 3; ++i) ASSERT_TRUE(stores.up(i));
  const auto says = [&](size_t i, size_t j) {
    for (const auto& record : nodes.node(i).context().nodes().roster())
      if (record.id == nodes.id(j)) return record.advert_u64(heads::forms_advert).value_or(0) & heads::forms_keep_both;
    return uint64_t{0};
  };
  ASSERT_TRUE(test::run_paced(world, [&] { return says(0, 1) && says(0, 2) && says(1, 2); })) << "a node never said it reads the form";

  // The old space, founded later-write-wins by name while every member reads the form.
  auto old = Context::Registers::defaults();
  old.form.concurrent = heads::ConcurrentRule::later_write_wins;
  const auto old_opened =
      call<SpaceOpened>(world, [&](auto executor, auto done) { stores.api(0).registers().open("test/old", old, deadline, executor, done); });
  ASSERT_TRUE(old_opened && old_opened->opened);
  const auto old_written = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(0).registers().commit(old_opened->space, {heads::RegisterOp::put("k", bytes("v"))}, deadline, executor, done);
  });
  ASSERT_TRUE(old_written && old_written->mutation.finished) << (old_written ? old_written->mutation.why : "never answered");
  const auto joined = open_registers(world, stores, 1, "test/old");
  ASSERT_TRUE(reads(world, stores, 1, joined, "k", bytes("v")));

  nodes.node(2).context().nodes().withdraw(heads::forms_advert);
  ASSERT_TRUE(test::run_paced(world, [&] { return !says(0, 2) && !says(1, 2); })) << "node 2's withdrawal never arrived";

  const auto opened = call<SpaceOpened>(
      world, [&](auto executor, auto done) { stores.api(0).registers().open("test/new", Context::Registers::defaults(), deadline, executor, done); });
  ASSERT_TRUE(opened);
  EXPECT_EQ(opened->form_not_read, std::vector<heads::NodeId>{nodes.id(2)}) << opened->why;
  const auto refused = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(0).registers().commit(opened->space, {heads::RegisterOp::put("k", bytes("v"))}, deadline, executor, done);
  });
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->mutation.settled, MutationSettled::refused) << refused->mutation.why;
  EXPECT_EQ(refused->form_not_read, std::vector<heads::NodeId>{nodes.id(2)});
  EXPECT_TRUE(refused->written.empty()) << "nothing written";

  const auto reform = [&] {
    return call<RegisterEvidence>(world, [&](auto executor, auto done) { stores.api(1).registers().reform(joined, deadline, executor, done); });
  };
  const auto not_yet = reform();
  ASSERT_TRUE(not_yet);
  EXPECT_EQ(not_yet->mutation.settled, MutationSettled::refused) << not_yet->mutation.why;
  EXPECT_EQ(not_yet->form_not_read, std::vector<heads::NodeId>{nodes.id(2)});

  nodes.node(2).context().nodes().advertise(heads::forms_advert, dannan::membership::u64_advert(heads::forms_keep_both));
  ASSERT_TRUE(test::run_paced(world, [&] { return says(0, 2) && says(1, 2); })) << "node 2's word never came back";
  const auto founded = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(0).registers().commit(opened->space, {heads::RegisterOp::put("k", bytes("v"))}, deadline, executor, done);
  });
  ASSERT_TRUE(founded);
  EXPECT_TRUE(founded->mutation.finished) << founded->mutation.why;
  EXPECT_TRUE(founded->form_not_read.empty());
  const auto reformed = reform();
  ASSERT_TRUE(reformed);
  EXPECT_TRUE(reformed->mutation.finished) << reformed->mutation.why;
}

// A keep-both space nobody has written, whose founding waits on a member, still answers a converged
// read: finished with no view, once every member has answered that it holds no head. Node 3 runs
// Dannan alone. Node 2 withdraws its word that it reads the form, as an older Dagda shows, and such
// a member saying the space is not open there proves nothing, since it says so of a space in its
// state too: the read names it until it opens the space.
TEST(SimStore, AConvergedReadOfAKeepBothSpaceNobodyWroteFinishesEmptyOnceEveryMemberAnswers) {
  World world(89);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 4, faults, 0, 0, false);
  test::SimStoreOptions options;
  options.runs_store = [](size_t i) { return i != 3; };
  test::SimStore stores(nodes, options);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  for (size_t i = 0; i < 3; ++i) ASSERT_TRUE(stores.up(i));
  ASSERT_FALSE(stores.up(3));
  ASSERT_TRUE(test::run_paced(world, [&] { return says_keep_both(nodes, 0, 1) && says_keep_both(nodes, 0, 2); }));
  nodes.node(2).context().nodes().withdraw(heads::forms_advert);
  ASSERT_TRUE(test::run_paced(world, [&] { return !says_keep_both(nodes, 0, 2) && !says_keep_both(nodes, 1, 2); })) << "node 2's withdrawal never arrived";

  // Node 1 never opens it: it reads the form, and its word that it has not the space is its state's.
  const auto space = open_registers(world, stores, 0, "test/unwritten");
  const auto unproven = converged(world, stores, 0, space);
  ASSERT_TRUE(unproven);
  EXPECT_FALSE(unproven->finished) << "node 2 has not said what it holds";
  EXPECT_NE(unproven->why.find(to_string(nodes.id(2))), std::string::npos) << unproven->why;

  // An older Dagda founds no keep-both space, so node 2 is kept from it here.
  auto older = Context::Registers::defaults();
  older.unread = [&nodes] { return std::vector<heads::NodeId>{nodes.id(2)}; };
  const auto there =
      call<SpaceOpened>(world, [&](auto executor, auto done) { stores.api(2).registers().open("test/unwritten", older, deadline, executor, done); });
  ASSERT_TRUE(there && there->opened) << (there ? there->why : "never answered");
  const auto empty = converged(world, stores, 0, space);
  ASSERT_TRUE(empty);
  EXPECT_TRUE(empty->finished) << empty->why;
  EXPECT_FALSE(empty->view) << "generation " << empty->view->generation;

  const auto refused = call<RegisterEvidence>(
      world, [&](auto executor, auto done) { stores.api(0).registers().commit(space, {heads::RegisterOp::put("k", bytes("v"))}, deadline, executor, done); });
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->mutation.settled, MutationSettled::refused) << "the read founded the space: " << refused->mutation.why;
  EXPECT_EQ(refused->form_not_read, std::vector<heads::NodeId>{nodes.id(2)});
}

// The same read never finishes empty over a write it was not told of. Node 1 founds the space and
// writes alone, cut off, then stops: the read names it while it is away, and again once it is back
// with the space in its state and not open. Once node 1 opens the space the read shows the write.
TEST(SimStore, AConvergedReadDoesNotFinishEmptyWhileAMemberThatWroteAloneIsAway) {
  World world(97);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  for (size_t i = 0; i < 3; ++i) ASSERT_TRUE(stores.up(i));
  ASSERT_TRUE(test::run_paced(world, [&] { return says_keep_both(nodes, 0, 2) && says_keep_both(nodes, 1, 0) && says_keep_both(nodes, 1, 2); }));

  nodes.network().partition({{1}, {0, 2}});
  const auto space = open_registers(world, stores, 1, "test/alone");
  const auto written = call<RegisterEvidence>(world, [&](auto executor, auto done) {
    stores.api(1).registers().commit(space, {heads::RegisterOp::put("k", bytes("alone"))}, deadline, executor, done);
  });
  ASSERT_TRUE(written && written->mutation.finished) << (written ? written->mutation.why : "never answered");
  nodes.stop(1);
  nodes.network().heal();
  const auto active_at_0 = [&](size_t j) {
    const auto active = nodes.node(0).context().nodes().active();
    return std::any_of(active.begin(), active.end(), [&](const auto& record) { return record.id == nodes.id(j); });
  };
  ASSERT_TRUE(test::run_paced(world, [&] { return !active_at_0(1) && active_at_0(2); })) << "node 0 still counts node 1 as active";

  // Node 2 holds the founding back, and says it holds no head of the space.
  nodes.node(2).context().nodes().withdraw(heads::forms_advert);
  ASSERT_TRUE(test::run_paced(world, [&] { return !says_keep_both(nodes, 0, 2); })) << "node 2's withdrawal never arrived";
  auto older = Context::Registers::defaults();
  older.unread = [&nodes] { return std::vector<heads::NodeId>{nodes.id(2)}; };
  const auto there = call<SpaceOpened>(world, [&](auto executor, auto done) { stores.api(2).registers().open("test/alone", older, deadline, executor, done); });
  ASSERT_TRUE(there && there->opened) << (there ? there->why : "never answered");
  ASSERT_EQ(open_registers(world, stores, 0, "test/alone"), space);

  const auto away = converged(world, stores, 0, space);
  ASSERT_TRUE(away);
  EXPECT_FALSE(away->finished) << "a write that finished was answered as nothing";
  EXPECT_NE(away->why.find(to_string(nodes.id(1))), std::string::npos) << away->why;

  nodes.start(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes) && says_keep_both(nodes, 0, 1); }));
  const auto starting = converged(world, stores, 0, space);
  ASSERT_TRUE(starting);
  EXPECT_FALSE(starting->finished) << "node 1's state has the space, and it has not opened it; the read had "
                                   << (starting->view ? "a view of generation " + std::to_string(starting->view->generation) + ", " +
                                                            std::to_string(starting->view->unheard.size()) + " unheard"
                                                      : std::string("no view"));
  EXPECT_NE(starting->why.find(to_string(nodes.id(1))), std::string::npos) << starting->why;

  ASSERT_EQ(open_registers(world, stores, 1, "test/alone"), space);
  EXPECT_TRUE(reads(world, stores, 0, space, "k", bytes("alone"))) << "the write made alone never arrived";
}

// Whether node `i` counts node `j` as active.
bool counts_active(SimNodes& nodes, size_t i, size_t j) {
  const auto active = nodes.node(i).context().nodes().active();
  return std::any_of(active.begin(), active.end(), [&](const auto& record) { return record.id == nodes.id(j); });
}

// Reads on node `i` until a whole read names `unheard` and no one else. A read cut short by a slow
// answer, or taken before news of a node arrived, is read again.
::testing::AssertionResult reads_naming(World& world, test::SimStore& stores, size_t i, const heads::SpaceId& space,
                                        const std::vector<heads::NodeId>& unheard) {
  std::string last = "never answered";
  for (int attempt = 0; attempt < 200; ++attempt) {
    const auto got = converged(world, stores, i, space);
    if (got && got->finished && got->view) {
      if (got->view->short_why.empty() && got->view->unheard == unheard) return ::testing::AssertionSuccess();
      last = "short: \"" + got->view->short_why + "\", unheard:";
      for (const auto& id : got->view->unheard) last += " " + to_string(id);
    } else if (got) {
      last = got->why;
    }
    test::run_paced(world, [] { return false; }, std::chrono::milliseconds(50));
  }
  return ::testing::AssertionFailure() << last;
}

std::optional<RegisterEvidence> put(World& world, test::SimStore& stores, size_t i, const heads::SpaceId& space, const std::string& key) {
  return call<RegisterEvidence>(
      world, [&](auto executor, auto done) { stores.api(i).registers().commit(space, {heads::RegisterOp::put(key, bytes("v"))}, deadline, executor, done); });
}

// A converged read names the member that is away, on the node that wrote since and on the other,
// and stops naming it once it is back and heard.
TEST(SimStore, AConvergedReadNamesAMemberThatIsAway) {
  World world(101);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  for (size_t i = 0; i < 3; ++i) ASSERT_TRUE(stores.up(i));
  ASSERT_TRUE(test::run_paced(world, [&] { return says_keep_both(nodes, 0, 1) && says_keep_both(nodes, 0, 2); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 3; ++i) space = open_registers(world, stores, i, "test/away");
  const auto first = put(world, stores, 0, space, "a");
  ASSERT_TRUE(first && first->mutation.finished) << (first ? first->mutation.why : "never answered");
  ASSERT_TRUE(reads(world, stores, 1, space, "a", bytes("v")));
  EXPECT_TRUE(reads_naming(world, stores, 0, space, {})) << "every member is up";

  nodes.stop(2);
  ASSERT_TRUE(test::run_paced(world, [&] { return !counts_active(nodes, 0, 2) && !counts_active(nodes, 1, 2); }));
  const auto second = put(world, stores, 0, space, "b");
  ASSERT_TRUE(second && second->mutation.finished) << (second ? second->mutation.why : "never answered");
  EXPECT_TRUE(reads_naming(world, stores, 0, space, {nodes.id(2)}));
  EXPECT_TRUE(reads_naming(world, stores, 1, space, {nodes.id(2)}));

  nodes.start(2);
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  ASSERT_EQ(open_registers(world, stores, 2, "test/away"), space);
  EXPECT_TRUE(reads_naming(world, stores, 0, space, {})) << "the member is back";
}

// A later-write-wins space is founded without a member that is away, and wrote it alone. The
// founder's read names that member, and at its return the two heads meet with nothing lost.
TEST(SimStore, AFoundingWithoutTheWriterNamesItAndLosesNothing) {
  World world(103);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  for (size_t i = 0; i < 3; ++i) ASSERT_TRUE(stores.up(i));
  auto old = Context::Registers::defaults();
  old.form.concurrent = heads::ConcurrentRule::later_write_wins;
  const auto open_old = [&](size_t i) {
    const auto opened =
        call<SpaceOpened>(world, [&](auto executor, auto done) { stores.api(i).registers().open("test/older", old, deadline, executor, done); });
    EXPECT_TRUE(opened && opened->opened) << (opened ? opened->why : "never answered");
    return opened ? opened->space : heads::SpaceId{};
  };

  nodes.network().partition({{1}, {0, 2}});
  const auto space = open_old(1);
  const auto alone = put(world, stores, 1, space, "alone");
  ASSERT_TRUE(alone && alone->mutation.finished) << (alone ? alone->mutation.why : "never answered");
  nodes.stop(1);
  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return !counts_active(nodes, 0, 1) && counts_active(nodes, 0, 2); }));

  ASSERT_EQ(open_old(0), space);
  const auto founded = put(world, stores, 0, space, "founder");
  ASSERT_TRUE(founded && founded->mutation.finished) << "a node that is down refused the founding: " << (founded ? founded->mutation.why : "never answered");
  EXPECT_TRUE(reads_naming(world, stores, 0, space, {nodes.id(1)}));

  nodes.start(1);
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  ASSERT_EQ(open_old(1), space);
  for (const size_t i : {0, 1}) {
    EXPECT_TRUE(reads(world, stores, i, space, "alone", bytes("v"))) << "node " << i;
    EXPECT_TRUE(reads(world, stores, i, space, "founder", bytes("v"))) << "node " << i;
  }
  EXPECT_TRUE(reads_naming(world, stores, 0, space, {}));
}

// Naming a member that is away stops no merge: two nodes that wrote apart are read as one head,
// while a third is down.
TEST(SimStore, HeadsMergeWhileAMemberIsAwayAndIsNamed) {
  World world(107);
  NetworkFaults faults;
  faults.max_delay_ms = 10;
  SimNodes nodes(world, 3, faults, 0, 0, false);
  test::SimStore stores(nodes);
  nodes.start_all();
  ASSERT_TRUE(test::run_paced(world, [&] { return everyone_knows_everyone(nodes); }));
  for (size_t i = 0; i < 3; ++i) ASSERT_TRUE(stores.up(i));
  ASSERT_TRUE(test::run_paced(world, [&] { return says_keep_both(nodes, 0, 1) && says_keep_both(nodes, 0, 2); }));
  heads::SpaceId space;
  for (size_t i = 0; i < 3; ++i) space = open_registers(world, stores, i, "test/merge");
  ASSERT_TRUE(put(world, stores, 0, space, "a"));
  ASSERT_TRUE(reads(world, stores, 1, space, "a", bytes("v")));

  nodes.stop(2);
  nodes.network().partition({{0}, {1}, {2}});
  for (const size_t i : {0, 1}) {
    const auto apart = put(world, stores, i, space, i ? "one" : "zero");
    ASSERT_TRUE(apart && apart->mutation.finished) << (apart ? apart->mutation.why : "never answered");
  }
  nodes.network().heal();
  ASSERT_TRUE(test::run_paced(world, [&] { return counts_active(nodes, 0, 1) && counts_active(nodes, 1, 0) && !counts_active(nodes, 0, 2); }));
  EXPECT_TRUE(reads(world, stores, 0, space, "one", bytes("v"))) << "no merge while node 2 is down";
  EXPECT_TRUE(reads(world, stores, 0, space, "zero", bytes("v")));
  EXPECT_TRUE(reads_naming(world, stores, 0, space, {nodes.id(2)}));
}

}  // namespace
}  // namespace dagda
