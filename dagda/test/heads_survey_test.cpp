//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Every survey of the peers' heads is bounded (the maintainer's decision, 2026-12-02): a peer
// that takes the ask and never answers, as one cut off by a split does, costs a survey
// ExchangeOptions::survey_call at most, for every caller of it: a converged read, maintenance
// under the space's mutation lock, and a lease acquire's reads. Each case holds one peer's
// answer to get_heads at a gate that never opens while it runs.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <exception>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "dagda/context.h"
#include "dagda/heads/exchange.h"
#include "dagda/lease/keeper.h"
#include "dagda/node.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/heads_space.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/test/fixtures/gate.h"

namespace dagda {
namespace {

using namespace std::chrono_literals;
using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;
using test::make_group;
using test::neutral_mutation;
using test::NeutralEditing;
using test::wait_until;

const std::string space_name = "test/survey";

// What the contract gives a caller: no survey may hold one past it.
constexpr auto contract_deadline = 10s;

const heads::message::Numbers& numbers() {
  static const heads::ExchangeOptions options;
  return options.numbers;
}

heads::SpaceId space_of(ClusterNode& node) { return node.api().heads().id_of(space_name); }

heads::Space& space_on(ClusterNode& node) { return *node.dagda_node().spaces()->find(space_of(node)); }

heads::Exchange& exchange_on(ClusterNode& node) { return *node.dagda_node().spaces()->exchange(space_of(node)); }

ClusterNodeOptions founder() {
  ClusterNodeOptions out;
  out.spaces = {test::founded_spec(space_name)};
  out.exchange.write_copies = 1;
  return out;
}

// Its surveys wait far past what the contract allows: whatever it does in time waited for no silent peer, and
// a fetch held at a gate is not given up.
ClusterNodeOptions patient(ClusterNodeOptions out = {}) {
  out.exchange.survey_call = 60s;
  return out;
}

ClusterNodeOptions joiner() {
  auto out = founder();
  out.exchange.joiner = true;
  return out;
}

void write_key(ClusterNode& node, const std::string& key) {
  (void)space_on(node).mutate_delta(neutral_mutation([&](NeutralEditing& editing) { editing.delta.upsert_keys[key] = make_group(1); }));
}

bool holds_head_of(ClusterNode& node, ClusterNode& peer) { return space_on(node).replica().committed().hash == space_on(peer).replica().committed().hash; }

bool catches_up(ClusterNode& node, ClusterNode& peer) {
  return wait_until(
      [&] {
        try {
          (void)space_on(node).converged();
        } catch (const std::exception&) {
        }
        return holds_head_of(node, peer);
      },
      20s);
}

// `node` takes every ask for its heads and never answers it while the gate is shut.
void never_answers_its_heads(ClusterNode& node, dannan::test::Gate& gate) {
  node.interpose(
      [&gate](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
        if (type == numbers().get_heads) gate.enter_and_wait();
        return std::nullopt;
      });
}

// `node` gives no history entry while the gate is shut.
void holds_its_history(ClusterNode& node, dannan::test::Gate& gate) {
  node.interpose(
      [&gate](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
        if (type == numbers().get_history_entry) gate.enter_and_wait();
        return std::nullopt;
      });
}

// Every one of `nodes` holds the lease space.
bool hold_the_lease_space(const std::vector<ClusterNode*>& nodes) {
  for (auto* node : nodes) (void)node->api().leases().read("test", "work");
  return wait_until([&] {
    for (auto* node : nodes)
      if (!node->api().heads().current(node->api().heads().id_of("lease")).view) return false;
    return true;
  });
}

// A, b and c hold the space at one head.
struct Three {
  explicit Three(const ClusterNodeOptions& first = founder()) : a(cluster.add("a", first)) {}

  Cluster cluster;
  ClusterNode& a;
  ClusterNode& b = cluster.add("b", joiner());
  ClusterNode& c = cluster.add("c", joiner());

  bool start() {
    cluster.start_all();
    if (!cluster.converged()) return false;
    write_key(a, "first");
    return catches_up(b, a) && catches_up(c, a);
  }
};

TEST(HeadsSurvey, AConvergedReadIsNotHeldByAPeerThatNeverAnswers) {
  // Outlives the cluster: a held ask may still be leaving the gate after it opens.
  dannan::test::Gate gate;
  Three three;
  ASSERT_TRUE(three.start());

  dannan::test::GateOpener opener(gate);
  never_answers_its_heads(three.c, gate);
  const auto started = std::chrono::steady_clock::now();
  const auto view = space_on(three.a).converged();
  EXPECT_LT(std::chrono::steady_clock::now() - started, contract_deadline);
  EXPECT_EQ(view.hash, space_on(three.a).replica().committed().hash);
  EXPECT_GE(gate.entered(), 1u) << "c was never asked";
}

// The finding (2026-12-02): maintenance surveys under the space's mutation lock, so a commit
// waited on the survey of a cut peer, and the node's stop on the maintenance thread.
TEST(HeadsSurvey, MaintenanceSurveyingAPeerThatNeverAnswersHoldsNoCommitPastTheBound) {
  dannan::test::Gate gate;
  Three three;
  ASSERT_TRUE(three.start());

  dannan::test::GateOpener opener(gate);
  never_answers_its_heads(three.c, gate);
  const auto entered = gate.entered();
  std::exception_ptr failed;
  std::thread maintenance([&] {
    try {
      exchange_on(three.a).repair_once();
    } catch (const std::exception&) {
      failed = std::current_exception();
    }
  });
  // Maintenance is now inside its survey, holding the mutation lock.
  ASSERT_TRUE(gate.wait_for_entries(entered + 1, 10s));

  const auto started = std::chrono::steady_clock::now();
  EXPECT_NO_THROW(write_key(three.a, "during"));
  EXPECT_LT(std::chrono::steady_clock::now() - started, contract_deadline);
  maintenance.join();

  const auto stopping = std::chrono::steady_clock::now();
  three.a.stop();
  EXPECT_LT(std::chrono::steady_clock::now() - stopping, contract_deadline);
}

// `node` fails every message of `types`.
void refuses(ClusterNode& node, std::set<dannan::net::MessageType> types) {
  node.interpose([types = std::move(types)](dannan::net::MessageType type, const dannan::membership::NodeRecord&,
                                            const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
    if (types.contains(type)) return dannan::net::Handled::failed(503, "refused", "refused by the test");
    return std::nullopt;
  });
}

// A read by majority says how many of the active nodes it was compared with, this one included: those that
// answered with their heads, each in the history of the head read.
TEST(HeadsSurvey, AReadByMajorityCountsTheNodesThatAnsweredWithTheirHeads) {
  Three three;
  ASSERT_TRUE(three.start());

  // It answers at a majority, so the third node counts only when it was as quick.
  const auto all = space_on(three.a).converged_by_majority();
  EXPECT_EQ(all.active, 3u);
  EXPECT_TRUE(all.by_majority());
  EXPECT_TRUE(all.left_out.empty());
  EXPECT_EQ(all.view.hash, space_on(three.a).replica().committed().hash);

  refuses(three.c, {numbers().get_heads});
  const auto without_c = space_on(three.a).converged_by_majority();
  EXPECT_EQ(without_c.compared, 2u);
  EXPECT_EQ(without_c.active, 3u);
  EXPECT_TRUE(without_c.by_majority());

  refuses(three.b, {numbers().get_heads});
  const auto alone = space_on(three.a).converged_by_majority();
  EXPECT_EQ(alone.compared, 1u);
  EXPECT_EQ(alone.active, 3u);
  EXPECT_FALSE(alone.by_majority());
  ASSERT_EQ(alone.left_out.size(), 2u) << "each node that does not count is named";
  for (const auto& node : alone.left_out) EXPECT_NE(node.why.find("refused: 503"), std::string::npos) << node.host << ": " << node.why;
  EXPECT_EQ(alone.view.hash, space_on(three.a).replica().committed().hash) << "short of a majority it is still this node's view";
}

// A peer that answers with a head this node cannot have is not one the read was compared with: what it has
// confirmed is not in the view. Once the head can be had, the view holds it and the peer counts.
TEST(HeadsSurvey, AReadByMajorityDoesNotCountAPeerWhoseHeadCannotBeHad) {
  Three three;
  ASSERT_TRUE(three.start());
  const std::set<dannan::net::MessageType> pushes{numbers().put_history_entry, numbers().put_commit, numbers().accept_commit};
  refuses(three.a, pushes);
  refuses(three.c, pushes);
  refuses(three.b, {numbers().get_history_entry, numbers().has_history_entry, numbers().get_history_record});
  write_key(three.b, "kept from the others");
  const auto ahead = space_on(three.b).replica().committed();

  const auto read = space_on(three.a).converged_by_majority();
  EXPECT_EQ(read.active, 3u);
  EXPECT_EQ(read.compared, 2u) << "b was counted, and its head is not in the view";
  EXPECT_FALSE(space_on(three.a).replica().history_is_ancestor(ahead.hash, read.view.hash));

  auto silent = pushes;
  silent.insert(numbers().get_heads);
  refuses(three.c, silent);
  const auto short_of_one = space_on(three.a).converged_by_majority();
  EXPECT_FALSE(short_of_one.by_majority());
  ASSERT_EQ(short_of_one.left_out.size(), 2u);
  EXPECT_TRUE(std::any_of(short_of_one.left_out.begin(), short_of_one.left_out.end(),
                          [](const heads::NodeNotCompared& node) { return node.why == "its head could not be had here"; }));

  three.b.interpose({});
  const auto whole = space_on(three.a).converged_by_majority();
  EXPECT_EQ(whole.compared, 2u) << "b counts once its head can be had";
  EXPECT_TRUE(space_on(three.a).replica().history_is_ancestor(ahead.hash, whole.view.hash));
}

// A peer that has not opened the space may have confirmed a commit before it restarted: that it is not open is no answer.
TEST(HeadsSurvey, AReadByMajorityDoesNotCountAPeerThatHasNotOpenedTheSpace) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  (void)cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  write_key(a, "first");
  const auto read = space_on(a).converged_by_majority();
  EXPECT_EQ(read.active, 2u);
  EXPECT_EQ(read.compared, 1u);
  EXPECT_FALSE(read.by_majority());
}

// The far node of three costs a read by majority nothing: with survey_call far past what the contract allows,
// the read returns while the third node still holds its answer, and nothing is held against that node.
TEST(HeadsSurvey, AReadByMajorityGoesOnWithoutTheNodeItDoesNotNeed) {
  dannan::test::Gate gate;
  Three three(patient(founder()));
  ASSERT_TRUE(three.start());

  dannan::test::GateOpener opener(gate);
  never_answers_its_heads(three.c, gate);
  const auto started = std::chrono::steady_clock::now();
  const auto read = space_on(three.a).converged_by_majority();
  EXPECT_LT(std::chrono::steady_clock::now() - started, contract_deadline);
  EXPECT_EQ(read.compared, 2u);
  EXPECT_TRUE(read.by_majority());
  EXPECT_TRUE(read.left_out.empty()) << "c was not waited for, which is not a fault of c's";
  EXPECT_FALSE(exchange_on(three.a).stalled(three.c.id()));
}

// A peer's head moves while it is read: it answered with one head, and commits another before that one is
// fetched. The head it answered with is in the view, so it counts.
TEST(HeadsSurvey, APeerThatCommitsWhileItsHeadIsReadStillCounts) {
  dannan::test::Gate gate;
  Three three(patient(founder()));
  ASSERT_TRUE(three.start());
  const std::set<dannan::net::MessageType> pushes{numbers().put_history_entry, numbers().put_commit, numbers().accept_commit};
  refuses(three.a, pushes);
  auto silent = pushes;
  silent.insert(numbers().get_heads);
  refuses(three.c, silent);
  write_key(three.b, "before the read");
  const auto answered = space_on(three.b).replica().committed();

  dannan::test::GateOpener opener(gate);
  holds_its_history(three.b, gate);
  heads::ComparedView read;
  std::exception_ptr failed;
  std::thread reading([&] {
    try {
      read = space_on(three.a).converged_by_majority();
    } catch (const std::exception&) {
      failed = std::current_exception();
    }
  });
  // B has answered with its head, and is now asked for that head's history.
  const bool asked = gate.wait_for_entries(1, 10s);
  if (asked) write_key(three.b, "between the answer and the fetch");
  gate.open();
  reading.join();
  ASSERT_TRUE(asked);
  ASSERT_FALSE(failed);
  EXPECT_EQ(read.compared, 2u);
  EXPECT_TRUE(read.by_majority());
  EXPECT_TRUE(space_on(three.a).replica().history_is_ancestor(answered.hash, read.view.hash));
}

TEST(HeadsSurvey, ALeaseAcquireIsNotHeldByAPeerThatNeverAnswers) {
  dannan::test::Gate gate;
  Cluster cluster;
  auto& a = cluster.add("a", patient());
  auto& b = cluster.add("b");
  auto& c = cluster.add("c");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  // Every node holds the lease space before c stops answering.
  ASSERT_TRUE(hold_the_lease_space({&a, &b, &c}));

  dannan::test::GateOpener opener(gate);
  never_answers_its_heads(c, gate);
  const auto started = std::chrono::steady_clock::now();
  const auto taken = a.api().leases().acquire("test", "work", contract_deadline);
  EXPECT_LT(std::chrono::steady_clock::now() - started, contract_deadline);
  EXPECT_EQ(taken.outcome, lease::Acquisition::Outcome::taken) << lease::outcome_name(taken.outcome) << ": " << taken.why;
}

// The lease space is busy: between b's answer and a's fetch of its head, b takes another lease. A's acquire
// succeeds at its first try, and both leases stand.
TEST(HeadsSurvey, ALeaseAcquireSucceedsWhileAnotherLeaseIsTakenInBetween) {
  dannan::test::Gate gate;
  Cluster cluster;
  auto& a = cluster.add("a", patient());
  auto& b = cluster.add("b");
  auto& c = cluster.add("c");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  ASSERT_TRUE(hold_the_lease_space({&a, &b, &c}));

  // A hears of b's commits from its own read alone, and needs b for its majority.
  refuses(a, {numbers().put_history_entry, numbers().put_commit, numbers().accept_commit});
  refuses(c, {numbers().get_heads});
  const auto earlier = b.api().leases().acquire("test", "earlier", contract_deadline);
  ASSERT_EQ(earlier.outcome, lease::Acquisition::Outcome::taken) << earlier.why;

  dannan::test::GateOpener opener(gate);
  holds_its_history(b, gate);
  lease::Acquisition taken;
  std::thread acquiring([&] { taken = a.api().leases().acquire("test", "work", 30s); });
  const bool asked = gate.wait_for_entries(1, 10s);
  lease::Acquisition between;
  if (asked) between = b.api().leases().acquire("test", "between", contract_deadline);
  gate.open();
  acquiring.join();
  ASSERT_TRUE(asked) << "a never fetched b's head";
  ASSERT_EQ(between.outcome, lease::Acquisition::Outcome::taken) << between.why;
  EXPECT_EQ(taken.outcome, lease::Acquisition::Outcome::taken) << lease::outcome_name(taken.outcome) << ": " << taken.why;

  a.interpose({});
  c.interpose({});
  for (auto* node : {&a, &b}) {
    EXPECT_TRUE(wait_until([&] { return node->api().leases().read("test", "between") == between.lease; }, 20s));
    EXPECT_TRUE(wait_until([&] { return node->api().leases().read("test", "work") == taken.lease; }, 20s));
  }
}

}  // namespace
}  // namespace dagda
