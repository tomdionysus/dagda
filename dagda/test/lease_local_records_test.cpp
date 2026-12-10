//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//
// LocalLeaseRecords: a node's own records follow the lease space's rules. A
// release leaves nothing but the scope's floor, no epoch of a scope is granted
// twice, and only a new name is refused at the bound.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <optional>
#include <string>

#include "dagda/lease/lease_space.h"
#include "dagda/lease/local_records.h"
#include "dagda/test/fixtures/lease.h"

namespace dagda::lease {
namespace {

using namespace std::chrono_literals;
using dagda::test::node_of;

const NodeId a = node_of(0x11);
const NodeId b = node_of(0x22);

LeaseRecords::Joined join(LocalLeaseRecords& records, const std::string& scope, const std::string& name, const Lease& proposed) {
  boost::asio::io_context io;
  std::optional<LeaseRecords::Joined> out;
  records.join(scope, name, proposed, 5s, io.get_executor(), [&](LeaseRecords::Joined joined) { out = std::move(joined); });
  EXPECT_FALSE(out.has_value()) << "a completion is posted, never called inline";
  io.run();
  EXPECT_TRUE(out.has_value());
  return out.value_or(LeaseRecords::Joined{});
}

LeaseRecords::Joined release(LocalLeaseRecords& records, const std::string& scope, const std::string& name, uint64_t epoch) {
  return join(records, scope, name, Lease{NodeId{}, epoch, 1});
}

TEST(LocalLeaseRecords, AReleaseKeepsOnlyTheFloorAndNoEpochIsGrantedTwice) {
  LocalLeaseRecords records;
  EXPECT_FALSE(records.read("athena", "will/1").has_value());
  ASSERT_EQ(join(records, "athena", "will/1", Lease{a, 1, 10}).standing, (Lease{a, 1, 10}));
  ASSERT_EQ(join(records, "athena", "will/1", Lease{b, 2, 11}).standing, (Lease{b, 2, 11}));

  const auto let_go = release(records, "athena", "will/1", 3);
  EXPECT_TRUE(let_go.failure.empty()) << let_go.failure;
  ASSERT_TRUE(let_go.standing && released(*let_go.standing));
  EXPECT_EQ(let_go.standing->epoch, 3u);

  // The name asked for afresh, and one never seen, are both past every epoch the scope has granted.
  const auto again = join(records, "athena", "will/1", Lease{a, 1, 12});
  ASSERT_TRUE(again.standing);
  EXPECT_EQ(again.standing->holder, a);
  EXPECT_GT(again.standing->epoch, 3u);
  const auto other = join(records, "athena", "will/2", Lease{b, 1, 13});
  ASSERT_TRUE(other.standing);
  EXPECT_GT(other.standing->epoch, 3u);
  // Another scope has its own floor.
  EXPECT_EQ(join(records, "lir", "will/1", Lease{a, 1, 14}).standing, (Lease{a, 1, 14}));
}

TEST(LocalLeaseRecords, AStaleClaimOrReleaseChangesNothing) {
  LocalLeaseRecords records;
  const Lease held{b, 5, 10};
  ASSERT_EQ(join(records, "athena", "sweep", held).standing, held);
  EXPECT_EQ(join(records, "athena", "sweep", Lease{a, 4, 11}).standing, held);
  EXPECT_EQ(join(records, "athena", "sweep", Lease{a, 5, 11}).standing, held) << "an epoch is one holder's here";
  EXPECT_EQ(release(records, "athena", "sweep", 5).standing, held);
  EXPECT_EQ(records.read("athena", "sweep"), held);
}

// The bound counts names that stand, so names let go make room for as many as ever come.
TEST(LocalLeaseRecords, TheBoundRefusesANewNameAndReleasesMakeRoom) {
  LocalLeaseRecords records;
  for (size_t i = 0; i < LeaseSpace::max_leases; ++i) ASSERT_TRUE(join(records, "athena", std::to_string(i), Lease{a, 1, 1}).failure.empty()) << i;
  const auto refused = join(records, "athena", "one more", Lease{a, 1, 1});
  EXPECT_NE(refused.failure.find(std::to_string(LeaseSpace::max_leases)), std::string::npos) << refused.failure;
  EXPECT_FALSE(records.read("athena", "one more").has_value());
  // A name that stands is still renewed, taken over and let go at the bound.
  EXPECT_EQ(join(records, "athena", "7", Lease{b, 2, 2}).standing, (Lease{b, 2, 2}));
  ASSERT_TRUE(released(*release(records, "athena", "7", 3).standing));
  const auto taken = join(records, "athena", "one more", Lease{a, 1, 3});
  EXPECT_TRUE(taken.failure.empty()) << taken.failure;
  EXPECT_EQ(taken.standing->holder, a);
}

}  // namespace
}  // namespace dagda::lease
