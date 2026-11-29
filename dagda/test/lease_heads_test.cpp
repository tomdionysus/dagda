//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Head-backed leases (D5) through the contract on a cluster: cases 1, 6 and 7 of
// TODO/2026-11-23-head-backed-leases.md. Each says what the design requires. A node with
// heads takes its lease records from a head space per scope, so what a caller of
// Context::leases() gets is cluster-wide and survives a restart.

#include <gtest/gtest.h>

#include <chrono>
#include <optional>
#include <string>

#include "dagda/context.h"
#include "dagda/lease/fence.h"
#include "dagda/test/fixtures/cluster.h"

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

}  // namespace
}  // namespace dagda
