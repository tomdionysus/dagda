//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Step 7 (c): the question asked before a CONTROL object goes sooner than the grace. From the
// design: every member that is not retired is asked, and so is every node present; a claim, a
// reader's hold, a put within the grace or the inventory keeps the object; a node that cannot tell
// gives no answer; one member silent, or one that counts a member nobody asked, leaves every object
// its whole grace.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "dagda/store/messages.h"
#include "dagda/store/unkept.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/reachability.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/test/fixtures/gate.h"

namespace dagda::store {
namespace {

using namespace std::chrono_literals;
using contract::RetentionClass;
using dannan::identity::NodeId;
using dannan::net::Handled;
using test::Cluster;
using test::ClusterNode;

ObjectId numbered_id(uint64_t n) { return object_id(test::numbered(n)); }

// A currency that says what a case gives it, by the number of times it is asked.
class Scripted final : public InventoryCurrency {
 public:
  std::optional<std::string> behind(const contract::InventoryHorizon&) const override {
    ++asked;
    return answer ? answer(asked) : std::nullopt;
  }
  bool by_claims() const override { return no_state; }
  std::function<std::optional<std::string>(int)> answer;
  bool no_state = false;
  mutable int asked = 0;
};

// Three nodes, each with an owner whose inventory is published and names no CONTROL object but
// those a case gives.
struct Members {
  std::vector<std::unique_ptr<test::TestProvider>> owners;
  Cluster cluster;
  ClusterNode& a = cluster.add("a");
  ClusterNode& b = cluster.add("b");
  ClusterNode& c = cluster.add("c");
  std::optional<UnkeptSurvey> survey;

  void start() {
    cluster.start_all();
    ASSERT_TRUE(cluster.converged());
    for (auto* node : {&a, &b, &c}) publish(*node);
    survey.emplace(a.context(), 5000ms);
  }
  void publish(ClusterNode& node, std::vector<ObjectId> control = {}) {
    auto& owner = *owners.emplace_back(std::make_unique<test::TestProvider>());
    owner.answer.complete = true;
    owner.answer.control = std::move(control);
    node.dagda_node().register_reachability(domain::domain_v1, owner);
    ASSERT_TRUE(node.dagda_node().publish_inventory());
  }
};

// What a node says of itself.
struct Alone {
  std::unique_ptr<test::TestProvider> owner = std::make_unique<test::TestProvider>();
  Cluster cluster;
  ClusterNode& a = cluster.add("a");
  Scripted currency;
  std::set<ObjectId> held;
  std::string why;

  void start(std::vector<ObjectId> referenced = {}) {
    cluster.start_all();
    ASSERT_TRUE(cluster.converged());
    owner->answer.complete = true;
    owner->answer.control = std::move(referenced);
    a.dagda_node().register_reachability(domain::domain_v1, *owner);
    ASSERT_TRUE(a.dagda_node().publish_inventory());
  }
  std::optional<std::vector<bool>> ask(const std::vector<ObjectId>& ids) {
    const UnkeptReplica replica{a.claims(), a.ledger(), currency, [this](const ObjectId& id) { return held.contains(id); }, 60000ms, cluster.ports().wall()};
    return unkept_here(replica, ids, why);
  }
  uint64_t now() { return static_cast<uint64_t>(cluster.ports().wall().unix_ms()); }
  // Claimed here once and released.
  void released(const ObjectId& id) {
    a.claims().retain(RetentionClass::control, id, {a.id(), 1});
    ASSERT_EQ(a.claims().release_observed(RetentionClass::control, {id}, {{a.id(), 1}}), 1u);
  }
};

TEST(StoreUnkept, AClaimAHoldAFreshPutAndTheInventoryEachKeepAnObject) {
  const auto claimed = numbered_id(1), held = numbered_id(2), put_again = numbered_id(3), named = numbered_id(4), free = numbered_id(5),
             unknown = numbered_id(6), put_long_ago = numbered_id(7);
  Alone node;
  node.start({named});
  node.a.claims().retain(RetentionClass::control, claimed, {node.a.id(), 1});
  for (const auto& id : {held, put_again, named, free, put_long_ago}) node.released(id);
  node.held.insert(held);
  ASSERT_TRUE(node.a.claims().put_again(RetentionClass::control, put_again, node.now()));
  ASSERT_TRUE(node.a.claims().put_again(RetentionClass::control, put_long_ago, node.now() - 3600000));

  const auto said = node.ask({claimed, held, put_again, named, free, unknown, put_long_ago});
  ASSERT_TRUE(said) << node.why;
  EXPECT_EQ(*said, (std::vector<bool>{false, false, false, false, true, true, true}));
  EXPECT_EQ(node.currency.asked, 2) << "asked before the judgement and after it";
}

// A claim that names its space, by a commit or by a put, on what this node holds.
constexpr contract::SpaceId some_space{{7}};
contract::NamedClaim by(contract::ClaimKind kind, const dannan::identity::NodeId& author) { return {some_space, kind, author, 1}; }

TEST(StoreUnkept, AClaimThatNamesItsSpaceKeepsAnObjectUntilItIsReleased) {
  const auto committed = numbered_id(8), put = numbered_id(9);
  Alone node;
  node.start();
  auto& claims = node.a.claims();
  ASSERT_TRUE(claims
                  .retain_named(RetentionClass::control,
                                {{by(contract::ClaimKind::commit, node.a.id()), {committed}}, {by(contract::ClaimKind::put, node.a.id()), {put}}})
                  .empty());
  auto said = node.ask({committed, put});
  ASSERT_TRUE(said) << node.why;
  EXPECT_EQ(*said, (std::vector<bool>{false, false}));

  ASSERT_EQ(claims.release_named(RetentionClass::control, {committed, put}, {some_space, {{node.a.id(), 1}}, {{node.a.id(), 1}}}), 2u);
  said = node.ask({committed, put});
  ASSERT_TRUE(said) << node.why;
  EXPECT_EQ(*said, (std::vector<bool>{true, true}));
}

TEST(StoreUnkept, ANodeThatCannotTellGivesNoAnswer) {
  const auto id = numbered_id(11);
  Alone node;
  node.start();
  node.released(id);

  node.currency.answer = [](int) { return "behind"; };
  EXPECT_FALSE(node.ask({id}));
  EXPECT_EQ(node.why, "behind");

  // The state moves while the answer is being made.
  node.currency.asked = 0;
  node.currency.answer = [](int asked) -> std::optional<std::string> { return asked == 1 ? std::nullopt : std::optional<std::string>("moved"); };
  EXPECT_FALSE(node.ask({id}));
  EXPECT_EQ(node.why, "moved");

  node.currency.answer = {};
  node.currency.no_state = true;
  EXPECT_FALSE(node.ask({id})) << "neither an owner nor a space open: it may hold a head it has not opened";
}

TEST(StoreUnkept, APutLaterThanTheClockCountsAsFresh) {
  contract::ClaimStore::Claims claims;
  EXPECT_FALSE(put_again_within(claims, 1000ms, 5000)) << "never put again";
  claims.put_again_ms = 5000;
  EXPECT_TRUE(put_again_within(claims, 1000ms, 5999));
  EXPECT_FALSE(put_again_within(claims, 1000ms, 6000));
  EXPECT_TRUE(put_again_within(claims, 1000ms, 4000)) << "the clock went back";
}

TEST(StoreUnkept, WhatNoMemberKeepsIsUnkeptAndWhatOneKeepsIsNot) {
  const auto free = numbered_id(21), claimed_on_b = numbered_id(22), named_on_c = numbered_id(23);
  Members at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  at.b.claims().retain(RetentionClass::control, claimed_on_b, {at.b.id(), 1});
  ASSERT_NO_FATAL_FAILURE(at.publish(at.c, {named_on_c}));
  EXPECT_EQ(at.survey->unkept({free, claimed_on_b, named_on_c}), std::vector<ObjectId>{free});
  EXPECT_EQ(at.b.calls_of(message::unkept_objects), 1u);
  EXPECT_EQ(at.c.calls_of(message::unkept_objects), 1u);
  EXPECT_EQ(at.a.calls_of(message::unkept_objects), 0u) << "its own answer is the caller's";
}

TEST(StoreUnkept, OneMemberSilentKeepsThemAll) {
  Members at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  at.c.interpose([](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<Handled> {
    if (type == message::unkept_objects) return Handled::failed(503, "silenced", "this case's");
    return std::nullopt;
  });
  EXPECT_TRUE(at.survey->unkept({numbered_id(31)}).empty());
  EXPECT_EQ(at.c.calls_of(message::unkept_objects), 1u);
}

TEST(StoreUnkept, OneThatCountsAMemberNobodyAskedKeepsThemAll) {
  Members at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  NodeId stranger{};
  stranger.bytes.back() = 9;
  std::set<NodeId> counted{at.a.id(), at.b.id(), at.c.id()};
  const auto answers = [&counted](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<Handled> {
    if (type != message::unkept_objects) return std::nullopt;
    return Handled::processed({message::unkept_objects_reply, message::encode_unkept({counted, {true}}), {}});
  };
  const auto id = numbered_id(41);
  at.b.interpose(answers);
  EXPECT_EQ(at.survey->unkept({id}), std::vector<ObjectId>{id}) << "it counts those that were asked";
  counted.insert(stranger);
  EXPECT_TRUE(at.survey->unkept({id}).empty());
}

// One that joins while the others are asked may keep the object, and was not asked: the round frees
// nothing, and the next one asks it too.
TEST(StoreUnkept, AMemberThatJoinsDuringTheRoundMustAnswerToo) {
  Members at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  dannan::test::Gate gate;
  for (auto* peer : {&at.b, &at.c})
    peer->interpose([&gate](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<Handled> {
      if (type == message::unkept_objects) gate.enter_and_wait();
      return std::nullopt;
    });
  const auto id = numbered_id(45);
  UnkeptSurvey survey(at.a.context(), 60000ms);
  auto round = std::async(std::launch::async, [&] { return survey.unkept({id}); });
  const dannan::test::GateOpener opener(gate);
  ASSERT_TRUE(gate.wait_for_entries(1));
  auto& late = at.cluster.add("d");
  late.start();
  ASSERT_TRUE(at.cluster.converged());
  ASSERT_NO_FATAL_FAILURE(at.publish(late));
  gate.open();
  EXPECT_TRUE(round.get().empty()) << "freed without the answer of the one that joined";
  EXPECT_EQ(late.calls_of(message::unkept_objects), 0u);
  EXPECT_EQ(survey.unkept({id}), std::vector<ObjectId>{id});
  EXPECT_EQ(late.calls_of(message::unkept_objects), 1u);
}

// The peers may not have heard of it when they answer, so their answers do not name it: the node that asks
// looks at its own members again before it frees.
TEST(StoreUnkept, AMemberThePeersHaveNotHeardOfMustAnswerToo) {
  Members at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  const std::set<NodeId> before{at.a.id(), at.b.id(), at.c.id()};
  dannan::test::Gate gate;
  for (auto* peer : {&at.b, &at.c})
    peer->interpose([&](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<Handled> {
      if (type != message::unkept_objects) return std::nullopt;
      gate.enter_and_wait();
      return Handled::processed({message::unkept_objects_reply, message::encode_unkept({before, {true}}), {}});
    });
  const auto id = numbered_id(46);
  UnkeptSurvey survey(at.a.context(), 60000ms);
  auto round = std::async(std::launch::async, [&] { return survey.unkept({id}); });
  const dannan::test::GateOpener opener(gate);
  ASSERT_TRUE(gate.wait_for_entries(1));
  auto& late = at.cluster.add("d");
  late.start();
  ASSERT_TRUE(at.cluster.converged());
  gate.open();
  EXPECT_TRUE(round.get().empty()) << "freed without the answer of the one that joined";
  EXPECT_EQ(late.calls_of(message::unkept_objects), 0u);
}

TEST(StoreUnkept, AMoreThanOneBatchIsAskedInBatches) {
  Members at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  std::vector<ObjectId> ids;
  for (uint64_t n = 0; n < message::max_unkept_batch + 1; ++n) ids.push_back(numbered_id(1000 + n));
  // Kept by both peers, so that whichever is asked first keeps it: peers are asked in no set order.
  for (auto* peer : {&at.b, &at.c}) peer->claims().retain(RetentionClass::control, ids.back(), {peer->id(), 1});
  const auto unkept = at.survey->unkept(ids);
  ids.pop_back();
  EXPECT_EQ(unkept, ids);
  EXPECT_EQ(at.b.calls_of(message::unkept_objects) + at.c.calls_of(message::unkept_objects), 3u) << "the second peer is asked only of what the first let go";
}

TEST(StoreUnkept, OnceStoppedNothingIsAskedAndNothingIsUnkept) {
  Members at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  at.survey->begin_stop();
  EXPECT_TRUE(at.survey->unkept({numbered_id(51)}).empty());
  EXPECT_EQ(at.cluster.calls_of(message::unkept_objects), 0u);
}

TEST(StoreUnkept, ANodeAloneAsksNobody) {
  Alone node;
  node.start();
  UnkeptSurvey survey(node.a.context(), 5000ms);
  const auto id = numbered_id(61);
  EXPECT_EQ(survey.unkept({id}), std::vector<ObjectId>{id});
}

// A claim that passes between the two members asked, held by one of them at every moment. At each of
// the first `moves` questions the member not asked takes the claim, and then the one asked lets its
// own go: an answer that nothing keeps the object is true of that member and false of the cluster.
struct Passing {
  explicit Passing(int moves) : _left(moves) {}

  void start() {
    ASSERT_NO_FATAL_FAILURE(at.start());
    for (auto* asked : {&at.b, &at.c}) {
      auto* other = asked == &at.b ? &at.c : &at.b;
      asked->interpose(
          [this, asked, other](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<Handled> {
            if (type == message::unkept_objects) pass(*asked, *other);
            return std::nullopt;
          });
    }
  }
  bool claimed() { return at.b.claims().retained(RetentionClass::control, id) || at.c.claims().retained(RetentionClass::control, id); }

  const ObjectId id = numbered_id(71);
  Members at;
  int passed = 0;

 private:
  void pass(ClusterNode& asked, ClusterNode& other) {
    const std::lock_guard lock(_mutex);
    if (!_left) return;
    --_left;
    ++passed;
    other.claims().retain(RetentionClass::control, id, {at.a.id(), ++_sequence});
    if (_sequence > 1) asked.claims().release_observed(RetentionClass::control, {id}, {{at.a.id(), _sequence - 1}});
  }

  std::mutex _mutex;
  int _left;
  uint64_t _sequence = 0;
};

// The design: the question is asked in two rounds, for a claim may pass from a member not asked yet
// to one that has answered.
TEST(StoreUnkept, AClaimThatPassesToAMemberAlreadyAskedKeepsTheObject) {
  Passing claim(2);
  ASSERT_NO_FATAL_FAILURE(claim.start());
  const auto unkept = claim.at.survey->unkept({claim.id});
  ASSERT_EQ(claim.passed, 2) << "the claim did not pass behind the question";
  ASSERT_TRUE(claim.claimed());
  EXPECT_TRUE(unkept.empty()) << "an object a member claims was said to be kept by nobody";
}

// And each member watches the object from its first answer to its last: a claim that came and went
// between the two is said, so that one passing ahead of every question is still found.
TEST(StoreUnkept, AClaimThatPassesAtEveryQuestionKeepsTheObject) {
  Passing claim(1000);
  ASSERT_NO_FATAL_FAILURE(claim.start());
  const auto unkept = claim.at.survey->unkept({claim.id});
  ASSERT_GE(claim.passed, 2) << "the claim did not pass behind the question";
  ASSERT_TRUE(claim.claimed());
  EXPECT_TRUE(unkept.empty()) << "an object a member claims was said to be kept by nobody";
}

}  // namespace
}  // namespace dagda::store
