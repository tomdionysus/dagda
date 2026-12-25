//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include "dagda/test/fixtures/agree_nodes.h"

// When a store that holds nothing may vote (TODO/2026-12-25-founding-a-durable-space.md, section 8):
// never while another node may remember what this one has forgotten.

namespace dagda::agree {
namespace {

using test::AgreeNodes;

// A cluster grown from one node: the genesis set is that node alone for ever, though three nodes hold
// every slot. Its disk is replaced, and it starts where it hears from nobody. A majority still holds
// the space, so it must not vote; voting, it would answer for the genesis set, and commit alone what
// contradicts them.
TEST(AgreeFounding, ALoneGenesisNodeThatLostItsDiskDoesNotVoteUntilItHasHeardFromTheOthers) {
  AgreeNodes nodes(3, 1);
  for (size_t i = 0; i < 3; ++i) nodes.start(i, true);
  const auto founded = nodes.found(0);
  ASSERT_TRUE(founded.committed) << founded.why;
  for (dannan::agree::Slot slot = 0; slot < AgreeNodes::slots; ++slot) {
    const auto moved = nodes.transfer(0, slot, nodes.genesis(), 0, nodes.every_id(), 1);
    ASSERT_TRUE(moved.committed) << "slot " << slot << ": " << moved.why;
  }
  const auto written = nodes.write(0, "name", "kept", nodes.every_id(), 1);
  ASSERT_TRUE(written.committed) << written.why;

  nodes.cut_off(0);
  nodes.replace_disk(0);
  nodes.start(0, false);
  ASSERT_FALSE(nodes.store(0).ready());
  const auto alone = nodes.recover(0);
  EXPECT_FALSE(alone.committed) << "it recovered from nobody";
  EXPECT_FALSE(alone.why.empty());
  EXPECT_FALSE(nodes.store(0).ready()) << "a store that lost its state votes, having heard from nobody";
  EXPECT_FALSE(nodes.write(0, "name", "forked", nodes.genesis(), 0).committed) << "it committed alone, against a majority that holds the name";

  // The others never stopped agreeing.
  const auto theirs = nodes.read(1, "name", nodes.every_id(), 1);
  ASSERT_TRUE(theirs.committed) << theirs.why;
  EXPECT_EQ(AgreeNodes::value_of(theirs), "kept");

  nodes.heal();
  const auto recovered = nodes.recover(0);
  EXPECT_TRUE(recovered.committed) << recovered.why;
  EXPECT_TRUE(nodes.store(0).ready());
  const auto read = nodes.read(0, "name", nodes.every_id(), 1);
  ASSERT_TRUE(read.committed) << read.why;
  EXPECT_EQ(AgreeNodes::value_of(read), "kept");
}

}  // namespace
}  // namespace dagda::agree
