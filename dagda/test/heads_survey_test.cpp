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
#include <future>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "dagda/context.h"
#include "dagda/heads/exchange.h"
#include "dagda/lease/head_records.h"
#include "dagda/lease/keeper.h"
#include "dagda/node.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/heads_space.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/test/fixtures/gate.h"
#include "dannan/test/fixtures/stepped_time.h"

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

// A read by majority given the contract's deadline. These nodes keep the system's clock.
heads::ComparedView by_majority(ClusterNode& node) { return space_on(node).converged_by_majority(dannan::contract::Clock::now() + contract_deadline); }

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
  const auto all = by_majority(three.a);
  EXPECT_EQ(all.active, 3u);
  EXPECT_TRUE(all.by_majority());
  EXPECT_TRUE(all.left_out.empty());
  EXPECT_EQ(all.view.hash, space_on(three.a).replica().committed().hash);

  refuses(three.c, {numbers().get_heads});
  const auto without_c = by_majority(three.a);
  EXPECT_EQ(without_c.compared, 2u);
  EXPECT_EQ(without_c.active, 3u);
  EXPECT_TRUE(without_c.by_majority());

  refuses(three.b, {numbers().get_heads});
  const auto alone = by_majority(three.a);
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

  const auto read = by_majority(three.a);
  EXPECT_EQ(read.active, 3u);
  EXPECT_EQ(read.compared, 2u) << "b was counted, and its head is not in the view";
  EXPECT_FALSE(space_on(three.a).replica().history_is_ancestor(ahead.hash, read.view.hash));

  auto silent = pushes;
  silent.insert(numbers().get_heads);
  refuses(three.c, silent);
  const auto short_of_one = by_majority(three.a);
  EXPECT_FALSE(short_of_one.by_majority());
  ASSERT_EQ(short_of_one.left_out.size(), 2u);
  EXPECT_TRUE(std::any_of(short_of_one.left_out.begin(), short_of_one.left_out.end(),
                          [](const heads::NodeNotCompared& node) { return node.why == "its head could not be had here"; }));

  three.b.interpose({});
  const auto whole = by_majority(three.a);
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
  const auto read = by_majority(a);
  EXPECT_EQ(read.active, 2u);
  EXPECT_EQ(read.compared, 1u);
  EXPECT_FALSE(read.by_majority());
}

// A member that has not opened the space is no holder of it: nothing is owed to it, so a round that
// reached every holder is complete, and what waits on converged heads (the tombstone marks, repair's
// inventory) goes on.
TEST(HeadsSurvey, AMemberThatHasNotOpenedTheSpaceDoesNotHoldConvergenceBack) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& b = cluster.add("b", joiner());
  auto& without = cluster.add("c");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  write_key(a, "first");
  ASSERT_TRUE(catches_up(b, a));
  ASSERT_FALSE(without.dagda_node().spaces() && without.dagda_node().spaces()->find(space_of(a))) << "the case's premise";

  const auto turn = exchange_on(a).repair_turn({}, true);
  EXPECT_TRUE(turn.ran);
  EXPECT_FALSE(turn.failed) << turn.why;
  EXPECT_FALSE(turn.dirty) << "demand stands for ever on a node that was never to hold the head";
}

// A holder that refuses the head for any other reason, or says nothing, still holds the round back.
TEST(HeadsSurvey, AHolderThatRefusesTheHeadStillHoldsConvergenceBack) {
  Three three;
  ASSERT_TRUE(three.start());
  refuses(three.c, {numbers().put_history_entry, numbers().put_commit, numbers().accept_commit, numbers().has_history_entry});
  const auto turn = exchange_on(three.a).repair_turn({}, true);
  EXPECT_TRUE(turn.failed);
  EXPECT_TRUE(turn.dirty);
}

// Once that member opens the space it is a holder: demand stands again at the others, and a round is
// complete with the head on it.
TEST(HeadsSurvey, AMemberThatOpensTheSpaceLaterIsOfferedItsHead) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto open = [](ClusterNode& node) { return node.api().registers().open("test/later", Context::Registers::defaults(), contract_deadline); };
  const auto opened = open(a);
  ASSERT_TRUE(opened.opened) << opened.why;
  const auto put = a.api().registers().commit(opened.space, {heads::RegisterOp::put("k", store::Bytes{1})}, contract_deadline);
  ASSERT_TRUE(put.mutation.finished) << put.mutation.why;
  auto& exchange = *a.dagda_node().spaces()->exchange(opened.space);
  ASSERT_TRUE(wait_until([&] { return !exchange.repair_turn({}, true).dirty; }, 20s)) << "the round never completed without b";

  ASSERT_TRUE(open(b).opened);
  // B asks for nothing here: it is a's round that offers it the head.
  ASSERT_TRUE(wait_until([&] { return exchange.repair_turn({}, true).ran; }, 20s)) << "b opened the space and a never offered it the head";
  const auto head = [&](ClusterNode& node) { return node.dagda_node().spaces()->find(opened.space)->replica().committed().hash; };
  EXPECT_TRUE(wait_until([&] { return !exchange.repair_turn({}, true).dirty && head(b) == head(a); }, 20s));
}

// A space opened and never written is founded among the nodes that hold it. The lowest id of the
// cluster, on a node that never opens the space, is no founder: waited for, it keeps the space
// unconverged for ever.
TEST(HeadsSurvey, AVirginSpaceIsNotLeftWaitingForANodeWithoutIt) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto& holder = a.id() < b.id() ? b : a;
  const auto opened = holder.api().registers().open("test/virgin", Context::Registers::defaults(), contract_deadline);
  ASSERT_TRUE(opened.opened) << opened.why;
  auto& exchange = *holder.dagda_node().spaces()->exchange(opened.space);
  EXPECT_TRUE(wait_until([&] { return !exchange.repair_turn({}, true).dirty; }, 20s)) << "the holder waits for a founder that has no such space";
}

// With the space open on both, whichever founds it, one head stands and neither waits on.
TEST(HeadsSurvey, AVirginSpaceOpenOnEveryNodeSettlesOnOneHead) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto open = [](ClusterNode& node) { return node.api().registers().open("test/virgin", Context::Registers::defaults(), contract_deadline); };
  const auto at_a = open(a);
  ASSERT_TRUE(at_a.opened) << at_a.why;
  ASSERT_TRUE(open(b).opened);
  const auto turn = [&](ClusterNode& node) { return node.dagda_node().spaces()->exchange(at_a.space)->repair_turn({}, true); };
  const auto head = [&](ClusterNode& node) { return node.dagda_node().spaces()->find(at_a.space)->replica().committed().hash; };
  EXPECT_TRUE(wait_until([&] { return !turn(a).dirty && !turn(b).dirty && head(a) == head(b); }, 20s));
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
  const auto read = by_majority(three.a);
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
      read = by_majority(three.a);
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

// The lease space where a cannot read past b and c: b holds a lease a never saw, whose history it
// gives a nothing while `history` is shut, and c takes a's asks for its heads and answers none
// while `heads` is shut. A's clock is `time`, which ends a's calls only as the test moves it, and
// nothing marks a peer dead while it stands still. A's survey_call is `survey`, and given `second`
// it holds a second space of its own, the survey space.
struct HeldLeaseSpace {
  explicit HeldLeaseSpace(dannan::test::SteppedTime& time, std::chrono::milliseconds survey = patient().exchange.survey_call, bool second = false)
      : a(cluster.add("a", stepped(time, survey, second))) {}

  static ClusterNodeOptions stepped(dannan::test::SteppedTime& time, std::chrono::milliseconds survey, bool second) {
    auto out = patient(second ? founder() : ClusterNodeOptions{});
    out.exchange.survey_call = survey;
    out.time = &time;
    return out;
  }

  // A's converged read of `space`, run as a host's is, on its spaces worker.
  std::future<HeadReadEvidence> read(const heads::SpaceId& space) {
    return std::async(std::launch::async, [this, space] { return a.api().heads().read(space, HeadRead::converged, contract_deadline); });
  }

  // A holds "work" first when `holding`. Empty, or the step that failed.
  std::string start(bool holding) {
    std::string step = "start";
    try {
      return start_steps(holding, step) ? std::string() : step;
    } catch (const std::exception& error) {
      return step + ": " + error.what();
    }
  }

  bool start_steps(bool holding, std::string& step) {
    cluster.start_all();
    step = "converged";
    if (!cluster.converged()) return false;
    step = "the lease space";
    if (!hold_the_lease_space({&a, &b, &c})) return false;
    if (holding) {
      step = "a's acquire";
      work = a.api().leases().acquire("test", "work", contract_deadline).lease;
      if (!work) return false;
    }
    step = "b's acquire";
    // B and c each send a notice of b's commit, and one that comes late makes a's view stale in the
    // middle of a case. A takes neither off the wire: it is told once, here, before any read.
    refuses(a, {numbers().put_history_entry, numbers().put_commit, numbers().accept_commit, numbers().notice});
    const auto from_a = a.id();
    b.interpose([this, from_a](dannan::net::MessageType type, const dannan::membership::NodeRecord& from,
                               const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
      if (type == numbers().get_history_entry && from.id == from_a) history.enter_and_wait();
      return std::nullopt;
    });
    if (b.api().leases().acquire("test", "other", contract_deadline).outcome != lease::Acquisition::Outcome::taken) return false;
    c.interpose([this, from_a](dannan::net::MessageType type, const dannan::membership::NodeRecord& from,
                               const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
      if (type != numbers().get_heads || from.id != from_a) return std::nullopt;
      // A held ask keeps one of c's two control workers until the gate opens, which no handler of
      // Dagda's does; c holds one and refuses the rest at once, so its other worker answers.
      ++asks;
      if (heads.entered() >= 1) return dannan::net::Handled::failed(503, "held_back", "c holds an ask already");
      heads.enter_and_wait();
      return std::nullopt;
    });
    hear_of_b();
    return true;
  }

  // A hears that b's heads moved, as by the notice b sends.
  void hear_of_b() {
    const auto lease_space = a.api().heads().id_of("lease");
    const auto generation = b.dagda_node().spaces()->find(b.api().heads().id_of("lease"))->replica().committed_generation();
    a.dagda_node().spaces()->exchange(lease_space)->note_notice(b.id(), generation);
  }

  // Outlive the cluster: a held ask may still be leaving a gate after it opens.
  dannan::test::Gate history;
  dannan::test::Gate heads;
  std::atomic<int> asks{0};  // a's asks of c for heads, held or refused
  Cluster cluster{std::chrono::hours(24)};
  ClusterNode& a;
  ClusterNode& b = cluster.add("b");
  ClusterNode& c = cluster.add("c");
  std::optional<lease::Lease> work;
};

// The claim's read asks nothing past its deadline (the restore guard's D, found by the guard's full
// run, 2026-12-13): short of a majority it waited for every answer, survey_call at most, which on a
// patient node outlasts the caller. Now the claim is refused before the caller's deadline, naming
// each node it was not compared with, and the join has ended, not only answered.
TEST(HeadsSurvey, AClaimShortOfAMajorityIsRefusedByItsDeadlineNamingEachNode) {
  dannan::test::SteppedTime time;
  // survey_call past the claim's time point, half the deadline, and short of the deadline: only the
  // claim's own bound ends its read in time, and nothing waits on the patient node's minute.
  HeldLeaseSpace space(time, 8s);
  ASSERT_EQ(space.start(false), "");
  auto& records = dynamic_cast<lease::HeadLeaseRecords&>(space.a.dagda_node().lease_records());

  std::future<lease::Acquisition> acquiring;
  // Open before the future waits on its thread, so a failure ends the test.
  dannan::test::GateOpener open_history(space.history);
  dannan::test::GateOpener open_heads(space.heads);
  acquiring = std::async(std::launch::async, [&] { return space.a.api().leases().acquire("test", "work", contract_deadline); });
  ASSERT_TRUE(space.heads.wait_for_entries(1, 15s)) << "c was never asked";
  // Past the claim's read, half the deadline, and short of the deadline itself.
  time.advance(contract_deadline / 2 + 1ms);
  ASSERT_EQ(acquiring.wait_for(15s), std::future_status::ready) << "the claim's read waited past its deadline";
  const auto taken = acquiring.get();
  EXPECT_EQ(taken.outcome, lease::Acquisition::Outcome::failed) << lease::outcome_name(taken.outcome) << ": " << taken.why;
  EXPECT_NE(taken.why.find("compared with 1 of 3 active nodes"), std::string::npos) << taken.why;
  // b answered with its heads, but its head's history was not had by the time point: left, as one
  // nobody gave is (settle_heads), so both peers are named by the deadline.
  const auto by_deadline = taken.why.find("(no answer by the deadline)");
  ASSERT_NE(by_deadline, std::string::npos) << taken.why;
  EXPECT_NE(taken.why.find("(no answer by the deadline)", by_deadline + 1), std::string::npos) << taken.why;
  EXPECT_TRUE(wait_until([&] { return records.joins_running() == 0; }, 15s)) << "the join answered and ran on";
}

// The record held here starts an acquire but never makes its write (the keeper mend's condition,
// 2026-12-13): a's held record says "other" is free, since a refused b's pushes of it, and the
// majority's view says b holds it. The acquire writes nothing and answers with the majority's
// record and its reason. A second acquire, now on a record that names b, answers held_elsewhere
// from it, saying so, with the record's stamp and age.
TEST(HeadsSurvey, AnAcquireOnAHeldRecordThatMissesAClaimWritesNothingAndAnswersTheMajoritysHolder) {
  dannan::test::SteppedTime time;
  HeldLeaseSpace space(time);
  ASSERT_EQ(space.start(false), "");
  auto& records = space.a.dagda_node().lease_records();
  ASSERT_FALSE(records.read_held("test", "other")) << "a held b's claim before the test";
  // Every peer answers: a's majority read has b's head and its history.
  space.history.open();
  space.heads.open();

  const auto refused = space.a.api().leases().acquire("test", "other", contract_deadline);
  EXPECT_EQ(refused.outcome, lease::Acquisition::Outcome::lost) << lease::outcome_name(refused.outcome) << ": " << refused.why;
  EXPECT_FALSE(refused.from_held_record) << "decided on the record held, not the majority's view";
  ASSERT_TRUE(refused.lease) << refused.why;
  EXPECT_EQ(refused.lease->holder, space.b.id());
  EXPECT_EQ(refused.lease->epoch, 1U) << "a wrote a claim over b's";
  EXPECT_NE(refused.why.find("no holder"), std::string::npos) << refused.why;
  EXPECT_NE(refused.why.find("stands for"), std::string::npos) << refused.why;
  const auto at_b = space.b.api().leases().read("test", "other");
  ASSERT_TRUE(at_b);
  EXPECT_EQ(at_b->holder, space.b.id());
  EXPECT_EQ(at_b->epoch, 1U) << "a's claim reached b";

  const auto again = space.a.api().leases().acquire("test", "other", contract_deadline);
  EXPECT_EQ(again.outcome, lease::Acquisition::Outcome::held_elsewhere) << lease::outcome_name(again.outcome) << ": " << again.why;
  EXPECT_TRUE(again.from_held_record);
  ASSERT_TRUE(again.lease);
  EXPECT_EQ(again.lease->holder, space.b.id());
  EXPECT_EQ(again.lease->epoch, 1U);
  // a's clock has not moved since its read took the view.
  ASSERT_TRUE(again.record_age);
  EXPECT_EQ(*again.record_age, 0ms);
}

// One time point bounds a converged read (the ruling of 2026-12-13, found by gdb in the guard's
// hang): each node runs every space's host jobs and the lease refreshes on one worker, and a read
// went survey, then each head's holders, then each fetch of its history, survey_call each, so one
// read held every space's calls several survey_calls. Now the read asks nothing past survey_call
// from its start: with b's head out of reach and c silent, a's clock moved only by survey_call at a
// time, the release is answered with a result, and a read of another space queued behind it is
// not held past its own survey.
TEST(HeadsSurvey, AConvergedReadHoldsTheSpacesWorkerOneSurveyCallAtMost) {
  dannan::test::SteppedTime time;
  constexpr auto survey = 2500ms;
  HeldLeaseSpace space(time, survey, true);
  ASSERT_EQ(space.start(true), "");

  std::future<lease::Release> releasing;
  std::future<HeadReadEvidence> other;
  dannan::test::GateOpener open_history(space.history);
  dannan::test::GateOpener open_heads(space.heads);
  releasing = std::async(std::launch::async, [&] { return space.a.api().leases().release("test", "work", *space.work, contract_deadline); });
  ASSERT_TRUE(space.heads.wait_for_entries(1, 15s)) << "c was never asked";
  other = space.read(space_of(space.a));
  // The release reads twice, before its commit and after it, and each read is answered within one
  // survey_call on a's clock, whatever it waits on: calls end on a's clock (Dannan's place_call), so
  // with no further step only a stage started past its read's time point could hold them. The first
  // waits on c's held survey; the second, after the commit, on b's held history (c refuses it).
  time.advance(survey + 1ms);
  ASSERT_TRUE(space.history.wait_for_entries(1, 15s)) << "the release's second read never reached b's history";
  time.advance(survey + 1ms);
  // Shorter than the store's own deadline, so a read held is named here, not by its throw.
  ASSERT_EQ(releasing.wait_for(10s), std::future_status::ready)
      << "a read ran past its time point; c asked " << space.asks.load() << ", b's history " << space.history.entered();
  const auto released = releasing.get();
  EXPECT_TRUE(released.released) << released.why;
  // The read queued behind it is not held: c refuses it, and nothing else is in its way.
  ASSERT_EQ(other.wait_for(10s), std::future_status::ready) << "the queued read was held";
  const auto read = other.get();
  EXPECT_TRUE(read.finished) << read.why;
}

// Readers of one space queued behind its read take that read's answer (the ruling's single-flight):
// a read the time point cut short says what it left, and stands until something newer is heard, so
// the second reader asks c nothing.
TEST(HeadsSurvey, ReadersQueuedBehindAShortReadTakeItsAnswer) {
  dannan::test::SteppedTime time;
  constexpr auto survey = 2500ms;
  HeldLeaseSpace space(time, survey);
  ASSERT_EQ(space.start(false), "");
  const auto lease_space = space.a.api().heads().id_of("lease");

  dannan::test::GateOpener open_history(space.history);
  dannan::test::GateOpener open_heads(space.heads);
  // What a short view is kept by: should the second read ask again, the failure says what moved.
  std::string moved;
  const auto note = [&](const std::string& when) {
    const auto* exchange = space.a.dagda_node().spaces()->exchange(lease_space);
    auto* held = space.a.dagda_node().spaces()->find(lease_space);
    const auto view = held->current();
    moved += "\n  " + when + ": heard epoch " + std::to_string(exchange->remote_epoch()) + " generation " + std::to_string(exchange->remote_generation()) +
             ", committed " + std::to_string(held->replica().committed_generation()) + ", view " +
             (view ? std::to_string(view->generation) + " short \"" + view->short_why + "\"" : std::string("none")) + ", c asked " +
             std::to_string(space.asks.load());
  };
  note("before the first read");
  auto first = space.read(lease_space);
  ASSERT_TRUE(space.heads.wait_for_entries(1, 15s)) << "c was never asked";
  note("c holds an ask");
  auto second = space.read(lease_space);
  // c holds its first ask and refuses the rest, so every ask is counted in `asks`, held or refused.
  const auto asked = space.asks.load();
  time.advance(survey + 1ms);
  // Each wait is shorter than the store's own deadline, so a read held is named here, not by its throw.
  ASSERT_EQ(first.wait_for(10s), std::future_status::ready) << "the first read ran past its time point";
  note("the first read answered");
  const auto second_answered = second.wait_for(10s);
  note("the second read waited for");
  ASSERT_EQ(second_answered, std::future_status::ready)
      << "the second read surveyed again; c asked " << space.asks.load() - asked << " more" << moved << "\na's log:\n"
      << space.a.log().text();
  EXPECT_EQ(space.asks.load(), asked) << "c was asked again";
  const auto one = first.get();
  const auto two = second.get();
  ASSERT_TRUE(one.finished && one.view) << one.why;
  ASSERT_TRUE(two.finished && two.view) << two.why;
  EXPECT_EQ(one.view->hash, two.view->hash);
  EXPECT_NE(one.view->short_why.find("its head's history not had by the read's time point"), std::string::npos) << one.view->short_why;
  EXPECT_EQ(two.view->short_why, one.view->short_why);
  EXPECT_GE(space.a.dagda_node().spaces()->find(lease_space)->converged_short(), 1U);
}

// What ends a short view's standing: a notice, even of the generation it was read at, for that may be a
// sibling. The next reader asks again, and is held to its own time point.
TEST(HeadsSurvey, AShortViewStandsOnlyUntilSomethingIsHeard) {
  dannan::test::SteppedTime time;
  constexpr auto survey = 2500ms;
  HeldLeaseSpace space(time, survey);
  ASSERT_EQ(space.start(false), "");
  const auto lease_space = space.a.api().heads().id_of("lease");

  dannan::test::GateOpener open_history(space.history);
  dannan::test::GateOpener open_heads(space.heads);
  auto first = space.read(lease_space);
  ASSERT_TRUE(space.heads.wait_for_entries(1, 15s)) << "c was never asked";
  time.advance(survey + 1ms);
  ASSERT_EQ(first.wait_for(10s), std::future_status::ready) << "the first read ran past its time point";
  const auto one = first.get();
  ASSERT_TRUE(one.finished && one.view) << one.why;
  ASSERT_FALSE(one.view->short_why.empty());

  const auto asked = space.asks.load();
  const auto fetched = space.history.entered();
  space.hear_of_b();
  auto second = space.read(lease_space);
  ASSERT_TRUE(space.history.wait_for_entries(fetched + 1, 15s)) << "the second read took a view older than what was heard";
  EXPECT_EQ(space.asks.load(), asked + 1);
  time.advance(survey + 1ms);
  ASSERT_EQ(second.wait_for(10s), std::future_status::ready) << "the second read ran past its time point";
  const auto two = second.get();
  EXPECT_TRUE(two.finished) << two.why;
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
