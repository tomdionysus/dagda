//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Leases: one holder per name, cluster-wide. Two real nodes on loopback (dagda::test::Cluster):
// node a takes the lease "writer" in the scope "example", node b reads a's record once the heads
// have folded and is refused the lease while a is present, and a checks its standing before it
// acts.

#include <gtest/gtest.h>

#include <chrono>
#include <optional>

#include "dagda/context.h"
#include "dagda/test/fixtures/cluster.h"

namespace {

using dagda::lease::Acquisition;

constexpr std::chrono::milliseconds deadline{10000};

TEST(Example, Leases) {
  dagda::test::Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  // Take the lease on a. The scope groups a hosted system's leases; the name is the lease within
  // it. Every record lives in the head space "lease", which every node holds. A first claim is
  // epoch 1.
  const Acquisition taken = a.api().leases().acquire("example", "writer", deadline);
  ASSERT_EQ(taken.outcome, Acquisition::Outcome::taken) << taken.why;
  ASSERT_TRUE(taken.lease);
  EXPECT_EQ(taken.lease->holder, a.id());
  EXPECT_EQ(taken.lease->epoch, 1u);

  // b reads the record as its own view holds it. A read waits on nothing, but asks for the
  // scope's space to be opened and brought to the newest head, so a later read sees a's claim.
  ASSERT_TRUE(dagda::test::wait_until([&] { return b.api().leases().read("example", "writer") == taken.lease; }, std::chrono::seconds(30)))
      << "b never read a's lease";

  // While a is a member, b is refused, and nothing is written. The evidence names the holder.
  const Acquisition refused = b.api().leases().acquire("example", "writer", deadline);
  EXPECT_EQ(refused.outcome, Acquisition::Outcome::held_elsewhere) << refused.why;
  EXPECT_EQ(refused.lease, taken.lease);

  // Before it acts, a holder checks that its lease still stands against the record its node
  // holds. standing() is the caller's own: on b, a's lease does not stand.
  EXPECT_TRUE(a.api().leases().standing("example", "writer", *taken.lease).holds);
  EXPECT_FALSE(b.api().leases().standing("example", "writer", *taken.lease).holds);

  // Asking again on a changes nothing: the lease is already held here.
  const Acquisition again = a.api().leases().acquire("example", "writer", deadline);
  EXPECT_EQ(again.outcome, Acquisition::Outcome::held) << again.why;
  EXPECT_EQ(again.lease, taken.lease);
}

}  // namespace
