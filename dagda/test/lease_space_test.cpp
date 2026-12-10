//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Head-backed leases (D5), the lease space's merge: cases 2 to 5 of
// TODO/2026-11-23-head-backed-leases.md. Each says what the design requires. The commits
// and folds are driven by hand over the owner's codec, merge and mutation, called as
// Space's mutation path and the reconciler call them, as the register map's cases are.

#include "dagda/lease/lease_space.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "dagda/heads/space.h"
#include "dagda/heads/tree.h"
#include "dagda/lease/keeper.h"
#include "dagda/test/fixtures/heads.h"
#include "dagda/test/fixtures/lease.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace dagda::lease {
namespace {

using heads::Dot;
using heads::ExternalIdentity;
using heads::Merge;
using heads::MergeHeads;
using heads::MutationContext;
using heads::Record;
using heads::State;
using heads::TreePause;
using test::author;

// A node's head as a mutation and a reconciler see it.
struct BenchNode {
  NodeId id{};
  Record record;
  State state;
};

// Nodes over one node store (a lease space has no tree, so it is never written), each
// commit and fold made by hand: what Space's mutation path and the reconciler call of the
// owner, in their order, and nothing else.
struct Bench {
  heads::MemoryTreeNodeStore store;
  Record founded;
  State founded_state;

  Bench() {
    const auto genesis = heads::genesis_record(LeaseSpace::codec()->genesis());
    founded_state = LeaseSpace::spec("lease/test").founding(store);
    founded = test::make_record(2, genesis.hash, LeaseSpace::codec()->encode_full(founded_state));
  }

  BenchNode node(uint8_t id) const { return {author(id), founded, founded_state}; }

  // True when the join committed; false when it changed nothing and nothing was made.
  bool join(BenchNode& node, LeaseEntry entry, int64_t now_ns = 1'000'000) {
    const auto& codec = *LeaseSpace::codec();
    const auto fields = codec.head_fields(node.state);
    const auto mine = fields.clock.find(node.id);
    const Dot dot{node.id, mine == fields.clock.end() ? 1 : mine->second + 1};
    const std::optional<ExternalIdentity> identity;
    const TreePause pause;
    const MutationContext context{node.record, node.state, fields, dot, identity, store, store, now_ns, pause};
    auto mutation = LeaseSpace::join(std::move(entry))(node.state);
    try {
      mutation->edit(context);
    } catch (const JoinChangesNothing&) {
      return false;
    }
    mutation->stamp(context);
    mutation->advance_clock(context);
    mutation->apply(context);
    auto next = mutation->state();
    const auto payload = codec.encode_full(next);
    // A peer's replica takes the delta: it must replay to the same record, as the codec's
    // own delta of the two states must.
    EXPECT_EQ(codec.encode_full(codec.apply_delta(node.state, mutation->delta(), nullptr)), payload);
    const auto diffed = codec.encode_delta(node.state, next);
    EXPECT_TRUE(diffed);
    if (diffed) {
      EXPECT_EQ(codec.encode_full(codec.apply_delta(node.state, *diffed, nullptr)), payload);
    }
    node.record = test::record_after(node.record, payload);
    node.state = std::move(next);
    return true;
  }

  // What a reconciler of the pair mints: the lower hash is the primary, as MergeHeads takes
  // them. `base` is what this reconciler holds of the ancestor, and changes nothing.
  Merge::Result fold_on(const BenchNode& a, const BenchNode& b, Record& record, const std::optional<State>& base = std::nullopt) {
    const bool a_primary = a.record.hash < b.record.hash;
    const auto& primary = a_primary ? a : b;
    const auto& secondary = a_primary ? b : a;
    const TreePause pause;
    const MergeHeads pair{primary.record, secondary.record, primary.state, secondary.state, store, store, pause};
    auto result = LeaseSpace::merge()->merge(base, pair);
    if (result.state) {
      const auto& codec = *LeaseSpace::codec();
      const auto payload = codec.encode_full(result.state);
      record = test::make_record(std::max(a.record.generation, b.record.generation) + 1, primary.record.hash, payload);
      // The frame may be the delta against the primary: it replays to the same record.
      if (!result.delta.empty()) {
        EXPECT_EQ(codec.encode_full(codec.apply_delta(primary.state, result.delta, nullptr)), payload);
      }
    }
    return result;
  }

  // Both nodes take the fold.
  void fold(BenchNode& a, BenchNode& b) {
    Record record;
    const auto result = fold_on(a, b, record);
    ASSERT_TRUE(result.state) << result.why;
    a.record = b.record = record;
    a.state = b.state = result.state;
  }

  static const LeaseEntry* entry(const BenchNode& node, const std::string& name) { return LeaseSpace::head_of(node.state).table.find(name); }
  static std::optional<Lease> read(const BenchNode& node, const std::string& name) {
    const auto* found = entry(node, name);
    return found ? standing_lease(*found) : std::nullopt;
  }
};

LeaseEntry claim(const std::string& name, const Lease& lease) { return LeaseEntry{name, lease, 0}; }
LeaseEntry release(const std::string& name, const Lease& lease, uint64_t removed_unix_ms) { return LeaseEntry{name, lease, removed_unix_ms}; }

// The head round-trips through the codec, genesis included: what replay depends on.
TEST(LeaseSpace, TheHeadRoundTripsThroughTheCodec) {
  Bench bench;
  auto a = bench.node(1);
  ASSERT_TRUE(bench.join(a, claim("work", {author(1), 1, 100})));
  const auto& codec = *LeaseSpace::codec();
  const auto payload = codec.encode_full(a.state);
  const auto decoded = codec.decode_full(payload);
  EXPECT_EQ(codec.encode_full(decoded), payload);
  EXPECT_EQ(LeaseSpace::head_of(decoded), LeaseSpace::head_of(a.state));
  const auto genesis = codec.decode_full(codec.genesis());
  EXPECT_EQ(codec.head_fields(genesis).floor, 0u);
  EXPECT_EQ(codec.encode_full(genesis), codec.genesis());
  EXPECT_FALSE(codec.head_fields(a.state).root);
}

// 2. Two nodes take one vacant lease on their own views: after the fold both read one
// holder, the order's (the earlier claim within the epoch), and the other's standing is lost.
TEST(LeaseSpace, TwoTakersOfOneVacantLeaseFoldToTheOrdersHolder) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  const Lease from_a{author(1), 1, 200};
  const Lease from_b{author(2), 1, 100};
  ASSERT_TRUE(bench.join(a, claim("work", from_a)));
  ASSERT_TRUE(bench.join(b, claim("work", from_b)));
  // Each took it on its own view.
  EXPECT_EQ(Bench::read(a, "work"), from_a);
  EXPECT_EQ(Bench::read(b, "work"), from_b);
  bench.fold(a, b);
  for (const auto* node : {&a, &b}) EXPECT_EQ(Bench::read(*node, "work"), from_b);

  dannan::test::SteppedTime time;
  dannan::test::SteppedWall wall;
  test::TestMembership members_a(author(1), time);
  LeaseKeeper keeper_a(members_a, time, wall);
  test::TestMembership members_b(author(2), time);
  LeaseKeeper keeper_b(members_b, time, wall);
  EXPECT_FALSE(keeper_a.standing(from_a, Bench::read(a, "work")).holds);
  EXPECT_TRUE(keeper_b.standing(from_b, Bench::read(b, "work")).holds);
}

// 3. A takeover at epoch n+1 on A against a concurrent re-claim at epoch n on B: n+1 stands
// on both, whatever the claim times or the order the heads arrive in.
TEST(LeaseSpace, ATakeoverAtTheNextEpochBeatsAConcurrentReclaimInAnyOrder) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  const Lease held{author(2), 2, 100};
  ASSERT_TRUE(bench.join(b, claim("work", held)));
  bench.fold(a, b);
  ASSERT_EQ(Bench::read(a, "work"), held);

  // A takes over late; B re-claims at epoch n with an earlier claim time, twice, so its head
  // is further along than A's.
  const Lease takeover{author(1), 3, 900};
  ASSERT_TRUE(bench.join(a, claim("work", takeover)));
  ASSERT_TRUE(bench.join(b, claim("work", {author(2), 2, 90})));
  ASSERT_TRUE(bench.join(b, claim("work", {author(2), 2, 80})));

  // Two more nodes take the two heads in opposite orders.
  auto c = bench.node(3);
  auto d = bench.node(4);
  bench.fold(c, b);
  bench.fold(c, a);
  bench.fold(d, a);
  bench.fold(d, b);
  bench.fold(a, b);
  for (const auto* node : {&a, &b, &c, &d}) EXPECT_EQ(Bench::read(*node, "work"), takeover);

  // A re-claim at the old epoch on a node that holds n+1 changes nothing and commits nothing.
  const auto before = b.record.hash;
  EXPECT_FALSE(bench.join(b, claim("work", {author(2), 2, 1})));
  EXPECT_EQ(b.record.hash, before);
  EXPECT_EQ(Bench::read(b, "work"), takeover);
}

// 4. The merge is a pure function: both reconcilers of a pair mint one commit, whatever base
// either holds; joining a record with itself changes nothing.
TEST(LeaseSpace, TheMergeIsAPureFunctionOfTheTwoHeads) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  const auto ancestor = a.state;
  ASSERT_TRUE(bench.join(a, claim("one", {author(1), 1, 100})));
  ASSERT_TRUE(bench.join(a, claim("two", {author(1), 4, 100})));
  ASSERT_TRUE(bench.join(b, claim("two", {author(2), 3, 50})));
  ASSERT_TRUE(bench.join(b, claim("three", {author(2), 1, 70})));

  Record on_a;
  Record on_b;
  Record with_base;
  ASSERT_TRUE(bench.fold_on(a, b, on_a).state);
  ASSERT_TRUE(bench.fold_on(b, a, on_b).state);
  ASSERT_TRUE(bench.fold_on(a, b, with_base, ancestor).state);
  EXPECT_EQ(on_a.hash, on_b.hash);
  EXPECT_EQ(on_a.hash, with_base.hash);
  EXPECT_EQ(on_a.payload, on_b.payload);

  // The fold's table is the table merge of the two, every name kept.
  bench.fold(a, b);
  const auto& table = LeaseSpace::head_of(a.state).table;
  EXPECT_EQ(table.size(), 3u);
  EXPECT_EQ(Bench::read(a, "two"), (Lease{author(1), 4, 100}));

  // Joining what is held again: nothing changes, nothing is committed.
  const auto before = a.record.hash;
  EXPECT_FALSE(bench.join(a, claim("one", {author(1), 1, 100})));
  EXPECT_EQ(a.record.hash, before);
  EXPECT_EQ(LeaseTable::merge(static_cast<const LeaseTable*>(nullptr), table, table), table);
}

// 5. A release (a tombstone) folds against an older claim and wins; against a newer epoch,
// claimed after it, it loses.
TEST(LeaseSpace, AReleaseBeatsAnOlderClaimAndLosesToANewerEpoch) {
  const Lease held{author(1), 1, 100};
  {
    Bench bench;
    auto a = bench.node(1);
    auto b = bench.node(2);
    // A claims and releases; B, concurrently and on its own view, claims at the same epoch
    // later: below A's in the lease order.
    ASSERT_TRUE(bench.join(a, claim("work", held)));
    ASSERT_TRUE(bench.join(a, release("work", held, 200)));
    EXPECT_FALSE(Bench::read(a, "work"));
    ASSERT_TRUE(bench.join(b, claim("work", {author(2), 1, 150})));
    bench.fold(a, b);
    for (const auto* node : {&a, &b}) {
      EXPECT_FALSE(Bench::read(*node, "work"));
      const auto* entry = Bench::entry(*node, "work");
      ASSERT_NE(entry, nullptr);
      EXPECT_NE(entry->removed_unix_ms, 0u) << "the tombstone is kept";
    }
  }
  {
    Bench bench;
    auto a = bench.node(1);
    auto b = bench.node(2);
    ASSERT_TRUE(bench.join(a, claim("work", held)));
    bench.fold(a, b);
    ASSERT_TRUE(bench.join(a, release("work", held, 200)));
    const Lease newer{author(2), 2, 300};
    ASSERT_TRUE(bench.join(b, claim("work", newer)));
    bench.fold(a, b);
    for (const auto* node : {&a, &b}) EXPECT_EQ(Bench::read(*node, "work"), newer);
  }
}

// A tombstone past its retention is swept by the next commit; a live record never is.
TEST(LeaseSpace, ACommitSweepsTombstonesPastTheirRetention) {
  Bench bench;
  auto a = bench.node(1);
  ASSERT_TRUE(bench.join(a, claim("live", {author(1), 1, 100})));
  ASSERT_TRUE(bench.join(a, release("gone", {author(1), 1, 100}, 1'000)));
  const auto retention_ms = static_cast<int64_t>(std::chrono::milliseconds(LeaseEntryTraits::retention).count());
  const int64_t past = (1'000 + retention_ms + 1) * 1'000'000;
  ASSERT_TRUE(bench.join(a, claim("other", {author(1), 1, 100}), past));
  EXPECT_EQ(Bench::entry(a, "gone"), nullptr);
  EXPECT_NE(Bench::entry(a, "live"), nullptr);
}

// State is a function of what is live (discipline 4): a released lease leaves the table once its
// release is past the retention, and a head that missed that does not bring it back.
TEST(LeaseSpace, AReleasedLeaseLeavesTheTableAndAStaleHeadDoesNotBringItBack) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  const uint64_t released_ms = 1'000;
  ASSERT_TRUE(bench.join(a, claim("gone", {author(1), 1, 100})));
  ASSERT_TRUE(bench.join(a, claim("gone", {NodeId{}, 2, released_ms})));
  bench.fold(a, b);
  ASSERT_NE(Bench::entry(b, "gone"), nullptr);

  const auto retention_ms = static_cast<int64_t>(std::chrono::milliseconds(LeaseEntryTraits::retention).count());
  const int64_t past = (static_cast<int64_t>(released_ms) + retention_ms + 1) * 1'000'000;
  ASSERT_TRUE(bench.join(a, claim("live", {author(1), 1, 100}), past));
  EXPECT_EQ(Bench::entry(a, "gone"), nullptr) << "a released lease is kept for good";
  EXPECT_NE(Bench::entry(a, "live"), nullptr);

  bench.fold(a, b);
  for (const auto* node : {&a, &b}) {
    EXPECT_EQ(Bench::entry(*node, "gone"), nullptr) << "the fold brought a dropped lease back";
    EXPECT_NE(Bench::entry(*node, "live"), nullptr);
  }
}

// Two sides of a split that each hold fewer leases than the bound still fold into one head: a
// bound that fails the fold leaves the space with no way to converge (law 4).
TEST(LeaseSpace, TwoTablesUnderTheBoundFoldWhateverTheirSum) {
  const auto side = [](const std::string& prefix, const NodeId& holder) {
    LeaseTable::Map records;
    for (uint32_t i = 0; i < LeaseEntryTraits::max_records / 2 + 1; ++i) {
      auto name = prefix + std::to_string(i);
      records.emplace(name, claim(name, {holder, 1, 100}));
    }
    auto head = std::make_shared<LeaseHead>();
    head->floor = 1;
    head->clock[holder] = 1;
    head->table = LeaseTable(std::move(records));
    return head;
  };
  Bench bench;
  const auto& codec = *LeaseSpace::codec();
  auto a = bench.node(1);
  auto b = bench.node(2);
  a.state = side("a", a.id);
  a.record = test::record_after(a.record, codec.encode_full(a.state));
  b.state = side("b", b.id);
  b.record = test::record_after(b.record, codec.encode_full(b.state));
  ASSERT_NO_THROW(bench.fold(a, b));
  EXPECT_TRUE(Bench::read(a, "b0"));
  EXPECT_TRUE(Bench::read(b, "a0"));
}

}  // namespace
}  // namespace dagda::lease
