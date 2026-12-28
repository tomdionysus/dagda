//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "dagda/agree/space_founding.h"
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

using State = FoundingMember::State;
using Result = FoundingReport::Result;

// How the report has node `i`; none if it does not name it.
std::optional<State> state_of(const FoundingReport& report, const dannan::identity::NodeId& id) {
  for (const auto& member : report.members)
    if (member.node == id) return member.state;
  return std::nullopt;
}
// The space takes a change and gives it back, by the genesis table.
void expect_works(AgreeNodes& nodes, size_t on, const std::string& value) {
  const auto written = nodes.write(on, "name", value, nodes.genesis(), 0);
  ASSERT_TRUE(written.committed) << written.why;
  const auto read = nodes.read(on, "name", nodes.genesis(), 0);
  ASSERT_TRUE(read.committed) << read.why;
  EXPECT_EQ(AgreeNodes::value_of(read), value);
}
void expect_votes(AgreeNodes& nodes, bool votes) {
  for (size_t i = 0; i < 3; ++i) EXPECT_EQ(nodes.store(i).ready(), votes) << "node " << i;
}

TEST(SpaceFounding, StoresThatHaveKeptNothingAreFoundedByTheAct) {
  AgreeNodes nodes(3, 3);
  for (size_t i = 0; i < 3; ++i) nodes.start(i, false);
  EXPECT_FALSE(nodes.recover(0).committed);
  expect_votes(nodes, false);

  const auto report = nodes.act(1);
  EXPECT_EQ(report.result, Result::founded) << report.why;
  EXPECT_EQ(report.members.size(), 3u);
  for (size_t i = 0; i < 3; ++i) EXPECT_EQ(state_of(report, nodes.id(i)), State::opened) << "node " << i;
  expect_votes(nodes, true);
  expect_works(nodes, 0, "first");

  // Run again, it changes nothing, and what the space holds is still there after a restart.
  const auto again = nodes.act(2);
  EXPECT_NE(again.result, Result::held) << again.why;
  for (size_t i = 0; i < 3; ++i) {
    nodes.stop(i);
    nodes.start(i, false);
  }
  expect_votes(nodes, true);
  EXPECT_EQ(AgreeNodes::value_of(nodes.read(1, "name", nodes.genesis(), 0)), "first");
}

// The act is run on any node, and only a node that serves the space may propose in it.
TEST(SpaceFounding, ANodeThatDoesNotServeTheSpaceFoundsItThroughOneThatDoes) {
  AgreeNodes nodes(4, 3);
  nodes.set_bystander(3);
  for (size_t i = 0; i < 4; ++i) nodes.start(i, false);
  const auto report = nodes.act(3);
  EXPECT_EQ(report.result, Result::founded) << report.why;
  EXPECT_EQ(state_of(report, nodes.id(3)), State::not_serving);
  for (size_t i = 0; i < 3; ++i) EXPECT_EQ(state_of(report, nodes.id(i)), State::opened) << "node " << i;
  expect_votes(nodes, true);
  expect_works(nodes, 0, "first");

  const auto again = nodes.act(3);
  EXPECT_EQ(again.result, Result::already) << again.why;
  EXPECT_EQ(AgreeNodes::value_of(nodes.read(1, "name", nodes.genesis(), 0)), "first");
}

TEST(SpaceFounding, AMemberThatStopsBeforeTheTableIsAgreedIsNotWaitedForToTheEnd) {
  AgreeNodes nodes(4, 3);
  nodes.set_bystander(3);
  for (size_t i = 0; i < 4; ++i) nodes.start(i, false);
  // Three steps to each of three members, and then the first request to agree the table.
  nodes.lose_founding(9);
  const auto report = nodes.act(3);
  EXPECT_EQ(report.result, Result::founded) << report.why;
  EXPECT_EQ(nodes.founding_requests(), 10u) << "one asked in the place of the one that did not answer";
  expect_works(nodes, 0, "first");
}

TEST(SpaceFounding, AMemberThatHasKeptAnythingHoldsTheActAndNobodyIsOpened) {
  AgreeNodes nodes(3, 3);
  // Node 2 voted once, with node 1, and then the other two lost their disks.
  for (size_t i = 0; i < 3; ++i) nodes.start(i, true);
  ASSERT_TRUE(nodes.write(2, "name", "kept", nodes.genesis(), 0).committed);
  nodes.replace_disk(0);
  nodes.replace_disk(1);
  nodes.start(0, false);
  nodes.start(1, false);

  const auto report = nodes.act(0);
  EXPECT_NE(report.result, Result::founded);
  EXPECT_EQ(state_of(report, nodes.id(2)), State::kept);
  EXPECT_FALSE(nodes.store(0).ready());
  EXPECT_FALSE(nodes.store(1).ready());
}

TEST(SpaceFounding, ANodeWhoseDiskIsReplacedAfterTheActRecoversAndIsNotOpenedByAnother) {
  AgreeNodes nodes(3, 3);
  for (size_t i = 0; i < 3; ++i) nodes.start(i, false);
  ASSERT_EQ(nodes.act(0).result, Result::founded);
  expect_works(nodes, 0, "kept");
  nodes.replace_disk(2);
  nodes.start(2, false);

  // The old act's requests, each delivered again, and then a new act.
  nodes.redeliver_founding(2);
  EXPECT_FALSE(nodes.store(2).ready()) << "a late request of the finished act opened a store that lost its votes";
  EXPECT_NE(nodes.act(2).result, Result::founded);
  EXPECT_FALSE(nodes.store(2).ready());

  const auto recovered = nodes.recover(2);
  EXPECT_TRUE(recovered.committed) << recovered.why;
  EXPECT_TRUE(nodes.store(2).ready());
  EXPECT_EQ(AgreeNodes::value_of(nodes.read(2, "name", nodes.genesis(), 0)), "kept");
}

TEST(SpaceFounding, AMemberThatDoesNotAnswerHoldsTheActByName) {
  AgreeNodes nodes(3, 3);
  nodes.start(0, false);
  nodes.start(1, false);
  const auto down = nodes.act(0);
  EXPECT_EQ(down.result, Result::held);
  EXPECT_FALSE(down.why.empty());
  EXPECT_EQ(state_of(down, nodes.id(2)), State::silent);
  EXPECT_FALSE(nodes.store(0).ready()) << "a majority is not enough: the third may remember";
  EXPECT_FALSE(nodes.store(1).ready());

  nodes.start(2, false);
  nodes.set_old(2, true);
  const auto old = nodes.act(0);
  EXPECT_EQ(old.result, Result::held);
  EXPECT_EQ(state_of(old, nodes.id(2)), State::silent);
  EXPECT_FALSE(nodes.store(0).ready());

  nodes.set_old(2, false);
  const auto whole = nodes.act(0);
  EXPECT_EQ(whole.result, Result::founded) << whole.why;
  expect_votes(nodes, true);
  expect_works(nodes, 1, "first");
}

TEST(SpaceFounding, AnActStoppedAfterAnyOfItsRequestsIsFinishedFromAnotherNode) {
  size_t whole = 0;
  {
    AgreeNodes nodes(3, 3);
    for (size_t i = 0; i < 3; ++i) nodes.start(i, false);
    ASSERT_EQ(nodes.act(0).result, Result::founded);
    whole = nodes.founding_requests();
  }
  ASSERT_GE(whole, 6u) << "three steps to each of two others";
  for (size_t stop = 0; stop < whole; ++stop) {
    SCOPED_TRACE("stopped after request " + std::to_string(stop));
    AgreeNodes nodes(3, 3);
    for (size_t i = 0; i < 3; ++i) nodes.start(i, false);
    nodes.pass_founding(stop);
    EXPECT_NE(nodes.act(0).result, Result::founded);
    nodes.pass_founding(std::nullopt);
    nodes.stop(0);
    nodes.start(0, false);
    const auto finished = nodes.act(1);
    EXPECT_NE(finished.result, Result::held) << finished.why;
    expect_votes(nodes, true);
    expect_works(nodes, 2, "first");
  }
}

TEST(SpaceFounding, AMemberWhoseDiskIsReplacedBetweenItsBindingAndItsOpeningIsNotOpened) {
  AgreeNodes nodes(3, 3);
  for (size_t i = 0; i < 3; ++i) nodes.start(i, false);
  // Both others asked and bound, neither opened. The node that runs the act opens its own store with
  // no request that could be held back, once every store is bound.
  nodes.pass_founding(4);
  ASSERT_NE(nodes.act(0).result, Result::founded);
  nodes.pass_founding(std::nullopt);
  ASSERT_TRUE(nodes.store(0).ready());
  for (size_t i = 1; i < 3; ++i) ASSERT_FALSE(nodes.store(i).ready()) << "node " << i;
  nodes.replace_disk(2);
  nodes.start(2, false);
  nodes.redeliver_founding(2);
  EXPECT_FALSE(nodes.store(2).ready()) << "it was bound by a request meant for the store before it";
}

TEST(SpaceFounding, TheNodesThatHoldTheSlotsNowHoldTheActThoughTheFirstNodesAreEmpty) {
  AgreeNodes nodes(4, 1);
  for (size_t i = 0; i < 4; ++i) nodes.start(i, true);
  ASSERT_TRUE(nodes.found(0).committed);
  const std::vector<dannan::identity::NodeId> later{nodes.id(1), nodes.id(2), nodes.id(3)};
  for (dannan::agree::Slot slot = 0; slot < AgreeNodes::slots; ++slot) ASSERT_TRUE(nodes.transfer(0, slot, nodes.genesis(), 0, later, 1).committed);
  ASSERT_TRUE(nodes.write(1, "name", "kept", later, 1).committed);
  nodes.replace_disk(0);
  nodes.start(0, false);

  EXPECT_NE(nodes.act(0).result, Result::founded);
  EXPECT_FALSE(nodes.store(0).ready()) << "it would answer for the first table, which the space has left";
  EXPECT_EQ(AgreeNodes::value_of(nodes.read(1, "name", later, 1)), "kept");
}

TEST(SpaceFounding, AFirstNodeThatHasLeftTheRosterIsPassedOverAndNamed) {
  AgreeNodes nodes(4, 4);
  for (size_t i = 0; i < 3; ++i) nodes.start(i, false);
  nodes.retire(3);
  const auto report = nodes.act(0);
  EXPECT_EQ(report.result, Result::founded) << report.why;
  EXPECT_EQ(state_of(report, nodes.id(3)), State::retired);
  expect_votes(nodes, true);
}

// Each node keeps its own roster. One that lost its state knows too few, and those it misses are not
// retired: they are the ones that may remember.
TEST(SpaceFounding, AMemberOnlyTheOthersKnowOfHoldsTheActByName) {
  AgreeNodes nodes(3, 3);
  for (size_t i = 0; i < 3; ++i) nodes.start(i, false);
  nodes.know(0, {nodes.id(0), nodes.id(1)});
  const auto report = nodes.act(0);
  EXPECT_EQ(report.result, Result::held);
  EXPECT_NE(report.why.find(dannan::identity::to_string(nodes.id(2))), std::string::npos) << report.why;
  expect_votes(nodes, false);
}

TEST(SpaceFounding, ANodeThatKnowsOnlyItselfOpensNothing) {
  AgreeNodes nodes(3, 3);
  for (size_t i = 0; i < 3; ++i) nodes.start(i, false);
  nodes.know(0, {nodes.id(0)});
  nodes.cut_off(0);
  const auto report = nodes.act(0);
  EXPECT_EQ(report.result, Result::held);
  EXPECT_FALSE(report.why.empty());
  expect_votes(nodes, false);
}

TEST(SpaceFounding, TwoActsAtOnceLeaveTheSpaceFoundedOnce) {
  AgreeNodes nodes(3, 3);
  for (size_t i = 0; i < 3; ++i) nodes.start(i, false);
  std::optional<FoundingReport> first;
  nodes.founding(0).found(AgreeNodes::space, AgreeNodes::patience, nodes.world.io.get_executor(), [&](FoundingReport told) { first = std::move(told); });
  const auto second = nodes.act(1);
  ASSERT_TRUE(nodes.world.run_until([&] { return first.has_value(); }, 1'000'000));
  EXPECT_TRUE(first->result != Result::held || second.result != Result::held) << first->why << "; " << second.why;
  expect_votes(nodes, true);
  expect_works(nodes, 0, "first");
}

TEST(SpaceFounding, AStoreMadeFreshBesideUpgradedOnesIsBoundAndOpenedWithThem) {
  AgreeNodes nodes(3, 3);
  nodes.start(0, false);
  nodes.start(1, false);
  nodes.start(2, true);
  ASSERT_TRUE(nodes.store(2).ready());
  const auto report = nodes.act(0);
  EXPECT_EQ(report.result, Result::founded) << report.why;
  expect_votes(nodes, true);
  expect_works(nodes, 2, "first");
}

TEST(SpaceFounding, AChangeProposedBeforeTheOpeningIsRefusedWithItsReasonAndCommitsAfterIt) {
  AgreeNodes nodes(3, 3);
  for (size_t i = 0; i < 3; ++i) nodes.start(i, false);
  nodes.pass_founding(4);
  ASSERT_NE(nodes.act(0).result, Result::founded);
  const auto early = nodes.write(0, "name", "early", nodes.genesis(), 0);
  EXPECT_FALSE(early.committed);
  EXPECT_FALSE(early.why.empty());
  nodes.pass_founding(std::nullopt);
  const auto report = nodes.act(0);
  EXPECT_NE(report.result, Result::held) << report.why;
  expect_works(nodes, 0, "early");
}

TEST(SpaceFounding, ANewClusterNeedsNoAct) {
  AgreeNodes nodes(3, 3);
  for (size_t i = 0; i < 3; ++i) nodes.start(i, true);
  ASSERT_TRUE(nodes.found(0).committed);
  expect_works(nodes, 0, "first");
  for (size_t i = 0; i < 3; ++i) EXPECT_EQ(nodes.founding(i).state(AgreeNodes::space), SpaceState::working) << "node " << i;
}

TEST(SpaceFounding, ASpaceThatWaitsToBeFoundedSaysSoAndIsNeverCalledWorking) {
  AgreeNodes nodes(3, 3);
  nodes.start(0, false);
  EXPECT_EQ(nodes.founding(0).state(AgreeNodes::space), SpaceState::unknown) << "nobody has answered yet";
  EXPECT_EQ(nodes.founding(0).state("another"), std::nullopt);
  nodes.start(1, false);
  nodes.start(2, false);
  // Of itself, with nobody asking: past the time between two looks.
  nodes.pass(70'000);
  for (size_t i = 0; i < 3; ++i) EXPECT_EQ(nodes.founding(i).state(AgreeNodes::space), SpaceState::unfounded) << "node " << i;
  EXPECT_TRUE(test::saw(*nodes.sink, "waits to be founded")) << "the log does not say what the operator must do";

  ASSERT_EQ(nodes.act(0).result, Result::founded);
  for (size_t i = 0; i < 3; ++i) EXPECT_EQ(nodes.founding(i).state(AgreeNodes::space), SpaceState::working) << "node " << i;

  // One that lost its disk has a majority to recover from: it is not told to found anything.
  expect_works(nodes, 0, "kept");
  nodes.replace_disk(2);
  nodes.start(2, false);
  nodes.pass(70'000);
  EXPECT_EQ(nodes.founding(2).state(AgreeNodes::space), SpaceState::recovering);
}

}  // namespace
}  // namespace dagda::agree
