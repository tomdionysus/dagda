//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Head-backed leases (D5) through the contract on a cluster: cases 1, 6 and 7 of
// TODO/2026-11-23-head-backed-leases.md. Each says what the design requires. A node with
// heads takes its lease records from the head space "lease", which every node opens at start,
// so what a caller of Context::leases() gets is cluster-wide and survives a restart.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "dagda/context.h"
#include "dagda/heads/space.h"
#include "dagda/heads/spaces.h"
#include "dagda/lease/fence.h"
#include "dagda/lease/head_records.h"
#include "dagda/lease/lease_space.h"
#include "dagda/node.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/heads.h"

namespace dagda {
namespace {

using lease::Acquisition;
using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;

constexpr std::chrono::milliseconds deadline{10000};
constexpr std::chrono::milliseconds settle{30000};

// `node` reads `expected` for the lease, the spaces brought along by the reads themselves.
bool reads(ClusterNode& node, const std::string& scope, const std::string& name, const std::optional<lease::Lease>& expected) {
  return test::wait_until([&] { return node.api().leases().read(scope, name) == expected; }, settle);
}

// 1. A lease taken on A is read on B after the fold: the same holder and epoch. B, finding
// it held by a member, does not take it.
TEST(LeaseHeads, ALeaseTakenOnOneNodeIsReadOnTheOther) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  const auto taken = a.api().leases().acquire("test", "work", deadline);
  ASSERT_EQ(taken.outcome, Acquisition::Outcome::taken) << taken.why;
  ASSERT_TRUE(taken.lease);
  EXPECT_EQ(taken.lease->holder, a.id());
  EXPECT_EQ(taken.lease->epoch, 1u);

  ASSERT_TRUE(reads(b, "test", "work", taken.lease)) << "b never read a's lease";
  const auto there = b.api().leases().read("test", "work");
  ASSERT_TRUE(there);
  EXPECT_EQ(there->holder, a.id());
  EXPECT_EQ(there->epoch, taken.lease->epoch);
  EXPECT_FALSE(b.api().leases().standing("test", "work", *taken.lease).holds) << "standing() is the caller's own";
  EXPECT_TRUE(a.api().leases().standing("test", "work", *taken.lease).holds);

  const auto refused = b.api().leases().acquire("test", "work", deadline);
  EXPECT_EQ(refused.outcome, Acquisition::Outcome::held_elsewhere) << refused.why;
  EXPECT_EQ(refused.lease, taken.lease);
  // Another scope is another space: nothing of "test" is in it.
  EXPECT_FALSE(b.api().leases().read("other", "work"));
}

// 6. A restart keeps the record: it is in the space, where the local records (a node with
// heads off) forget it.
TEST(LeaseHeads, ARestartKeepsTheRecordWhereLocalRecordsForgetIt) {
  {
    Cluster cluster;
    auto& a = cluster.add("a");
    auto& b = cluster.add("b");
    cluster.start_all();
    ASSERT_TRUE(cluster.converged());
    const auto taken = a.api().leases().acquire("test", "work", deadline);
    ASSERT_EQ(taken.outcome, Acquisition::Outcome::taken) << taken.why;
    ASSERT_TRUE(reads(b, "test", "work", taken.lease));

    b.stop();
    a.stop();
    cluster.start_all();
    ASSERT_TRUE(cluster.converged());
    EXPECT_TRUE(reads(a, "test", "work", taken.lease)) << "a forgot its lease across the restart";
    EXPECT_TRUE(reads(b, "test", "work", taken.lease));
    const auto again = a.api().leases().acquire("test", "work", deadline);
    EXPECT_EQ(again.outcome, Acquisition::Outcome::held) << again.why;
    EXPECT_EQ(again.lease, taken.lease);
  }
  {
    Cluster cluster;
    ClusterNodeOptions options;
    options.heads = false;
    auto& alone = cluster.add("alone", options);
    alone.start();
    const auto taken = alone.api().leases().acquire("test", "work", deadline);
    ASSERT_EQ(taken.outcome, Acquisition::Outcome::taken) << taken.why;
    EXPECT_EQ(alone.api().leases().read("test", "work"), taken.lease);
    alone.restart();
    EXPECT_FALSE(alone.api().leases().read("test", "work")) << "the local records are memory alone";
  }
}

// 7. Through the contract on a cluster: acquired on A; the same lease refused on B while A
// is present; taken on B once A has been absent past the window; A, back, reads B's epoch,
// and the fence refuses A's stale one.
TEST(LeaseHeads, ATakeoverPastTheAbsenceWindowAndTheFenceOnTheContract) {
  Cluster cluster;
  ClusterNodeOptions options;
  // A short window, so the takeover comes soon after the roster calls A absent.
  options.leases.absence = std::chrono::milliseconds(500);
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  const auto first = a.api().leases().acquire("test", "work", deadline);
  ASSERT_EQ(first.outcome, Acquisition::Outcome::taken) << first.why;
  ASSERT_TRUE(first.lease);
  ASSERT_TRUE(reads(b, "test", "work", first.lease));

  const auto present = b.api().leases().acquire("test", "work", deadline);
  EXPECT_EQ(present.outcome, Acquisition::Outcome::held_elsewhere) << present.why;

  a.stop();
  ASSERT_TRUE(cluster.dead_to(b, a.id()));
  Acquisition takeover;
  EXPECT_TRUE(test::wait_until(
      [&] {
        takeover = b.api().leases().acquire("test", "work", deadline);
        return takeover.outcome == Acquisition::Outcome::taken;
      },
      settle))
      << lease::outcome_name(takeover.outcome) << ": " << takeover.why;
  ASSERT_TRUE(takeover.lease);
  EXPECT_EQ(takeover.lease->holder, b.id());
  EXPECT_EQ(takeover.lease->epoch, first.lease->epoch + 1);

  a.start();
  ASSERT_TRUE(cluster.converged());
  ASSERT_TRUE(reads(a, "test", "work", takeover.lease)) << "a never read b's takeover";
  EXPECT_FALSE(a.api().leases().standing("test", "work", *first.lease).holds) << "a's own lease must stand down";
  const auto known = a.api().leases().read("test", "work");
  EXPECT_FALSE(lease::fence(known, first.lease->epoch).admitted);
  EXPECT_TRUE(lease::fence(known, takeover.lease->epoch).admitted);
  lease::EpochFence fence;
  fence.observe("work", *known);
  EXPECT_FALSE(fence.admit("work", first.lease->epoch).admitted);
  const auto back = a.api().leases().acquire("test", "work", deadline);
  EXPECT_EQ(back.outcome, Acquisition::Outcome::held_elsewhere) << back.why;
}

// A takeover always raises the epoch, even on a node that never read the record before it
// acquired: its view of the scope is empty, so its first proposal is a fresh take at epoch 1.
// The join converges first and refuses a proposal that does not account for another holder's
// record at its epoch or above; the next acquire, on the converged view, takes over at epoch + 1.
// Two holders at one epoch would leave a fence nothing to tell them apart by (found by the
// fenced-write example, 2026-11-24).
TEST(LeaseHeads, ATakeoverOnANodeThatNeverReadTheRecordStillRaisesTheEpoch) {
  Cluster cluster;
  ClusterNodeOptions options;
  options.leases.absence = std::chrono::milliseconds(500);
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  const auto first = a.api().leases().acquire("test", "work", deadline);
  ASSERT_EQ(first.outcome, Acquisition::Outcome::taken) << first.why;
  ASSERT_TRUE(first.lease);
  // b never reads the scope; it learns nothing of a's lease before a goes.
  a.stop();
  ASSERT_TRUE(cluster.dead_to(b, a.id()));

  std::vector<Acquisition> tries;
  EXPECT_TRUE(test::wait_until(
      [&] {
        tries.push_back(b.api().leases().acquire("test", "work", deadline));
        return tries.back().outcome == Acquisition::Outcome::taken;
      },
      settle))
      << lease::outcome_name(tries.back().outcome) << ": " << tries.back().why;
  for (const auto& attempt : tries) {
    if (attempt.outcome != Acquisition::Outcome::taken) continue;
    ASSERT_TRUE(attempt.lease);
    EXPECT_EQ(attempt.lease->holder, b.id());
    EXPECT_EQ(attempt.lease->epoch, first.lease->epoch + 1) << "a takeover at a's own epoch";
  }
}

// A claim is taken only once a majority of the active nodes hold it (the maintainer,
// 2026-11-29: "Majority, opt-in"; the lease space always asks). With b present but refusing
// every head a offers, a's claim stands on a alone: acquire fails, saying so, and a does not
// read the claim as its own, so a second acquire cannot answer `held` for it. Once b accepts
// again, the next acquire confirms the same claim and takes it at epoch 1.
TEST(LeaseHeads, AClaimNoMajorityHoldsIsNotTakenUntilOneDoes) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  // Both nodes hold the lease space before b starts refusing.
  (void)a.api().leases().read("test", "work");
  (void)b.api().leases().read("test", "work");
  ASSERT_TRUE(test::wait_until(
      [&] { return a.api().heads().current(a.api().heads().id_of("lease")).view && b.api().heads().current(b.api().heads().id_of("lease")).view; }));

  std::atomic<bool> refusing{true};
  const auto accept_commit = a.options().exchange.numbers.accept_commit;
  b.interpose([&](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
    if (type == accept_commit && refusing.load()) return dannan::net::Handled::failed(503, "refused", "this case refuses every head offered");
    return std::nullopt;
  });

  const auto short_of = a.api().leases().acquire("test", "work", deadline);
  EXPECT_EQ(short_of.outcome, Acquisition::Outcome::failed) << lease::outcome_name(short_of.outcome) << ": " << short_of.why;
  EXPECT_NE(short_of.why.find("held by 1"), std::string::npos) << short_of.why;
  EXPECT_FALSE(a.api().leases().read("test", "work")) << "a claim no majority holds reads as no claim";
  const auto again = a.api().leases().acquire("test", "work", deadline);
  EXPECT_NE(again.outcome, Acquisition::Outcome::held) << "held answered for a claim only a holds";
  EXPECT_NE(again.outcome, Acquisition::Outcome::taken) << "taken while b refuses";

  refusing = false;
  Acquisition taken;
  EXPECT_TRUE(test::wait_until(
      [&] {
        taken = a.api().leases().acquire("test", "work", deadline);
        return taken.outcome == Acquisition::Outcome::taken || taken.outcome == Acquisition::Outcome::held;
      },
      settle))
      << lease::outcome_name(taken.outcome) << ": " << taken.why;
  ASSERT_TRUE(taken.lease);
  EXPECT_EQ(taken.lease->holder, a.id());
  EXPECT_EQ(taken.lease->epoch, 1u);
  EXPECT_TRUE(reads(b, "test", "work", taken.lease)) << "b never held the confirmed claim";
}

// A claim that fell short of a majority and then lost to another holder is forgotten once the node
// has seen the loss, though the node never asks for that lease again: a node that claims names once
// each would otherwise keep every one it lost for as long as it runs.
TEST(LeaseHeads, AnUnconfirmedClaimThatIsLostIsForgotten) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  // Records of the case's own over each node's spaces, so the count is the case's alone.
  lease::HeadLeaseRecords on_a(*a.dagda_node().spaces(), a.context().time());
  lease::HeadLeaseRecords on_b(*b.dagda_node().spaces(), b.context().time());
  const auto join = [](ClusterNode& node, lease::HeadLeaseRecords& records, const lease::Lease& proposed) {
    auto answer = std::make_shared<std::promise<lease::LeaseRecords::Joined>>();
    auto joined = answer->get_future();
    records.join("test", "work", proposed, deadline, node.context().time().executor(),
                 [answer](lease::LeaseRecords::Joined result) { answer->set_value(std::move(result)); });
    return joined.get();
  };
  // Both nodes hold the lease space before b starts refusing.
  (void)a.api().leases().read("test", "work");
  (void)b.api().leases().read("test", "work");
  ASSERT_TRUE(test::wait_until(
      [&] { return a.api().heads().current(a.api().heads().id_of("lease")).view && b.api().heads().current(b.api().heads().id_of("lease")).view; }));

  const auto accept_commit = a.options().exchange.numbers.accept_commit;
  b.interpose([accept_commit](dannan::net::MessageType type, const dannan::membership::NodeRecord&,
                              const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
    if (type == accept_commit) return dannan::net::Handled::failed(503, "refused", "this case refuses every head offered");
    return std::nullopt;
  });
  const auto short_of = join(a, on_a, lease::Lease{a.id(), 1, 1});
  ASSERT_FALSE(short_of.failure.empty()) << "a claim only a holds was acknowledged";
  ASSERT_EQ(on_a.unconfirmed(), 1u);
  EXPECT_FALSE(on_a.read("test", "work"));
  EXPECT_EQ(on_a.unconfirmed(), 1u) << "a claim that still stands here was forgotten";

  b.interpose(nullptr);
  const lease::Lease winner{b.id(), 5, 2};
  const auto won = join(b, on_b, winner);
  ASSERT_TRUE(won.failure.empty()) << won.failure;
  ASSERT_TRUE(won.standing);
  ASSERT_EQ(won.standing->holder, b.id());

  // Only reads on a from here: each asks for the newest head, and the one that brings b's forgets.
  EXPECT_TRUE(test::wait_until([&] { return on_a.read("test", "work") == won.standing; }, settle)) << "a never read b's lease";
  EXPECT_TRUE(test::wait_until(
      [&] {
        (void)on_a.read("test", "work");
        return on_a.unconfirmed() == 0;
      },
      settle))
      << "a still counts the claim it lost";
}

// Contract version 6 through the lease space: a holder's release lets another node take the
// lease at once, its holder still present, and a take-over moves a present holder's lease and
// fences it. Each a majority commit, as acquire's.
TEST(LeaseHeads, AReleaseLetsAnotherNodeTakeAtOnceAndATakeOverMovesAPresentHolder) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  const auto held = a.api().leases().acquire("lir", "client-7", deadline);
  ASSERT_EQ(held.outcome, Acquisition::Outcome::taken) << held.why;
  ASSERT_TRUE(reads(b, "lir", "client-7", held.lease));
  EXPECT_EQ(b.api().leases().acquire("lir", "client-7", deadline).outcome, Acquisition::Outcome::held_elsewhere);

  // Not b's to release.
  const auto refused = b.api().leases().release("lir", "client-7", lease::Lease{b.id(), held.lease->epoch, 1}, deadline);
  EXPECT_FALSE(refused.released);

  const auto let_go = a.api().leases().release("lir", "client-7", *held.lease, deadline);
  ASSERT_TRUE(let_go.released) << let_go.why;
  ASSERT_TRUE(let_go.lease && lease::released(*let_go.lease));
  EXPECT_FALSE(a.api().leases().standing("lir", "client-7", *held.lease).holds);
  ASSERT_TRUE(reads(b, "lir", "client-7", let_go.lease));

  // a is present and no window has passed: the release alone lets b take it.
  const auto taken = b.api().leases().acquire("lir", "client-7", deadline);
  ASSERT_EQ(taken.outcome, Acquisition::Outcome::taken) << taken.why;
  EXPECT_EQ(taken.lease->holder, b.id());
  EXPECT_EQ(taken.lease->epoch, held.lease->epoch + 2);

  // a takes it back from b, who is present: a take-over at the next epoch, b fenced.
  ASSERT_TRUE(reads(a, "lir", "client-7", taken.lease));
  const auto back = a.api().leases().take_over("lir", "client-7", deadline);
  ASSERT_EQ(back.outcome, Acquisition::Outcome::taken) << back.why;
  EXPECT_EQ(back.lease->holder, a.id());
  EXPECT_EQ(back.lease->epoch, taken.lease->epoch + 1);
  ASSERT_TRUE(reads(b, "lir", "client-7", back.lease));
  EXPECT_FALSE(b.api().leases().standing("lir", "client-7", *taken.lease).holds);
  lease::EpochFence fence;
  fence.observe("client-7", *back.lease);
  EXPECT_FALSE(fence.admit("client-7", taken.lease->epoch).admitted);
}

// Names used once and let go leave nothing: a hosted system may take a lease for each of its own
// clients for ever. Both nodes' tables are empty at the end, and no name is granted an epoch twice.
TEST(LeaseHeads, NamesTakenAndLetGoLeaveAnEmptyTableOnEveryNode) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  uint64_t first_epoch = 0;
  for (int i = 0; i < 40; ++i) {
    const auto name = "client-" + std::to_string(i);
    const auto held = a.api().leases().acquire("test", name, deadline);
    ASSERT_EQ(held.outcome, Acquisition::Outcome::taken) << held.why;
    if (i == 0) first_epoch = held.lease->epoch;
    const auto let_go = a.api().leases().release("test", name, *held.lease, deadline);
    ASSERT_TRUE(let_go.released) << let_go.why;
  }

  const auto held_on = [](ClusterNode& node) -> std::optional<size_t> {
    const auto view = node.api().heads().current(node.api().heads().id_of("lease")).view;
    if (!view || !view->state) return std::nullopt;
    return lease::LeaseSpace::head_of(view->state).table.size();
  };
  EXPECT_EQ(held_on(a), 0u);
  EXPECT_TRUE(test::wait_until(
      [&] {
        (void)b.api().leases().read("test", "client-0");
        return held_on(b) == 0u;
      },
      settle))
      << "b's table still holds released names";

  const auto again = a.api().leases().acquire("test", "client-0", deadline);
  ASSERT_EQ(again.outcome, Acquisition::Outcome::taken) << again.why;
  EXPECT_GT(again.lease->epoch, first_epoch);
}

// Two orders of the same three folds can leave heads with one clock and different leases: a holds a
// lease the other order let go. The exchange compares heads by hash, not by clock, so the pair must
// fold to one head on both nodes, and then no node commits again. Either node may hold either head.
TEST(LeaseHeads, TwoHeadsOfOneClockAndDifferentLeasesFoldToOneAndStop) {
  for (const bool a_holds : {true, false}) {
    SCOPED_TRACE(a_holds ? "a holds the lease" : "b holds the lease");
    Cluster cluster;
    ClusterNodeOptions options;
    options.maintenance.automatic = false;
    auto& a = cluster.add("a", options);
    auto& b = cluster.add("b", options);
    cluster.start_all();
    ASSERT_TRUE(cluster.converged());
    const auto before = a.api().leases().acquire("test", "before", deadline);
    ASSERT_EQ(before.outcome, Acquisition::Outcome::taken) << before.why;
    ASSERT_TRUE(reads(b, "test", "before", before.lease));

    const auto space_on = [](ClusterNode& node) -> heads::Space& {
      return *node.dagda_node().spaces()->find(node.api().heads().id_of(lease::HeadLeaseRecords::space_name()));
    };
    const auto base = space_on(a).replica().committed();
    const auto& codec = *lease::LeaseSpace::codec();
    const auto base_head = lease::LeaseSpace::head_of(codec.decode_full(base.payload));
    const heads::Dot first{test::author(1), 1};
    const heads::Dot second{test::author(2), 1};
    const auto name = lease::HeadLeaseRecords::record_name("test", "contested");

    auto let_go = base_head;
    let_go.clock[first.author] = first.sequence;
    let_go.clock[second.author] = second.sequence;
    let_go.epoch_floor = 2;
    auto holding = let_go;
    lease::LeaseTable::Map records;
    for (const auto& [key, entry] : base_head.table.records()) records.emplace(key, entry);
    records.emplace(name, lease::LeaseEntry{name, lease::Lease{first.author, 1, 100}, 0, first, 1});
    holding.table = lease::LeaseTable(std::move(records));
    ASSERT_EQ(holding.clock, let_go.clock);

    const auto stand = [&](ClusterNode& node, const lease::LeaseHead& head) {
      const auto record = test::record_after(base, codec.encode_full(std::make_shared<lease::LeaseHead>(head)));
      auto& space = space_on(node);
      ASSERT_TRUE(space.replica().store_commit(record));
      ASSERT_TRUE(space.accept(heads::Acceptance{record.generation, record.hash, 1, {node.id()}}));
    };
    stand(a_holds ? a : b, holding);
    stand(a_holds ? b : a, let_go);

    const auto round = [&] {
      for (auto* node : {&a, &b}) {
        (void)node->run_maintenance_once();
        (void)space_on(*node).converged();
      }
    };
    const auto one_head = [&] {
      const auto mine = space_on(a).replica().accepted_heads();
      const auto theirs = space_on(b).replica().accepted_heads();
      return mine.size() == 1 && theirs.size() == 1 && mine.front().hash == theirs.front().hash;
    };
    ASSERT_TRUE(test::wait_until(
        [&] {
          round();
          return one_head();
        },
        settle))
        << "two heads of one clock never became one";

    // Settled: more rounds on both nodes commit nothing.
    const auto settled = space_on(a).replica().committed();
    for (int i = 0; i < 10; ++i) round();
    EXPECT_TRUE(one_head());
    EXPECT_EQ(space_on(a).replica().committed().hash, settled.hash);
    EXPECT_EQ(space_on(b).replica().committed().hash, settled.hash);
    const auto head = lease::LeaseSpace::head_of(codec.decode_full(settled.payload));
    EXPECT_EQ(head.table.find(name), nullptr) << "a side that knew the grant had let it go";
    EXPECT_NE(head.table.find(lease::HeadLeaseRecords::record_name("test", "before")), nullptr);
    EXPECT_GT(settled.generation, base.generation + 1) << "the two were never folded";
  }
}

}  // namespace
}  // namespace dagda
