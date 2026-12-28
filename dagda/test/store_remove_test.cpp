//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Step 7b: the instant delete (the maintainer, 2026-11-04 night, "Claims and space").
// From the design, not from the code: a delete is checked like a write on
// every replica; each replica releases only the claims the caller's observed
// clock dominates, removes its copy at once when no claim remains and its
// current inventory does not refer to it, and keeps it otherwise; the
// evidence names, node by node, what was removed and what kept the rest. The
// partition case: a claim written where the caller has not seen survives
// and keeps that node's copy. What a delete leaves, the collector frees once
// its claims go.

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "dagda/context.h"
#include "dagda/ledger/delete_records.h"
#include "dagda/ledger/retention.h"
#include "dagda/store/remove.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/reachability.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/contract/scope.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace dagda::store {
namespace {

using namespace std::chrono_literals;
using contract::RetentionClass;
using contract::RetentionDot;
using dannan::contract::Principal;
using dannan::contract::ScopeDecision;
using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;

constexpr auto deadline = std::chrono::milliseconds(15000);

ClusterNodeOptions options(size_t replication) {
  ClusterNodeOptions out;
  out.store.replication = replication;
  out.store.write_copies = replication;
  return out;
}

// Written on `writer`, on disk on every member of its replication set.
ObjectId write_everywhere(ClusterNode& writer, uint64_t n, size_t copies) {
  WriteOptions write;
  write.ack_level = Durability::durable;
  const auto evidence = writer.api().objects().write(test::numbered(n), write, deadline);
  EXPECT_TRUE(evidence.met);
  EXPECT_EQ(evidence.acknowledged(), copies);
  return evidence.id;
}

// A claim by `dot`'s writer on every node holding the object (up to the
// store's write_copies).
void claim(ClusterNode& on, const ObjectId& id, RetentionDot dot) {
  const auto evidence = on.api().claims().retain(RetentionClass::data, {id}, dot, {}, deadline);
  EXPECT_TRUE(evidence.finished) << evidence.why;
  EXPECT_TRUE(evidence.unheld.empty());
}

// A directory that refuses one prefix and grants the rest, at generation 42.
class OnePrefixRefused final : public dannan::contract::ScopeSource {
 public:
  explicit OnePrefixRefused(std::string refused) : _refused(std::move(refused)) {}
  ScopeDecision may_write(const Principal& principal, std::string_view prefix) const override {
    if (prefix.starts_with(_refused)) return {false, 42, "no grant for " + principal.id + " under " + std::string(prefix)};
    return {true, 42, {}};
  }

 private:
  const std::string _refused;
};

// What an owner whose state refers to nothing, at a head whose release
// clock is `clock`, tells the collector.
void refer_to_nothing(test::TestProvider& provider, contract::RetentionClock clock) {
  provider.answer.complete = true;
  contract::Hash256 head{};
  head.bytes[0] = 1;
  provider.head = head;
  contract::Reachability release;
  release.clock = std::move(clock);
  release.complete = true;
  provider.heads[head] = release;
}

// Owners registered for a case's length, each with its inventory published, as an
// owner's node runs: a node with an owner and none published keeps every copy (the case below),
// and one whose owner has gone goes by its claims alone. So a case about an owner's word keeps
// one registered. Declared before the cluster, so they outlive its nodes.
class Owners {
 public:
  test::TestProvider& publish(ClusterNode& node, std::vector<ObjectId> referenced = {}) {
    auto& provider = *_providers.emplace_back(std::make_unique<test::TestProvider>());
    provider.answer.complete = true;
    provider.answer.data = std::move(referenced);
    node.dagda_node().register_reachability(domain::domain_v1, provider);
    EXPECT_TRUE(node.dagda_node().publish_inventory());
    return provider;
  }

 private:
  std::vector<std::unique_ptr<test::TestProvider>> _providers;
};

// On three nodes, a delete whose clock covers every claim on the object
// releases them all and removes every copy at once, in this call.
TEST(StoreRemove, ADeleteCoveringEveryClaimRemovesEveryCopyAtOnce) {
  Owners owners;
  Cluster cluster;
  auto& a = cluster.add("a", options(3));
  auto& b = cluster.add("b", options(3));
  auto& c = cluster.add("c", options(3));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  for (auto* node : {&a, &b, &c}) owners.publish(*node);
  const auto id = write_everywhere(a, 1, 3);
  const RetentionDot by_a{a.id(), 1}, by_b{b.id(), 1};
  claim(a, id, by_a);
  claim(b, id, by_b);
  for (auto* node : {&a, &b, &c}) ASSERT_TRUE(node->claims().retained(RetentionClass::data, id)) << node->name();

  const auto evidence = a.api().objects().remove({id}, {{a.id(), 1}, {b.id(), 1}}, {}, deadline);
  EXPECT_TRUE(evidence.finished) << evidence.why;
  EXPECT_EQ(evidence.sought, std::vector<ObjectId>{id});
  ASSERT_EQ(evidence.nodes.size(), 3u);
  EXPECT_EQ(evidence.nodes.front().node, a.id()) << "the local replica answers first";
  for (auto* node : {&a, &b, &c}) {
    EXPECT_EQ(evidence.state(node->id(), id), RemoveState::removed) << node->name() << " " << evidence.on(node->id())->why;
    EXPECT_FALSE(node->data().has(id)) << node->name();
    EXPECT_FALSE(node->claims().retained(RetentionClass::data, id)) << node->name();
  }
  EXPECT_EQ(evidence.removed(), 3u);
  EXPECT_EQ(a.calls_of(message::remove_objects), 0u) << "the local replica is not called over the network";
  EXPECT_EQ(b.calls_of(message::remove_objects), 1u);
  EXPECT_EQ(c.calls_of(message::remove_objects), 1u);
}

// The partition case: b holds a claim from a writer whose write a's clock
// has not seen. a's delete releases what it observed everywhere, removes a's
// copy, and keeps b's, naming the claim that kept it; the released claim,
// arriving late on b, is refused (observed-remove).
TEST(StoreRemove, AClaimTheCallersClockHasNotSeenKeepsThatNodesCopyAndIsNamed) {
  Owners owners;
  Cluster cluster;
  auto& a = cluster.add("a", options(2));
  auto& b = cluster.add("b", options(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  for (auto* node : {&a, &b}) owners.publish(*node);
  const auto id = write_everywhere(a, 2, 2);
  claim(a, id, {a.id(), 1});
  // Written on b while a could not see it.
  const RetentionDot unseen{b.id(), 7};
  b.claims().retain(RetentionClass::data, id, unseen);

  const auto evidence = a.api().objects().remove({id}, {{a.id(), 1}}, {}, deadline);
  EXPECT_TRUE(evidence.finished) << evidence.why;
  EXPECT_EQ(evidence.state(a.id(), id), RemoveState::removed);
  ASSERT_EQ(evidence.state(b.id(), id), RemoveState::kept_by_claim);
  const auto* kept = evidence.on(b.id())->object(id);
  ASSERT_NE(kept, nullptr);
  EXPECT_EQ(kept->claims, std::vector<RetentionDot>{unseen});
  EXPECT_EQ(evidence.removed(), 1u);
  EXPECT_FALSE(a.data().has(id));
  EXPECT_TRUE(b.data().has(id));
  // On b only the unseen claim remains, and a's released claim cannot come
  // back late.
  EXPECT_EQ(b.claims().claims(RetentionClass::data, id).adds, (std::map<contract::NodeId, uint64_t>{{b.id(), 7}}));
  b.claims().retain(RetentionClass::data, id, {a.id(), 1});
  EXPECT_EQ(b.claims().claims(RetentionClass::data, id).adds, (std::map<contract::NodeId, uint64_t>{{b.id(), 7}}));
  // Asked again with the same clock, b still keeps it, for the same claim.
  const auto again = a.api().objects().remove({id}, {{a.id(), 1}}, {}, deadline);
  EXPECT_EQ(again.state(a.id(), id), RemoveState::absent);
  EXPECT_EQ(again.state(b.id(), id), RemoveState::kept_by_claim);
  EXPECT_TRUE(b.data().has(id));
}

// What a delete left, the collector frees once its claims go: b's collector
// releases the unseen claim against an owner's head that has observed it,
// and, after b's grace on b's own clock, the copy goes.
TEST(StoreRemove, TheCollectorFreesWhatTheDeleteLeftOnceItsClaimsGo) {
  test::TestProvider provider;
  test::TestPorts ports;
  dannan::test::SteppedWall wall(ports.wall().unix_ms());
  Cluster cluster;
  auto a_options = options(2);
  auto b_options = options(2);
  b_options.wall = &wall;
  b_options.garbage_grace = 2h;
  auto& a = cluster.add("a", a_options);
  auto& b = cluster.add("b", b_options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto id = write_everywhere(a, 3, 2);
  claim(a, id, {a.id(), 1});
  b.claims().retain(RetentionClass::data, id, {b.id(), 1});
  ASSERT_EQ(a.api().objects().remove({id}, {{a.id(), 1}}, {}, deadline).state(b.id(), id), RemoveState::kept_by_claim);

  // The owner's head has now seen b's claim write and refers to nothing.
  refer_to_nothing(provider, {{a.id(), 1}, {b.id(), 1}});
  b.dagda_node().register_reachability(domain::domain_v1, provider);
  const auto first = b.run_maintenance_once();
  ASSERT_TRUE(first.gc) << first.gc_skipped;
  EXPECT_TRUE(first.gc->rebuilt_inventory);
  const auto second = b.run_maintenance_once();
  ASSERT_TRUE(second.gc && second.gc->data);
  EXPECT_TRUE(second.gc->data->permitted) << second.gc->data->reason;
  EXPECT_EQ(second.gc->released_data, 1u);
  EXPECT_FALSE(b.claims().retained(RetentionClass::data, id));
  // First seen unreferenced and unclaimed now: kept for b's grace.
  EXPECT_TRUE(b.data().has(id));
  wall.advance(1h);
  (void)b.run_maintenance_once();
  EXPECT_TRUE(b.data().has(id));
  wall.advance(61min);
  const auto freed = b.run_maintenance_once();
  ASSERT_TRUE(freed.gc);
  EXPECT_GT(freed.gc->swept_data.bytes, 0u);
  EXPECT_FALSE(b.data().has(id));
  b.dagda_node().unregister_reachability(domain::domain_v1);
}

// An object the node's current inventory refers to is kept there, and said
// to be; a node whose inventory refers to nothing removes its copy.
TEST(StoreRemove, AnObjectTheInventoryRefersToIsKept) {
  Owners owners;
  Cluster cluster;
  auto& a = cluster.add("a", options(2));
  auto& b = cluster.add("b", options(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  owners.publish(a);
  const auto id = write_everywhere(a, 4, 2);
  owners.publish(b, {id});

  const auto evidence = a.api().objects().remove({id}, {}, {}, deadline);
  EXPECT_TRUE(evidence.finished) << evidence.why;
  EXPECT_EQ(evidence.state(a.id(), id), RemoveState::removed);
  EXPECT_EQ(evidence.state(b.id(), id), RemoveState::kept_referenced);
  EXPECT_FALSE(a.data().has(id));
  EXPECT_TRUE(b.data().has(id));
}

// An inventory behind the owner's state is never used destructively
// (contract/reachability.h): with the state moved on since the last pass, the
// delete keeps the copy; after a pass it follows the inventory then published.
TEST(StoreRemove, AnInventoryBehindTheOwnersStateKeepsTheCopy) {
  test::TestProvider provider;
  Cluster cluster;
  auto& a = cluster.add("a", options(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  provider.answer.complete = true;
  a.dagda_node().register_reachability(domain::domain_v1, provider);
  const auto first = a.run_maintenance_once();
  ASSERT_TRUE(first.gc) << first.gc_skipped;
  ASSERT_NE(a.ledger().inventory(), nullptr);
  ASSERT_EQ(a.ledger().inventory()->generation(), 1u);

  const auto id = write_everywhere(a, 9, 1);
  claim(a, id, {a.id(), 1});
  // The state moves on to generation 2, with no pass since.
  provider.current_generation = 2;
  provider.known = 2;
  provider.answer.data = {id};

  const auto stale = a.api().objects().remove({id}, {{a.id(), 1}}, {}, deadline);
  EXPECT_TRUE(stale.finished) << stale.why;
  EXPECT_EQ(stale.state(a.id(), id), RemoveState::kept_referenced);
  EXPECT_TRUE(a.data().has(id));

  (void)a.run_maintenance_once();
  ASSERT_EQ(a.ledger().inventory()->generation(), 2u);
  EXPECT_EQ(a.api().objects().remove({id}, {{a.id(), 1}}, {}, deadline).state(a.id(), id), RemoveState::kept_referenced);
  EXPECT_TRUE(a.data().has(id));

  provider.current_generation = 3;
  provider.known = 3;
  provider.answer.data = {};
  (void)a.run_maintenance_once();
  EXPECT_EQ(a.api().objects().remove({id}, {{a.id(), 1}}, {}, deadline).state(a.id(), id), RemoveState::removed);
  EXPECT_FALSE(a.data().has(id));
  a.dagda_node().unregister_reachability(domain::domain_v1);
}

// A currency answering by the number of times it is asked.
class ScriptedCurrency final : public InventoryCurrency {
 public:
  explicit ScriptedCurrency(std::function<std::optional<std::string>(int)> answer) : _answer(std::move(answer)) {}
  std::optional<std::string> behind(const contract::InventoryHorizon&) const override { return _answer(++asked); }
  mutable int asked = 0;

 private:
  const std::function<std::optional<std::string>(int)> _answer;
};

// The forced interleaving: the owner's state moves after the delete has decided and before the
// copy goes. Asked again with the deletion marked and the copy still there, the currency says
// so, and the copy is kept; a state that stays put lets it go.
TEST(StoreRemove, AStateThatMovesBetweenTheDecisionAndTheUnlinkKeepsTheCopy) {
  Owners owners;
  Cluster cluster;
  auto& a = cluster.add("a", options(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  owners.publish(a);
  const auto id = write_everywhere(a, 10, 1);
  claim(a, id, {a.id(), 1});

  bool there_when_asked_again = false;
  const ScriptedCurrency moves([&](int asked) -> std::optional<std::string> {
    if (asked == 1) return std::nullopt;
    there_when_asked_again = a.data().has(id);
    return "moved";
  });
  std::string why;
  const auto kept = remove_here({a.data(), a.claims(), &a.ledger(), &a.cache(), &moves}, {id}, {{a.id(), 1}}, &why);
  ASSERT_EQ(kept.size(), 1u);
  EXPECT_EQ(kept.front().state, RemoveState::kept_referenced);
  EXPECT_EQ(moves.asked, 2);
  EXPECT_TRUE(there_when_asked_again) << "asked before the unlink";
  EXPECT_EQ(why, "moved");
  EXPECT_TRUE(a.data().has(id));
  EXPECT_FALSE(a.claims().retained(RetentionClass::data, id)) << "the observed claim is released all the same";

  const ScriptedCurrency still([](int) { return std::nullopt; });
  why.clear();
  const auto removed = remove_here({a.data(), a.claims(), &a.ledger(), &a.cache(), &still}, {id}, {{a.id(), 1}}, &why);
  ASSERT_EQ(removed.size(), 1u);
  EXPECT_EQ(removed.front().state, RemoveState::removed);
  EXPECT_EQ(still.asked, 2);
  EXPECT_TRUE(why.empty());
  EXPECT_FALSE(a.data().has(id));
}

// The window after the second ask: a commit naming the object lands after the state was last
// asked and before the unlink. Every commit retains what it names first (a space's retention
// barrier, an owner's claims().retain), under the stripe the delete marked under, and a
// marked object is not present to a claim: the retain comes back unheld, so the commit is
// refused or the writer puts the object again; no claim ever stands on a copy that goes.
TEST(StoreRemove, ACommitAfterTheLastAskFindsTheCopyGoneNotClaimed) {
  Owners owners;
  Cluster cluster;
  auto& a = cluster.add("a", options(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  owners.publish(a);
  const auto id = write_everywhere(a, 11, 1);
  claim(a, id, {a.id(), 1});

  std::vector<ObjectId> unheld;
  const ScriptedCurrency commits_after([&](int asked) -> std::optional<std::string> {
    if (asked == 2) {
      const auto evidence = a.api().claims().retain(RetentionClass::data, {id}, {a.id(), 2}, {}, deadline);
      unheld = evidence.unheld;
    }
    return std::nullopt;
  });
  const auto removed = remove_here({a.data(), a.claims(), &a.ledger(), &a.cache(), &commits_after}, {id}, {{a.id(), 1}});
  ASSERT_EQ(removed.size(), 1u);
  EXPECT_EQ(removed.front().state, RemoveState::removed);
  EXPECT_EQ(commits_after.asked, 2);
  EXPECT_EQ(unheld, std::vector<ObjectId>{id}) << "the late claim found the marked copy not present";
  EXPECT_FALSE(a.data().has(id));
  EXPECT_FALSE(a.claims().retained(RetentionClass::data, id)) << "no claim stands on the copy that went";

  // The writer puts it again and its claim holds.
  EXPECT_EQ(write_everywhere(a, 11, 1), id);
  claim(a, id, {a.id(), 3});
  EXPECT_TRUE(a.data().has(id));
}

// With an owner registered, only a pass's lock may ask its state: a delete during a pass is
// refused, its copy kept and the pass named, never waited on; after the pass, the same delete
// goes through.
TEST(StoreRemove, ADeleteDuringAPassIsRefusedAndGoesThroughAfterIt) {
  test::TestProvider provider;
  Cluster cluster;
  auto& a = cluster.add("a", options(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  provider.answer.complete = true;
  a.dagda_node().register_reachability(domain::domain_v1, provider);
  ASSERT_TRUE(a.dagda_node().publish_inventory());
  const auto id = write_everywhere(a, 11, 1);
  claim(a, id, {a.id(), 1});

  // The state moves, so the next pass walks it, and the walk holds until the case lets it end.
  provider.current_generation = 2;
  provider.known = 2;
  std::promise<void> walking;
  auto walked = walking.get_future();
  std::promise<void> finish;
  const auto finished = finish.get_future().share();
  provider.walk = [&](const std::function<void()>&) {
    walking.set_value();
    (void)finished.wait_for(deadline);
  };
  std::thread pass([&] { (void)a.run_maintenance_once(); });
  const bool held = walked.wait_for(deadline) == std::future_status::ready;
  const auto during = held ? a.api().objects().remove({id}, {{a.id(), 1}}, {}, deadline) : RemoveEvidence{};
  finish.set_value();
  pass.join();
  provider.walk = nullptr;
  ASSERT_TRUE(held) << "the pass never reached the owner's walk";
  EXPECT_TRUE(during.finished) << during.why;
  EXPECT_EQ(during.state(a.id(), id), RemoveState::kept_referenced);
  ASSERT_NE(during.on(a.id()), nullptr);
  EXPECT_NE(during.on(a.id())->why.find("maintenance pass is running"), std::string::npos) << during.on(a.id())->why;
  EXPECT_TRUE(a.data().has(id));

  ASSERT_EQ(a.ledger().inventory()->generation(), 2u);
  const auto after = a.api().objects().remove({id}, {{a.id(), 1}}, {}, deadline);
  EXPECT_EQ(after.state(a.id(), id), RemoveState::removed) << after.on(a.id())->why;
  EXPECT_FALSE(a.data().has(id));
  a.dagda_node().unregister_reachability(domain::domain_v1);
}

// A holder with no owner registered and no register space open decides by its own claims
// (the maintainer, 2026-12-21: collection follows placement): a copy whose every claim the
// clock covers goes at once, one another claim is on stays, and so does one no claim ever
// named here, of which its claims say nothing.
TEST(StoreRemove, AHolderWithNoOwnerAndNoSpaceOpenDecidesByItsClaims) {
  Cluster cluster;
  auto& a = cluster.add("a", options(2));
  auto& b = cluster.add("b", options(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto released = write_everywhere(a, 20, 2);
  const auto shared = write_everywhere(a, 21, 2);
  const auto unclaimed = write_everywhere(a, 22, 2);
  claim(a, released, {a.id(), 1});
  claim(a, shared, {a.id(), 1});
  claim(b, shared, {b.id(), 1});

  const auto evidence = a.api().objects().remove({released, shared, unclaimed}, {{a.id(), 1}}, {}, deadline);
  EXPECT_TRUE(evidence.finished) << evidence.why;
  for (auto* node : {&a, &b}) {
    EXPECT_EQ(evidence.state(node->id(), released), RemoveState::removed) << node->name();
    EXPECT_EQ(evidence.state(node->id(), shared), RemoveState::kept_by_claim) << node->name();
    EXPECT_EQ(evidence.state(node->id(), unclaimed), RemoveState::kept_referenced) << node->name();
    EXPECT_FALSE(node->data().has(released)) << node->name();
    EXPECT_TRUE(node->data().has(shared)) << node->name();
    EXPECT_TRUE(node->data().has(unclaimed)) << node->name();
  }
}

// A claim that names its space, by a commit or by a put, on what this node holds.
constexpr contract::SpaceId some_space{{7}};
contract::NamedClaim by(contract::ClaimKind kind, const dannan::identity::NodeId& author) { return {some_space, kind, author, 1}; }

// The caller's clock names no space, so it ends no claim that does: one a commit or an open put made keeps
// the copy, whether an owner's inventory or the claims alone decide. Released, the copy goes.
TEST(StoreRemove, AClaimThatNamesItsSpaceKeepsTheCopy) {
  for (const bool owned : {true, false}) {
    SCOPED_TRACE(owned ? "an owner" : "no owner and no space open");
    Owners owners;
    Cluster cluster;
    auto& a = cluster.add("a", options(1));
    cluster.start_all();
    ASSERT_TRUE(cluster.converged());
    if (owned) owners.publish(a);
    const auto committed = write_everywhere(a, 26, 1), put = write_everywhere(a, 27, 1);
    claim(a, committed, {a.id(), 1});
    claim(a, put, {a.id(), 1});
    ASSERT_TRUE(a.claims()
                    .retain_named(RetentionClass::data, {{by(contract::ClaimKind::commit, a.id()), {committed}}, {by(contract::ClaimKind::put, a.id()), {put}}})
                    .empty());

    const auto evidence = a.api().objects().remove({committed, put}, {{a.id(), 1}}, {}, deadline);
    EXPECT_TRUE(evidence.finished) << evidence.why;
    for (const auto& id : {committed, put}) {
      EXPECT_EQ(evidence.state(a.id(), id), RemoveState::kept_by_claim);
      EXPECT_TRUE(a.data().has(id));
    }
    ASSERT_EQ(a.claims().release_named(RetentionClass::data, {committed, put}, {some_space, {{a.id(), 1}}, {{a.id(), 1}}}), 2u);
    const auto after = a.api().objects().remove({committed, put}, {{a.id(), 1}}, {}, deadline);
    for (const auto& id : {committed, put}) EXPECT_EQ(after.state(a.id(), id), RemoveState::removed);
  }
}

// The collection rule, test 22: the answer lists each claim that names its space as what it is, from the node
// asked and from a peer, and never among those a caller could end with a clock of its own.
TEST(StoreRemove, TheClaimsThatNameTheirSpaceAreListedAsSuch) {
  Owners owners;
  Cluster cluster;
  auto& a = cluster.add("a", options(2));
  auto& b = cluster.add("b", options(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  for (auto* node : {&a, &b}) owners.publish(*node);
  const auto id = write_everywhere(a, 29, 2);
  claim(a, id, {a.id(), 1});
  const std::vector<contract::NamedClaim> named{by(contract::ClaimKind::commit, a.id()), by(contract::ClaimKind::put, a.id())};
  for (auto* node : {&a, &b}) ASSERT_TRUE(node->claims().retain_named(RetentionClass::data, {{named[0], {id}}, {named[1], {id}}}).empty());

  const auto evidence = a.api().objects().remove({id}, {{a.id(), 1}}, {}, deadline);
  EXPECT_TRUE(evidence.finished) << evidence.why;
  for (auto* node : {&a, &b}) {
    SCOPED_TRACE(node->name());
    const auto* answer = evidence.on(node->id());
    ASSERT_TRUE(answer);
    const auto* object = answer->object(id);
    ASSERT_TRUE(object);
    EXPECT_EQ(object->state, RemoveState::kept_by_claim);
    EXPECT_TRUE(object->claims.empty()) << "a claim no caller can end is listed as one it can";
    EXPECT_EQ(object->named, named);
  }
}

// Claimed here by name alone and released since: that is a claim of this node's all the same.
TEST(StoreRemove, WithNoOwnerWhatWasClaimedOnlyByNameGoesOnceReleased) {
  Cluster cluster;
  auto& a = cluster.add("a", options(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto id = write_everywhere(a, 28, 1);
  ASSERT_TRUE(a.claims().retain_named(RetentionClass::data, {{by(contract::ClaimKind::put, a.id()), {id}}}).empty());
  ASSERT_EQ(a.claims().release_named(RetentionClass::data, {id}, {some_space, {}, {{a.id(), 1}}}), 1u);
  EXPECT_EQ(a.api().objects().remove({id}, {}, {}, deadline).state(a.id(), id), RemoveState::removed);
  EXPECT_FALSE(a.data().has(id));
}

// An inventory a gone owner left describes no state there now, so it is not read: the claims
// decide, though it names the object they release and not the one they keep.
TEST(StoreRemove, AnInventoryAGoneOwnerLeftIsNotRead) {
  test::TestProvider gone;
  Cluster cluster;
  auto& a = cluster.add("a", options(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto released = write_everywhere(a, 23, 1);
  const auto kept = write_everywhere(a, 24, 1);
  claim(a, released, {a.id(), 1});
  claim(a, kept, {a.id(), 2});
  gone.answer.complete = true;
  gone.answer.data = {released};
  a.publish_inventory(gone);
  ASSERT_NE(a.ledger().inventory(), nullptr);

  const auto evidence = a.api().objects().remove({released, kept}, {{a.id(), 1}}, {}, deadline);
  EXPECT_EQ(evidence.state(a.id(), released), RemoveState::removed);
  EXPECT_EQ(evidence.state(a.id(), kept), RemoveState::kept_by_claim);
  EXPECT_FALSE(a.data().has(released));
  EXPECT_TRUE(a.data().has(kept));
}

// Nothing to ask when the delete decided, and an owner or a space there before the unlink.
class NothingToAskAtFirst final : public InventoryCurrency {
 public:
  explicit NothingToAskAtFirst(int times) : _times(times) {}
  std::optional<std::string> behind(const contract::InventoryHorizon&) const override { return std::nullopt; }
  bool by_claims() const override { return ++asked <= _times; }
  mutable int asked = 0;

 private:
  const int _times;
};

// An owner or a register space that comes between the decision and the unlink may refer to the
// object, so the copy stays; with none come, it goes.
TEST(StoreRemove, SomethingToAskComingBeforeTheUnlinkKeepsTheCopy) {
  Cluster cluster;
  auto& a = cluster.add("a", options(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto id = write_everywhere(a, 25, 1);
  claim(a, id, {a.id(), 1});

  const NothingToAskAtFirst comes(1);
  std::string why;
  const auto kept = remove_here({a.data(), a.claims(), &a.ledger(), &a.cache(), &comes}, {id}, {{a.id(), 1}}, &why);
  ASSERT_EQ(kept.size(), 1u);
  EXPECT_EQ(kept.front().state, RemoveState::kept_referenced);
  EXPECT_EQ(comes.asked, 2);
  EXPECT_FALSE(why.empty());
  EXPECT_TRUE(a.data().has(id));

  const NothingToAskAtFirst stays(2);
  why.clear();
  const auto removed = remove_here({a.data(), a.claims(), &a.ledger(), &a.cache(), &stays}, {id}, {{a.id(), 1}}, &why);
  ASSERT_EQ(removed.size(), 1u);
  EXPECT_EQ(removed.front().state, RemoveState::removed);
  EXPECT_TRUE(why.empty()) << why;
  EXPECT_FALSE(a.data().has(id));
}

// A node with an owner registered and no inventory published keeps its copy, as one whose inventory is
// incomplete does: it cannot say its owner's state does not refer to the object
// (the maintainer, 2026-11-16; gc-and-deletion gap 9). The claims the clock dominates are
// still released there. Once it publishes an inventory referring to nothing,
// the same delete removes the copy.
TEST(StoreRemove, ANodeWithNoInventoryPublishedKeepsItsCopy) {
  test::TestProvider silent;
  Owners owners;
  Cluster cluster;
  auto& a = cluster.add("a", options(2));
  auto& b = cluster.add("b", options(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  owners.publish(b);
  a.dagda_node().register_reachability(domain::domain_v1, silent);
  ASSERT_EQ(a.ledger().inventory(), nullptr);
  const auto id = write_everywhere(a, 8, 2);
  claim(a, id, {a.id(), 1});

  const auto evidence = a.api().objects().remove({id}, {{a.id(), 1}}, {}, deadline);
  EXPECT_TRUE(evidence.finished) << evidence.why;
  EXPECT_EQ(evidence.state(a.id(), id), RemoveState::kept_referenced);
  EXPECT_EQ(evidence.state(b.id(), id), RemoveState::removed);
  EXPECT_EQ(evidence.removed(), 1u);
  EXPECT_TRUE(a.data().has(id));
  EXPECT_FALSE(b.data().has(id));
  EXPECT_FALSE(a.claims().retained(RetentionClass::data, id));

  owners.publish(a);
  const auto again = a.api().objects().remove({id}, {{a.id(), 1}}, {}, deadline);
  EXPECT_EQ(again.state(a.id(), id), RemoveState::removed);
  EXPECT_EQ(again.state(b.id(), id), RemoveState::absent);
  EXPECT_FALSE(a.data().has(id));
}

// A scope refused on every replica removes nothing anywhere and releases no
// claim; each node says why, at the generation of the scope data it read.
TEST(StoreRemove, ARefusedScopeRemovesNothing) {
  Owners owners;
  Cluster cluster;
  auto& a = cluster.add("a", options(2));
  auto& b = cluster.add("b", options(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  for (auto* node : {&a, &b}) owners.publish(*node);
  const auto id = write_everywhere(a, 5, 2);
  claim(a, id, {a.id(), 1});
  for (auto* node : {&a, &b}) node->context().identity().install_scope_source(std::make_shared<OnePrefixRefused>("private/"));

  WriteScope scope;
  scope.prefix = "private/alice";
  const auto evidence = a.api().objects().remove({id}, {{a.id(), 1}}, scope, deadline);
  EXPECT_TRUE(evidence.finished) << evidence.why;
  ASSERT_EQ(evidence.nodes.size(), 2u);
  for (auto* node : {&a, &b}) {
    const auto* answer = evidence.on(node->id());
    ASSERT_NE(answer, nullptr);
    EXPECT_EQ(evidence.state(node->id(), id), RemoveState::refused) << node->name();
    EXPECT_EQ(answer->scope_generation, 42u);
    EXPECT_NE(answer->why.find("no grant for"), std::string::npos) << answer->why;
    EXPECT_TRUE(node->data().has(id)) << node->name();
    EXPECT_TRUE(node->claims().retained(RetentionClass::data, id)) << node->name();
  }
  EXPECT_EQ(evidence.removed(), 0u);
  // Under a granted prefix the same delete lands.
  scope.prefix = "public/alice";
  const auto granted = a.api().objects().remove({id}, {{a.id(), 1}}, scope, deadline);
  EXPECT_EQ(granted.removed(), 2u);
}

// Asked again, a delete changes nothing more: every node answers that it
// holds nothing, and nothing fails.
TEST(StoreRemove, TheDeleteIsIdempotent) {
  Owners owners;
  Cluster cluster;
  auto& a = cluster.add("a", options(2));
  auto& b = cluster.add("b", options(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  for (auto* node : {&a, &b}) owners.publish(*node);
  const auto id = write_everywhere(a, 6, 2);
  const auto never = object_id(test::numbered(600));
  claim(a, id, {a.id(), 3});
  const auto first = b.api().objects().remove({id, never, id}, {{a.id(), 3}}, {}, deadline);
  EXPECT_TRUE(first.finished) << first.why;
  EXPECT_EQ(first.sought.size(), 2u);
  EXPECT_EQ(first.removed(), 2u);
  for (auto* node : {&a, &b}) EXPECT_EQ(first.state(node->id(), never), RemoveState::absent);
  const auto second = b.api().objects().remove({id, never}, {{a.id(), 3}}, {}, deadline);
  EXPECT_TRUE(second.finished) << second.why;
  EXPECT_EQ(second.removed(), 0u);
  for (auto* node : {&a, &b}) {
    EXPECT_EQ(second.state(node->id(), id), RemoveState::absent);
    EXPECT_EQ(second.state(node->id(), never), RemoveState::absent);
    EXPECT_FALSE(node->data().has(id));
  }
}

// A member of the replication set that is not present is named unreachable;
// the members present remove their copies.
TEST(StoreRemove, AMemberAwayIsNamedUnreachable) {
  Owners owners;
  Cluster cluster;
  auto& a = cluster.add("a", options(3));
  auto& b = cluster.add("b", options(3));
  auto& c = cluster.add("c", options(3));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  for (auto* node : {&a, &b, &c}) owners.publish(*node);
  const auto id = write_everywhere(a, 7, 3);
  const auto away = c.id();
  c.stop();
  ASSERT_TRUE(cluster.dead_to(a, away));

  const auto evidence = a.api().objects().remove({id}, {}, {}, deadline);
  EXPECT_TRUE(evidence.finished) << evidence.why;
  EXPECT_EQ(evidence.state(a.id(), id), RemoveState::removed);
  EXPECT_EQ(evidence.state(b.id(), id), RemoveState::removed);
  ASSERT_NE(evidence.on(away), nullptr);
  EXPECT_EQ(evidence.state(away, id), RemoveState::unreachable);
  EXPECT_EQ(evidence.on(away)->why, "not present");
}

// One node's pool and claims, and the record of what its deletes named.
struct Recorded {
  test::StoreBed bed;
  std::unique_ptr<StoragePool> pool;
  std::unique_ptr<ledger::RetentionStore> claims;
  std::unique_ptr<ledger::DeleteRecords> deletes;

  Recorded() {
    const auto state = bed.dir.path() / "state";
    const auto disk = bed.dir.path() / "disk";
    std::filesystem::create_directories(disk);
    pool = bed.pool(state, {{disk, 64 * 1024 * 1024}});
    EXPECT_TRUE(test::wait_until([&] { return pool->online_backends() == 1; }));
    claims = std::make_unique<ledger::RetentionStore>(state, bed.key, test::quiet_logger(), bed.ports.files());
    deletes = std::make_unique<ledger::DeleteRecords>(state / "retention" / "ledger-deleted", bed.node_local, test::quiet_logger(), bed.ports.files());
  }
  ObjectId put(uint8_t salt) {
    const auto bytes = test::pattern(4096, salt);
    const auto id = object_id(bytes);
    EXPECT_TRUE(pool->put(id, bytes));
    return id;
  }
  RemoveReplica replica() { return {*pool, *claims, nullptr, nullptr, nullptr, {deletes.get(), &bed.wall}}; }
};

// The late claimer: a claim the delete had seen may reach this node after it, whether or not the object had come
// here by then, so the delete is recorded for every object it names.
TEST(StoreRemove, ADeleteIsRecordedForEachObjectItNamesHeldHereOrNot) {
  Recorded node;
  const auto author = contract::NodeId::random();
  const auto held = node.put(1);
  node.claims->retain(RetentionClass::data, held, {author, 3});
  const auto absent = object_id(test::pattern(4096, 2));

  const auto answer = remove_here(node.replica(), {held, absent}, {{author, 3}});
  ASSERT_EQ(answer.size(), 2u);
  for (const auto& id : {held, absent}) {
    EXPECT_TRUE(node.deletes->covers(id, {author, 3}));
    EXPECT_FALSE(node.deletes->covers(id, {author, 4})) << "a later claim is still owed";
  }
  EXPECT_FALSE(node.claims->retained(RetentionClass::data, held));
}

// Without its record a claim made again would bring the object back, so a delete that cannot be recorded does nothing.
TEST(StoreRemove, ADeleteThatCannotBeRecordedReleasesNothing) {
  Recorded node;
  const auto author = contract::NodeId::random();
  const auto held = node.put(1);
  node.claims->retain(RetentionClass::data, held, {author, 3});
  contract::RetentionClock observed{{author, 3}};
  while (observed.size() <= ledger::DeleteRecords::clock_authors_max) observed.emplace(contract::NodeId::random(), 1);

  EXPECT_THROW((void)remove_here(node.replica(), {held}, observed), std::length_error);
  EXPECT_TRUE(node.claims->retained(RetentionClass::data, held));
  EXPECT_TRUE(node.pool->has(held));
  EXPECT_EQ(node.deletes->size(), 0u);
}

}  // namespace
}  // namespace dagda::store
