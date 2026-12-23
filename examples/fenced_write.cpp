//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A register write fenced by the writer's lease epoch, on two real nodes on loopback.
//
// The register map's conditions name a key's version, not another key's value, and they are
// checked on the committing node's view. So the pattern is: a fence register beside the data,
// holding the lease of the last writer. A holder
//   1. checks that its lease still stands (Context::Leases::standing);
//   2. reads the fence as its node holds it, and stops if a higher epoch has written there
//      (lease::fence);
//   3. commits the fence (its own lease, on condition the fence is still the register it read)
//      and its data in one commit, all or nothing. The data carries the epoch too.
//
// What that guarantees: on the committing node's view, the data is written only by a holder
// whose lease stood there and whose epoch is not below the fence's, and a fence that moved
// between the read and the commit refuses the whole commit. A reader can check the epoch the
// data carries against the lease record it holds.
//
// What it does not: it is not a cluster-wide compare-and-set. A stale holder on a node whose
// view has not yet received the newer lease and fence passes all three checks there, and when
// the heads fold, each key goes to the greater (stamp, node id), not the higher epoch, so its
// data can stand over the newer holder's, which is then lost. A reader whose lease record is
// newer refuses that data by its epoch; it cannot get the overwritten write back.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "dagda/context.h"
#include "dagda/lease/fence.h"
#include "dagda/lease/lease.h"
#include "dagda/test/fixtures/cluster.h"

namespace {

using dagda::Context;
using dagda::heads::Register;
using dagda::heads::RegisterExpect;
using dagda::heads::RegisterOp;
using dagda::heads::SpaceId;
using dagda::lease::Acquisition;
using dagda::lease::Lease;

constexpr std::chrono::milliseconds deadline{10000};
constexpr std::chrono::milliseconds settle{30000};
const std::string scope = "example";
const std::string lease_name = "writer";
// The fence: the lease of the last writer, in the same space as the data it guards.
const std::string fence_key = "fence/writer";

dagda::store::Bytes encode_lease(const Lease& lease) {
  dannan::net::Writer out;
  dagda::lease::encode(out, lease);
  return out.take();
}

std::optional<Lease> fence_lease(const std::optional<Register>& fence) {
  if (!fence || fence->tombstone) return std::nullopt;
  dannan::net::Reader in(fence->value);
  const auto lease = dagda::lease::decode_lease(in);
  in.finish();
  return lease;
}

// The data's value: the writer's epoch, then the text.
dagda::store::Bytes stamped(uint64_t epoch, std::string_view text) {
  dannan::net::Writer out;
  out.u64(epoch);
  out.raw({reinterpret_cast<const uint8_t*>(text.data()), text.size()});
  return out.take();
}
uint64_t epoch_of(const Register& data) {
  dannan::net::Reader in(data.value);
  return in.u64();
}
std::string text_of(const Register& data) { return std::string(data.value.begin() + 8, data.value.end()); }

SpaceId open_space(dagda::test::ClusterNode& node) {
  const auto opened = node.api().registers().open("example/fenced", Context::Registers::defaults(), deadline);
  EXPECT_TRUE(opened.opened) << opened.why;
  // A space just opened has no decoded head until a read or a commit stands on one.
  EXPECT_TRUE(node.api().heads().read(opened.space, dagda::HeadRead::converged, deadline).view);
  return opened.space;
}

// The fence as this node holds it, tombstone included: what the commit's condition names.
dagda::RegisterRead read_fence(Context& api, const SpaceId& space) { return api.registers().get_register(space, fence_key, deadline); }

// Step 3: the fence takes the writer's lease, on condition it is still the register `read` found
// (or still absent), and the data rides in the same commit: both are written, or neither.
dagda::RegisterEvidence commit_fenced(Context& api, const SpaceId& space, const Lease& mine, const dagda::RegisterRead& read, const std::string& key,
                                      std::string_view text) {
  const auto expect = read.value ? RegisterExpect::at(read.value->version()) : RegisterExpect::absent();
  return api.registers().commit(space, {RegisterOp::put(fence_key, encode_lease(mine), {}, {}, expect), RegisterOp::put(key, stamped(mine.epoch, text))},
                                deadline);
}

struct Fenced {
  bool written = false;
  std::string why;
};

// The three steps.
Fenced fenced_write(Context& api, const SpaceId& space, const Lease& mine, const std::string& key, std::string_view text) {
  const auto standing = api.leases().standing(scope, lease_name, mine);
  if (!standing.holds) return {false, "lease: " + standing.why};
  const auto read = read_fence(api, space);
  if (!read.finished) return {false, "fence: " + read.why};
  const auto admitted = dagda::lease::fence(fence_lease(read.value), mine.epoch);
  if (!admitted.admitted) return {false, "fence: " + admitted.why};
  const auto written = commit_fenced(api, space, mine, read, key, text);
  if (!written.mutation.finished) return {false, "commit: " + written.mutation.why};
  return {true, admitted.why};
}

// Whether `api`'s view comes to hold a fence written at `epoch`, converged reads bringing it along.
bool holds_fence(Context& api, const SpaceId& space, uint64_t epoch) {
  return dagda::test::wait_until(
      [&] {
        (void)api.heads().read(space, dagda::HeadRead::converged, deadline);
        const auto fence = fence_lease(read_fence(api, space).value);
        return fence && fence->epoch == epoch;
      },
      settle);
}

TEST(Example, FencedWrite) {
  dagda::test::Cluster cluster;
  dagda::test::ClusterNodeOptions options;
  // A short absence window, so the takeover below comes soon after a is gone.
  options.leases.absence = std::chrono::milliseconds(500);
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  // A lease needs a majority of the members: with a gone, b takes it over with c.
  cluster.add("c", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto space = open_space(a);
  ASSERT_EQ(open_space(b), space);

  // a takes the lease at epoch 1 and writes under it.
  const auto first = a.api().leases().acquire(scope, lease_name, deadline);
  ASSERT_EQ(first.outcome, Acquisition::Outcome::taken) << first.why;
  ASSERT_TRUE(first.lease);
  const auto from_a = fenced_write(a.api(), space, *first.lease, "data", "from a");
  ASSERT_TRUE(from_a.written) << from_a.why;

  // The condition: a commit naming a fence version this node no longer holds is refused whole,
  // and its data is not written.
  const auto read = read_fence(a.api(), space);
  ASSERT_TRUE(read.value);
  ASSERT_TRUE(commit_fenced(a.api(), space, *first.lease, read, "data", "again").mutation.finished);
  const auto stale = commit_fenced(a.api(), space, *first.lease, read, "data", "never");
  EXPECT_FALSE(stale.mutation.finished);
  ASSERT_TRUE(stale.conflict);
  EXPECT_EQ(*stale.conflict, fence_key);
  EXPECT_EQ(text_of(*a.api().registers().get(space, "data", deadline).value), "again");
  ASSERT_TRUE(holds_fence(b.api(), space, 1)) << "b never held a's fence";

  // a goes. Once it has been absent past the window, b takes the lease at epoch 2 and writes.
  a.stop();
  ASSERT_TRUE(cluster.dead_to(b, a.id()));
  Acquisition takeover;
  ASSERT_TRUE(dagda::test::wait_until(
      [&] {
        takeover = b.api().leases().acquire(scope, lease_name, deadline);
        return takeover.outcome == Acquisition::Outcome::taken;
      },
      settle))
      << takeover.why;
  ASSERT_EQ(takeover.lease->epoch, first.lease->epoch + 1);
  const auto from_b = fenced_write(b.api(), space, *takeover.lease, "data", "from b");
  ASSERT_TRUE(from_b.written) << from_b.why;

  // a comes back still holding its epoch 1 lease. Once its view holds b's lease and fence, its
  // write is refused by its standing, and, had it skipped that check, by the fence.
  a.start();
  ASSERT_TRUE(cluster.converged());
  ASSERT_EQ(open_space(a), space);
  ASSERT_TRUE(dagda::test::wait_until([&] { return a.api().leases().read(scope, lease_name) == takeover.lease; }, settle));
  ASSERT_TRUE(holds_fence(a.api(), space, 2));
  const auto refused = fenced_write(a.api(), space, *first.lease, "data", "stale");
  EXPECT_FALSE(refused.written);
  EXPECT_FALSE(dagda::lease::fence(fence_lease(read_fence(a.api(), space).value), first.lease->epoch).admitted);

  // A reader checks the epoch the data carries against the lease record its node holds.
  const auto data = a.api().registers().get(space, "data", deadline);
  ASSERT_TRUE(data.value);
  EXPECT_EQ(text_of(*data.value), "from b");
  EXPECT_TRUE(dagda::lease::fence(a.api().leases().read(scope, lease_name), epoch_of(*data.value)).admitted);
}

}  // namespace
