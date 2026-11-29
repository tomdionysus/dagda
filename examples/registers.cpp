//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The register map through Context::registers(), on a two-node in-process cluster: open a
// space on both nodes, commit, read and list, a conditional write refused, reads at a named
// head while the space moves on, following the change with a watch and changed(), and the
// other node reading the write. The Registers guide quotes it between its markers.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <string>
#include <string_view>
#include <vector>

#include "dagda/context.h"
#include "dagda/test/fixtures/cluster.h"

namespace dagda {
namespace {

store::Bytes bytes(std::string_view text) { return store::Bytes(text.begin(), text.end()); }

TEST(Example, Registers) {
  // Where the watch below posts its notices: made before the cluster, so it outlives the
  // nodes that post to it.
  boost::asio::io_context io;

  // [open]
  test::Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto deadline = std::chrono::milliseconds(10000);

  // Both nodes open the same space with the same options: HLC stamps, a 30-day tombstone
  // window. A node opening it with other options would be refused by the head.
  auto& registers = a.api().registers();
  const auto on_a = registers.open("example/colours", Context::Registers::defaults(), deadline);
  ASSERT_TRUE(on_a.opened) << on_a.why;
  const auto on_b = b.api().registers().open("example/colours", Context::Registers::defaults(), deadline);
  ASSERT_TRUE(on_b.opened) << on_b.why;
  ASSERT_EQ(on_a.space, on_b.space);
  const auto space = on_a.space;
  // An opened space has no decoded head until a read or a commit stands on one.
  ASSERT_TRUE(a.api().heads().read(space, HeadRead::converged, deadline).view);
  // [open]

  // [commit]
  // Two puts in one commit, all or nothing. The evidence names each key's new version,
  // (stamp, node id), for a later conditional write.
  const auto first =
      registers.commit(space, {heads::RegisterOp::put("colour/door", bytes("red")), heads::RegisterOp::put("colour/wall", bytes("white"))}, deadline);
  ASSERT_TRUE(first.mutation.finished) << first.mutation.why;
  const auto door_red = first.written.at("colour/door");
  EXPECT_EQ(door_red.node, a.id());

  // Reads at the current view. Each names the head it read, `at`.
  const auto door = registers.get(space, "colour/door", deadline);
  ASSERT_TRUE(door.finished) << door.why;
  ASSERT_TRUE(door.value);
  EXPECT_EQ(door.value->value, bytes("red"));
  EXPECT_EQ(door.value->version(), door_red);
  const auto loaded_at = door.at;

  // Finding nothing is a finished read with no value, not a failure.
  const auto roof = registers.get(space, "colour/roof", deadline);
  ASSERT_TRUE(roof.finished) << roof.why;
  EXPECT_FALSE(roof.value);

  // A page of live registers under a prefix: at most 100 keys visited.
  const auto listed = registers.list(space, "colour/", {}, 100, deadline);
  ASSERT_TRUE(listed.finished) << listed.why;
  EXPECT_EQ(listed.page.items.size(), 2u);
  // [commit]

  // [conflict]
  // Create-if-absent on a key that holds a value: refused on this node's view, nothing
  // committed, and the evidence carries the register that was found.
  const auto refused = registers.commit(space, {heads::RegisterOp::put("colour/door", bytes("blue"), {}, {}, heads::RegisterExpect::absent())}, deadline);
  EXPECT_FALSE(refused.mutation.finished);
  ASSERT_TRUE(refused.conflict);
  EXPECT_EQ(*refused.conflict, "colour/door");
  ASSERT_TRUE(refused.found);
  EXPECT_EQ(refused.found->version(), door_red);
  // [conflict]

  // [watch]
  // Follow the space from the head the reads were at: each move of this node's committed
  // head is posted to the executor given, never called inline.
  std::vector<heads::HeadMoved> moves;
  const auto watch = a.api().heads().watch(space, io.get_executor(), [&](heads::HeadMoved move) { moves.push_back(move); });
  ASSERT_TRUE(watch.watching) << watch.why;
  // [watch]

  // [moves]
  // Overwrite the door only if it still holds the version read: it does, so this commits.
  const auto second = registers.commit(space,
                                       {heads::RegisterOp::put("colour/door", bytes("green"), {}, {}, heads::RegisterExpect::at(door_red)),
                                        heads::RegisterOp::put("colour/roof", bytes("slate"))},
                                       deadline);
  ASSERT_TRUE(second.mutation.finished) << second.mutation.why;
  const auto now = registers.get(space, "colour/door", deadline);
  ASSERT_TRUE(now.finished) << now.why;
  EXPECT_EQ(now.value->value, bytes("green"));
  EXPECT_NE(now.at, loaded_at);

  // The head the first reads were at still answers what it held.
  const auto then = registers.get_at(space, loaded_at, "colour/door", deadline);
  ASSERT_TRUE(then.finished) << then.why;
  EXPECT_EQ(then.value->value, bytes("red"));
  EXPECT_EQ(then.at, loaded_at);
  EXPECT_FALSE(registers.get_at(space, loaded_at, "colour/roof", deadline).value) << "the roof was written after that head";
  EXPECT_EQ(registers.list_at(space, loaded_at, "colour/", {}, 100, deadline).page.items.size(), 2u);
  EXPECT_EQ(registers.list(space, "colour/", {}, 100, deadline).page.items.size(), 3u);
  // [moves]

  // [changed]
  // The notices chain from the loaded head; changed() between the first notice's `before`
  // and the last one's `after` is exactly what a host must apply to catch up, both sides.
  io.run();
  ASSERT_FALSE(moves.empty());
  EXPECT_EQ(moves.front().before, loaded_at);
  const auto changes = registers.changed(space, moves.front().before, moves.back().after, "colour/", {}, 100, deadline);
  ASSERT_TRUE(changes.finished) << changes.why;
  ASSERT_EQ(changes.page.items.size(), 2u);
  EXPECT_EQ(changes.page.items[0].key, "colour/door");
  EXPECT_EQ(changes.page.items[0].before->value, bytes("red"));
  EXPECT_EQ(changes.page.items[0].after->value, bytes("green"));
  EXPECT_EQ(changes.page.items[1].key, "colour/roof");
  EXPECT_FALSE(changes.page.items[1].before);
  EXPECT_EQ(changes.page.items[1].after->value, bytes("slate"));
  // Withdrawn before the io context goes.
  a.api().heads().unwatch(space, watch.token);
  // [changed]

  // [remove]
  // A remove writes a tombstone: get() answers nothing, get_register() the tombstone.
  ASSERT_TRUE(registers.commit(space, {heads::RegisterOp::remove("colour/wall")}, deadline).mutation.finished);
  const auto wall = registers.get(space, "colour/wall", deadline);
  ASSERT_TRUE(wall.finished) << wall.why;
  EXPECT_FALSE(wall.value);
  const auto tombstone = registers.get_register(space, "colour/wall", deadline);
  ASSERT_TRUE(tombstone.finished) << tombstone.why;
  ASSERT_TRUE(tombstone.value);
  EXPECT_TRUE(tombstone.value->tombstone);
  // [remove]

  // [peer]
  // The other node takes a's commits through acceptance, their HLC stamps admitted there,
  // and reads the same register with the same version.
  const auto door_green = second.written.at("colour/door");
  EXPECT_TRUE(test::wait_until([&] {
    (void)b.api().heads().read(space, HeadRead::converged, deadline);
    const auto there = b.api().registers().get(space, "colour/door", deadline);
    return there.finished && there.value && there.value->version() == door_green;
  })) << "b never held a's register";
  // [peer]
}

}  // namespace
}  // namespace dagda
