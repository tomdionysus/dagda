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
#include <filesystem>
#include <future>
#include <optional>
#include <string>
#include <vector>

#include "dagda/context.h"
#include "dagda/lease/fence.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/heads_space.h"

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
  cluster.add("c", options);  // with A away, B needs one more member to make a majority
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
  cluster.add("c", options);  // with a away, b needs one more member to make a majority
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

// A claim is taken only once a majority of the members hold it (the maintainer, 2026-11-29:
// "Majority, opt-in"; the lease space always asks). With b present but refusing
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

// A release no majority holds still stands on the node that made it: it gives up only that node's
// claim, so nothing is hidden. Hidden, as an unconfirmed claim is, the node read no record, proposed
// epoch 1 below the release's own epoch, and lost every acquire to the release for as long as it
// ran (Aonbharr's change intake with maintenance on, 2026-12-14: 278 tries, each "lost: no holder;
// stands for 0000 at epoch 2", the heads converged). Once b accepts again, a takes it afresh.
TEST(LeaseHeads, AReleaseNoMajorityHeldLeavesTheLeaseTakeable) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  const auto held = a.api().leases().acquire("test", "work", deadline);
  ASSERT_EQ(held.outcome, Acquisition::Outcome::taken) << held.why;
  ASSERT_TRUE(reads(b, "test", "work", held.lease));

  std::atomic<bool> refusing{true};
  const auto accept_commit = a.options().exchange.numbers.accept_commit;
  b.interpose([&](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
    if (type == accept_commit && refusing.load()) return dannan::net::Handled::failed(503, "refused", "this case refuses every head offered");
    return std::nullopt;
  });
  const auto short_of = a.api().leases().release("test", "work", *held.lease, deadline);
  EXPECT_FALSE(short_of.released) << short_of.why;
  EXPECT_NE(short_of.why.find("not written"), std::string::npos) << short_of.why;
  refusing = false;

  Acquisition taken;
  EXPECT_TRUE(test::wait_until(
      [&] {
        taken = a.api().leases().acquire("test", "work", deadline);
        return taken.outcome == Acquisition::Outcome::taken;
      },
      settle))
      << lease::outcome_name(taken.outcome) << ": " << taken.why;
  ASSERT_TRUE(taken.lease);
  EXPECT_EQ(taken.lease->holder, a.id());
  EXPECT_EQ(taken.lease->epoch, held.lease->epoch + 2) << "taken past the release's epoch";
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

// A node put back from an older copy finds a lease free that another has taken since, and takes it before it has
// seen its peer's head. Two holders at one epoch, each told by a majority, leave a fence nothing to tell them
// apart by. Run with the node's number for that claim used before the restore, and not.
TEST(LeaseHeads, ARestoredNodeTakesNoLeaseAtAnEpochGivenOutSince) {
  for (const bool number_used : {false, true}) {
    SCOPED_TRACE(number_used ? "the claim's number was used before the restore" : "the claim's number is new");
    Cluster cluster;
    auto& a = cluster.add("a");
    auto& b = cluster.add("b");
    auto& c = cluster.add("c");  // with a away, b needs one more member to make a majority
    cluster.start_all();
    ASSERT_TRUE(cluster.converged());
    const auto first = a.api().leases().acquire("test", "work", deadline);
    ASSERT_EQ(first.outcome, Acquisition::Outcome::taken) << first.why;
    const auto let_go = a.api().leases().release("test", "work", *first.lease, deadline);
    ASSERT_TRUE(let_go.released) << let_go.why;

    a.stop();
    dannan::test::TempDir saved;
    std::filesystem::copy(a.state(), saved.path() / "state", std::filesystem::copy_options::recursive);
    if (number_used) {
      a.start();
      ASSERT_TRUE(cluster.converged());
      const auto other = a.api().leases().acquire("test", "other", deadline);
      ASSERT_EQ(other.outcome, Acquisition::Outcome::taken) << other.why;
      ASSERT_TRUE(reads(b, "test", "other", other.lease));
      a.stop();
    }
    ASSERT_TRUE(cluster.dead_to(b, a.id()));
    ASSERT_TRUE(reads(b, "test", "work", let_go.lease));
    const auto since = b.api().leases().acquire("test", "work", deadline);
    ASSERT_EQ(since.outcome, Acquisition::Outcome::taken) << since.why;
    ASSERT_TRUE(since.lease);

    std::filesystem::remove_all(a.state());
    std::filesystem::copy(saved.path() / "state", a.state(), std::filesystem::copy_options::recursive);
    const auto get_heads = a.options().exchange.numbers.get_heads;
    for (auto* peer : {&b, &c})
      peer->interpose([get_heads](dannan::net::MessageType type, const dannan::membership::NodeRecord&,
                                  const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
        if (type == get_heads) return dannan::net::Handled::failed(503, "silenced", "silenced by the test");
        return std::nullopt;
      });
    a.start();
    ASSERT_TRUE(cluster.converged());
    ASSERT_TRUE(test::wait_until([&] { return a.api().leases().read("test", "work") == let_go.lease; }, settle))
        << "the restored node has its peer's record already: the case proves nothing";
    const auto again = a.api().leases().acquire("test", "work", deadline);
    if (again.outcome == Acquisition::Outcome::taken) {
      ASSERT_TRUE(again.lease);
      EXPECT_NE(again.lease->epoch, since.lease->epoch) << "a and b were both told they hold it, at one epoch";
      EXPECT_FALSE(b.api().leases().standing("test", "work", *since.lease).holds && a.api().leases().standing("test", "work", *again.lease).holds)
          << "two holders";
    }
    // It could not compare its records with a majority, so it says so and writes nothing.
    EXPECT_EQ(again.outcome, Acquisition::Outcome::failed) << lease::outcome_name(again.outcome);
    EXPECT_NE(again.why.find("compared with 1 of 3 members, and a claim needs 2"), std::string::npos) << again.why;
    EXPECT_EQ(a.api().leases().read("test", "work"), let_go.lease) << "a refused claim changed the record";

    // Heard again, a decides on its own record and writes, and the join finds b's claim standing: lost. Once it holds
    // b's record, it does not write: held elsewhere.
    b.interpose({});
    c.interpose({});
    const auto joined = a.api().leases().acquire("test", "work", deadline);
    EXPECT_EQ(joined.outcome, Acquisition::Outcome::lost) << lease::outcome_name(joined.outcome) << ": " << joined.why;
    const auto after = a.api().leases().acquire("test", "work", deadline);
    EXPECT_EQ(after.outcome, Acquisition::Outcome::held_elsewhere) << lease::outcome_name(after.outcome) << ": " << after.why;
    EXPECT_TRUE(reads(a, "test", "work", b.api().leases().read("test", "work"))) << "the two never agreed on the holder";
  }
}

// How each answer settled through the contract (Epona's L1, L2 and L5; contract version 9).
// A claim no majority was seen to hold is short of its majority and names the claim; one with no
// majority to compare the record with is refused; one past its deadline may yet land, naming the
// claim; an empty name is invalid, with nothing written.
TEST(LeaseHeads, EachUnfinishedAnswerSaysHowItSettled) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)a.api().leases().read("test", "work");
  (void)b.api().leases().read("test", "work");
  ASSERT_TRUE(test::wait_until(
      [&] { return a.api().heads().current(a.api().heads().id_of("lease")).view && b.api().heads().current(b.api().heads().id_of("lease")).view; }));
  const auto accept_commit = a.options().exchange.numbers.accept_commit;
  const auto get_heads = a.options().exchange.numbers.get_heads;

  // Short of a majority: b refuses every head offered.
  std::atomic<bool> refusing{true};
  b.interpose([&](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
    if (type == accept_commit && refusing.load()) return dannan::net::Handled::failed(503, "refused", "this case refuses every head offered");
    return std::nullopt;
  });
  const auto short_of = a.api().leases().acquire("test", "work", deadline);
  EXPECT_EQ(short_of.outcome, Acquisition::Outcome::failed) << short_of.why;
  EXPECT_EQ(short_of.settled, lease::Settled::short_of_majority) << lease::settled_name(short_of.settled) << ": " << short_of.why;
  ASSERT_TRUE(short_of.proposed);
  EXPECT_EQ(short_of.proposed->holder, a.id());
  EXPECT_EQ(short_of.proposed->epoch, 1u);
  EXPECT_FALSE(a.api().leases().standing("test", "work", *short_of.proposed).holds) << "a claim no majority holds stands";

  // Refused: b answers no heads, so the record cannot be compared with a majority.
  b.interpose([&](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
    if (type == get_heads) return dannan::net::Handled::failed(503, "silenced", "silenced by the test");
    return std::nullopt;
  });
  const auto refused = a.api().leases().acquire("test", "other", deadline);
  EXPECT_EQ(refused.outcome, Acquisition::Outcome::failed) << refused.why;
  EXPECT_EQ(refused.settled, lease::Settled::refused) << lease::settled_name(refused.settled) << ": " << refused.why;
  b.interpose({});

  // May land: the spaces' thread held past the deadline.
  std::promise<void> release;
  auto released = release.get_future().share();
  std::promise<void> holding;
  ASSERT_TRUE(a.dagda_node().spaces()->submit([released, &holding] {
    holding.set_value();
    released.wait();
  }));
  holding.get_future().wait();
  auto late = std::async(std::launch::async, [&] { return a.api().leases().acquire("test", "late", std::chrono::milliseconds(50)); });
  const bool answered = late.wait_for(std::chrono::seconds(30)) == std::future_status::ready;
  release.set_value();
  ASSERT_TRUE(answered) << "the deadline did not answer while the spaces' thread was held";
  const auto may_land = late.get();
  EXPECT_EQ(may_land.outcome, Acquisition::Outcome::failed) << may_land.why;
  EXPECT_EQ(may_land.settled, lease::Settled::may_land) << lease::settled_name(may_land.settled) << ": " << may_land.why;
  ASSERT_TRUE(may_land.proposed) << "a claim that may yet land names the lease";
  EXPECT_EQ(may_land.proposed->holder, a.id());

  // Invalid: an empty name, nothing written.
  const auto empty = a.api().leases().acquire("test", "", deadline);
  EXPECT_EQ(empty.outcome, Acquisition::Outcome::failed) << empty.why;
  EXPECT_EQ(empty.settled, lease::Settled::invalid) << lease::settled_name(empty.settled) << ": " << empty.why;
  EXPECT_FALSE(a.api().leases().read("test", ""));
}

// A node alone is its own majority: it compares its records with nobody's, and takes.
TEST(LeaseHeads, ANodeAloneTakesALease) {
  Cluster cluster;
  auto& a = cluster.add("a");
  cluster.start_all();
  const auto taken = a.api().leases().acquire("test", "work", deadline);
  ASSERT_EQ(taken.outcome, Acquisition::Outcome::taken) << taken.why;
  EXPECT_EQ(taken.lease->epoch, 1u);
}

// Three members, one of which loses its disk and comes back unable to reach the other two: its
// only seed answers nothing, and it listens where nobody looks for it. The two still count three.
void lose_the_disk_and_cut_off(Cluster& cluster, ClusterNode& node) {
  node.stop();
  std::filesystem::remove_all(cluster.dir() / node.name());
  std::filesystem::create_directories(cluster.dir() / node.name());
  node.options().configure = [](dannan::NodeConfig& config) {
    config.port = dannan::test::free_port();
    config.bootstrap = {{"127.0.0.1", dannan::test::free_port()}};
  };
  node.start();
}

// The two sides hear nothing of each other, so whatever each was granted, it was granted alone.
void expect_apart(ClusterNode& whole, ClusterNode& alone) {
  EXPECT_EQ(whole.context().nodes().members().size(), 3u);
  EXPECT_EQ(alone.context().nodes().active().size(), 1u) << "the node heard the others: the case proves nothing";
  for (const auto& record : whole.context().nodes().active()) EXPECT_NE(record.id, alone.id()) << "the others heard the node: the case proves nothing";
}

// A lease is granted by a majority of the members. A node that has lost its disk must not count
// itself as all of them and take a lease the others hold.
TEST(MemberCount, ANodeThatLostItsDiskTakesNoLeaseTheOthersHold) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  auto& c = cluster.add("c");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto was = c.id();
  lose_the_disk_and_cut_off(cluster, c);
  ASSERT_TRUE(cluster.dead_to(a, was));
  ASSERT_TRUE(cluster.dead_to(b, was));

  const auto held = a.api().leases().acquire("test", "work", deadline);
  ASSERT_EQ(held.outcome, Acquisition::Outcome::taken) << held.why;
  const auto other = c.api().leases().acquire("test", "work", deadline);
  expect_apart(a, c);
  EXPECT_NE(other.outcome, Acquisition::Outcome::taken) << "one lease granted twice, at epochs " << held.lease->epoch << " and " << other.lease->epoch;
  EXPECT_FALSE(other.lease && a.api().leases().standing("test", "work", *held.lease).holds && c.api().leases().standing("test", "work", *other.lease).holds)
      << "two holders of one lease";
}

// The same of a commit in a space that asks for a majority: both sides cannot finish one.
TEST(MemberCount, ANodeThatLostItsDiskFinishesNoMajorityCommitAlone) {
  ClusterNodeOptions options;
  auto spec = test::founded_spec("test/majority");
  spec.majority = true;
  options.spaces = {spec};
  Cluster cluster;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  auto& c = cluster.add("c", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto was = c.id();
  lose_the_disk_and_cut_off(cluster, c);
  ASSERT_TRUE(cluster.dead_to(a, was));
  ASSERT_TRUE(cluster.dead_to(b, was));

  const auto commit = [](ClusterNode& node, uint8_t value) {
    return node.api().registers().commit(node.api().heads().id_of("test/majority"), {heads::RegisterOp::put("key", store::Bytes{value}, {})}, deadline);
  };
  ASSERT_TRUE(commit(a, 1).mutation.finished) << "two of three members could not finish a commit";
  const auto alone = commit(c, 2);
  expect_apart(a, c);
  EXPECT_FALSE(alone.mutation.finished) << "a node that has heard nobody finished a majority commit";
}

}  // namespace
}  // namespace dagda
