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
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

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
  bool join(BenchNode& node, const std::string& name, const Lease& proposed) {
    const auto& codec = *LeaseSpace::codec();
    const auto fields = codec.head_fields(node.state);
    const auto mine = fields.clock.find(node.id);
    const Dot dot{node.id, mine == fields.clock.end() ? 1 : mine->second + 1};
    const std::optional<ExternalIdentity> identity;
    const TreePause pause;
    const MutationContext context{node.record, node.state, fields, dot, identity, store, store, 1'000'000, pause};
    const auto joined = std::make_shared<LeaseJoin>();
    auto mutation = LeaseSpace::join(name, proposed, joined)(node.state);
    try {
      mutation->edit(context);
    } catch (const JoinChangesNothing&) {
      EXPECT_EQ(*joined->head, LeaseSpace::head_of(node.state));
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
    EXPECT_EQ(*joined->head, LeaseSpace::head_of(node.state));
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
  // The lease held under `name`, none for a release.
  static std::optional<Lease> read(const BenchNode& node, const std::string& name) {
    const auto found = LeaseSpace::standing(LeaseSpace::head_of(node.state), name);
    return found && !released(*found) ? found : std::nullopt;
  }
  static uint64_t epoch_floor(const BenchNode& node) { return LeaseSpace::head_of(node.state).epoch_floor; }
  // A head made by hand, as `node`'s.
  static void set(BenchNode& node, LeaseHead head) {
    node.state = std::make_shared<LeaseHead>(std::move(head));
    node.record = test::record_after(node.record, LeaseSpace::codec()->encode_full(node.state));
  }
};

Lease release_at(uint64_t epoch) { return Lease{NodeId{}, epoch, 100}; }

// The head round-trips through the codec, genesis included: what replay depends on.
TEST(LeaseSpace, TheHeadRoundTripsThroughTheCodec) {
  Bench bench;
  auto a = bench.node(1);
  ASSERT_TRUE(bench.join(a, "work", {author(1), 1, 100}));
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
  ASSERT_TRUE(bench.join(a, "work", from_a));
  ASSERT_TRUE(bench.join(b, "work", from_b));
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
  ASSERT_TRUE(bench.join(b, "work", held));
  bench.fold(a, b);
  ASSERT_EQ(Bench::read(a, "work"), held);

  // A takes over late; B, which holds it, writes two more leases, so its head is further along
  // than A's. A re-claim at the epoch held is no grant.
  const Lease takeover{author(1), 3, 900};
  ASSERT_TRUE(bench.join(a, "work", takeover));
  EXPECT_FALSE(bench.join(b, "work", {author(2), 2, 90}));
  ASSERT_TRUE(bench.join(b, "other", {author(2), 1, 90}));
  ASSERT_TRUE(bench.join(b, "another", {author(2), 1, 80}));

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
  EXPECT_FALSE(bench.join(b, "work", {author(2), 2, 1}));
  EXPECT_EQ(b.record.hash, before);
  EXPECT_EQ(Bench::read(b, "work"), takeover);
}

// A mark above the lease's own epoch: our folds leave none above the floor, and a head is taken from
// a peer as it stands. The next grant and the release both go past what it says was reached.
TEST(LeaseSpace, AMarkAboveTheLeasesEpochBindsTheNextGrantAndTheRelease) {
  Bench bench;
  auto a = bench.node(1);
  ASSERT_TRUE(bench.join(a, "work", {author(1), 3, 100}));
  auto head = LeaseSpace::head_of(a.state);
  auto entry = *head.table.find("work");
  entry.passed = 9;
  LeaseTable::Delta write;
  write.upserts.emplace("work", entry);
  head.table.apply(write);
  Bench::set(a, head);
  ASSERT_LT(Bench::epoch_floor(a), 9u) << "the floor alone would carry it";

  auto b = a;
  ASSERT_TRUE(bench.join(a, "work", {author(2), 4, 200}));
  EXPECT_EQ(Bench::read(a, "work"), (Lease{author(2), 10, 200}));
  ASSERT_TRUE(bench.join(b, "work", release_at(4)));
  EXPECT_FALSE(Bench::read(b, "work"));
  EXPECT_GE(Bench::epoch_floor(b), 9u);
}

// Two heads that each cover the other's claim and hold their own: no order of our own commits makes
// them, and a node restored from a copy that uses its numbers again may. Neither claim stands, and
// the next grant goes past both.
TEST(LeaseSpace, ANameEachSideLetGoIsGrantedPastBoth) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  ASSERT_TRUE(bench.join(a, "work", {author(1), 5, 100}));
  ASSERT_TRUE(bench.join(b, "work", {author(2), 7, 100}));
  for (auto* node : {&a, &b}) {
    auto head = LeaseSpace::head_of(node->state);
    head.clock = {{author(1), 1}, {author(2), 1}};
    Bench::set(*node, head);
  }
  bench.fold(a, b);
  EXPECT_FALSE(Bench::read(a, "work"));
  ASSERT_TRUE(bench.join(a, "work", {author(3), 1, 200}));
  EXPECT_EQ(Bench::read(a, "work"), (Lease{author(3), 8, 200}));
}

// 4. The merge is a pure function: both reconcilers of a pair mint one commit, whatever base
// either holds; joining a record with itself changes nothing.
TEST(LeaseSpace, TheMergeIsAPureFunctionOfTheTwoHeads) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  const auto ancestor = a.state;
  ASSERT_TRUE(bench.join(a, "one", {author(1), 1, 100}));
  ASSERT_TRUE(bench.join(a, "two", {author(1), 4, 100}));
  ASSERT_TRUE(bench.join(b, "two", {author(2), 3, 50}));
  ASSERT_TRUE(bench.join(b, "three", {author(2), 1, 70}));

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
  EXPECT_FALSE(bench.join(a, "one", {author(1), 1, 100}));
  EXPECT_EQ(a.record.hash, before);
  const auto again = LeaseSpace::fold(LeaseSpace::head_of(a.state), LeaseSpace::head_of(a.state));
  EXPECT_EQ(again.table, table);
  EXPECT_EQ(again.epoch_floor, Bench::epoch_floor(a));
}

// 5. A release ends the claim it was made of, on every side, and no other: not a takeover made
// beside it, nor a claim of the name made where neither was ever seen.
TEST(LeaseSpace, AReleaseEndsTheClaimItWasMadeOfAndNoOther) {
  const Lease held{author(1), 1, 100};
  {
    Bench bench;
    auto a = bench.node(1);
    auto b = bench.node(2);
    ASSERT_TRUE(bench.join(a, "work", held));
    bench.fold(a, b);
    ASSERT_TRUE(bench.join(a, "work", release_at(2)));
    ASSERT_TRUE(bench.join(b, "other", {author(2), 1, 150}));
    bench.fold(a, b);
    for (const auto* node : {&a, &b}) EXPECT_FALSE(Bench::read(*node, "work")) << "a head that missed the release brought the lease back";
  }
  {
    Bench bench;
    auto a = bench.node(1);
    auto b = bench.node(2);
    ASSERT_TRUE(bench.join(a, "work", held));
    bench.fold(a, b);
    ASSERT_TRUE(bench.join(a, "work", release_at(2)));
    const Lease newer{author(2), 2, 300};
    ASSERT_TRUE(bench.join(b, "work", newer));
    bench.fold(a, b);
    for (const auto* node : {&a, &b}) EXPECT_EQ(Bench::read(*node, "work"), newer);
  }
  {
    Bench bench;
    auto a = bench.node(1);
    auto b = bench.node(2);
    // A claims and releases, so the name went to epoch 2 there; B, apart, is granted it at 1.
    ASSERT_TRUE(bench.join(a, "work", held));
    ASSERT_TRUE(bench.join(a, "work", release_at(2)));
    const Lease apart{author(2), 1, 150};
    ASSERT_TRUE(bench.join(b, "work", apart));
    bench.fold(a, b);
    for (const auto* node : {&a, &b}) {
      EXPECT_EQ(Bench::read(*node, "work"), apart) << "a lease still held went with the release of another";
      ASSERT_NE(Bench::entry(*node, "work"), nullptr);
      EXPECT_EQ(Bench::entry(*node, "work")->passed, 2u) << "its holder is not told that a receiver may refuse it";
    }
    // The holder's next grant is past everything the name ever had, and the mark goes.
    ASSERT_TRUE(bench.join(b, "work", {author(2), 2, 400}));
    EXPECT_EQ(Bench::read(b, "work"), (Lease{author(2), 3, 400}));
    EXPECT_EQ(Bench::entry(b, "work")->passed, 0u);
  }
}

// State is a function of what is live (discipline 4): the commit that releases a lease takes its
// entry out, and a head that missed it does not bring it back.
TEST(LeaseSpace, AReleasedLeaseLeavesTheTableAndAStaleHeadDoesNotBringItBack) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  ASSERT_TRUE(bench.join(a, "gone", {author(1), 1, 100}));
  ASSERT_TRUE(bench.join(a, "live", {author(1), 1, 100}));
  bench.fold(a, b);
  ASSERT_NE(Bench::entry(b, "gone"), nullptr);
  ASSERT_TRUE(bench.join(a, "gone", release_at(2)));
  EXPECT_EQ(Bench::entry(a, "gone"), nullptr) << "a released lease is kept";

  bench.fold(a, b);
  for (const auto* node : {&a, &b}) {
    EXPECT_EQ(Bench::entry(*node, "gone"), nullptr) << "the fold brought a dropped lease back";
    EXPECT_NE(Bench::entry(*node, "live"), nullptr);
  }
}

// However many names were ever used, the head holds what is held now, and no epoch is granted
// twice for one of them.
TEST(LeaseSpace, TheHeadDoesNotGrowWithTheNamesEverUsedAndNoEpochIsReused) {
  Bench bench;
  auto a = bench.node(1);
  ASSERT_TRUE(bench.join(a, "first", {author(1), 1, 100}));
  ASSERT_TRUE(bench.join(a, "first", release_at(2)));
  const auto size = LeaseSpace::codec()->encode_full(a.state).size();
  for (int i = 0; i < 200; ++i) {
    const auto name = "name" + std::to_string(i);
    ASSERT_TRUE(bench.join(a, name, {author(1), 1, 100}));
    const auto granted = Bench::read(a, name);
    ASSERT_TRUE(granted);
    ASSERT_TRUE(bench.join(a, name, release_at(granted->epoch + 1)));
  }
  EXPECT_EQ(LeaseSpace::codec()->encode_full(a.state).size(), size);
  // The record of "first" is long gone; a proposal at its old epoch is granted past it.
  ASSERT_TRUE(bench.join(a, "first", {author(1), 1, 100}));
  EXPECT_GT(Bench::read(a, "first")->epoch, 2u);
}

// A full table refuses a new name and says so; what it holds can be taken over and released, and a
// release makes room.
TEST(LeaseSpace, AFullTableRefusesANewNameAndNothingElse) {
  Bench bench;
  auto a = bench.node(1);
  LeaseTable::Map records;
  for (size_t i = 0; i < LeaseSpace::max_leases; ++i) {
    const auto name = "n" + std::to_string(i);
    records.emplace(name, LeaseEntry{name, Lease{author(1), 1, 100}, 0, Dot{author(1), 1}, 0});
  }
  LeaseHead full;
  full.floor = 1;
  full.clock[author(1)] = 1;
  full.table = LeaseTable(std::move(records));
  Bench::set(a, std::move(full));
  EXPECT_THROW(bench.join(a, "new", {author(1), 1, 100}), LeaseTableFull);
  EXPECT_TRUE(bench.join(a, "n7", {author(2), 2, 100}));
  EXPECT_TRUE(bench.join(a, "n7", release_at(3)));
  EXPECT_TRUE(bench.join(a, "new", {author(1), 1, 100}));
}

// The longest names fill the table by their bytes long before its count: the head that carries them
// must stay a message that can be sent, a split's sides folded together included.
TEST(LeaseSpace, TheLongestNamesFillATableByItsBytes) {
  Bench bench;
  auto a = bench.node(1);
  const auto long_name = [](size_t i) {
    auto name = std::to_string(i);
    name.resize(max_lease_name, 'x');
    return name;
  };
  LeaseTable::Map records;
  const auto fit = LeaseSpace::max_table_bytes / (LeaseSpace::entry_bytes + max_lease_name);
  for (size_t i = 0; i < fit; ++i) {
    const auto name = long_name(i);
    records.emplace(name, LeaseEntry{name, Lease{author(1), 1, 100}, 0, Dot{author(1), 1}, 1});
  }
  LeaseHead full;
  full.floor = 1;
  full.clock[author(1)] = 1;
  full.table = LeaseTable(std::move(records));
  ASSERT_LT(full.table.size(), LeaseSpace::max_leases);
  Bench::set(a, std::move(full));
  EXPECT_THROW(bench.join(a, long_name(fit), {author(1), 1, 100}), LeaseTableFull);
  // Seven sides as full as this one, against the 128 MiB a message may be.
  EXPECT_LT(LeaseSpace::codec()->encode_full(a.state).size() * 7, size_t{128} << 20);
  EXPECT_TRUE(bench.join(a, long_name(0), {author(2), 2, 100}));
  EXPECT_TRUE(bench.join(a, long_name(0), release_at(3)));
  EXPECT_TRUE(bench.join(a, long_name(fit), {author(1), 1, 100}));
}

// Two sides of a split that each hold fewer leases than the bound still fold into one head: a
// bound that fails the fold leaves the space with no way to converge (law 4).
TEST(LeaseSpace, TwoTablesUnderTheBoundFoldWhateverTheirSum) {
  const auto side = [](const std::string& prefix, const NodeId& holder) {
    LeaseTable::Map records;
    for (size_t i = 0; i < LeaseSpace::max_leases / 2 + 1; ++i) {
      auto name = prefix + std::to_string(i);
      records.emplace(name, LeaseEntry{name, Lease{holder, 1, 100}, 0, Dot{holder, 1}, 0});
    }
    LeaseHead head;
    head.floor = 1;
    head.clock[holder] = 1;
    head.table = LeaseTable(std::move(records));
    return head;
  };
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  Bench::set(a, side("a", a.id));
  Bench::set(b, side("b", b.id));
  ASSERT_NO_THROW(bench.fold(a, b));
  EXPECT_TRUE(Bench::read(a, "b0"));
  EXPECT_TRUE(Bench::read(b, "a0"));
}

// A head of the form before dots, as 0.8.x writes it: two held leases and two releases, one of
// each of that form's kinds.
LeaseHead old_head() {
  LeaseHead head;
  head.old_form = true;
  head.floor = 1;
  head.clock[author(1)] = 4;
  LeaseTable::Map records;
  records.emplace("kept", LeaseEntry{"kept", Lease{author(1), 3, 100}, 0, std::nullopt, 0});
  records.emplace("let go", LeaseEntry{"let go", Lease{author(1), 6, 100}, 0, std::nullopt, 0});
  records.emplace("released", LeaseEntry{"released", release_at(9), 0, std::nullopt, 0});
  records.emplace("swept", LeaseEntry{"swept", Lease{author(1), 12, 100}, 200, std::nullopt, 0});
  head.table = LeaseTable(std::move(records));
  return head;
}

// Replay is by hash, so a head read in the old form is written back byte for byte; the first commit
// over it writes the new one, with its releases as the floor.
TEST(LeaseSpace, AHeadOfTheOldFormReplaysAndTheNextCommitWritesTheNew) {
  const auto& codec = *LeaseSpace::codec();
  const auto payload = codec.encode_full(std::make_shared<LeaseHead>(old_head()));
  const auto decoded = codec.decode_full(payload);
  EXPECT_TRUE(LeaseSpace::head_of(decoded).old_form);
  EXPECT_EQ(LeaseSpace::head_of(decoded), old_head());
  EXPECT_EQ(codec.encode_full(decoded), payload);

  Bench bench;
  auto a = bench.node(1);
  Bench::set(a, old_head());
  EXPECT_EQ(Bench::read(a, "kept"), (Lease{author(1), 3, 100}));
  EXPECT_FALSE(Bench::read(a, "released"));
  EXPECT_FALSE(Bench::read(a, "swept"));
  ASSERT_TRUE(bench.join(a, "new", {author(1), 1, 100}));
  const auto& head = LeaseSpace::head_of(a.state);
  EXPECT_FALSE(head.old_form);
  EXPECT_EQ(head.table.size(), 3u);
  EXPECT_EQ(head.epoch_floor, 12u);
  EXPECT_EQ(Bench::read(a, "new")->epoch, 13u);
  ASSERT_NE(Bench::entry(a, "kept"), nullptr);
  EXPECT_FALSE(Bench::entry(a, "kept")->dot) << "two nodes that each gave it a dot would bring it back after a release";
}

// Two nodes each write over one old head, and one releases a lease from it: the release stands.
TEST(LeaseSpace, AReleaseOfALeaseFromTheOldFormStandsAtTheFold) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  Bench::set(a, old_head());
  Bench::set(b, old_head());
  ASSERT_TRUE(bench.join(a, "let go", release_at(7)));
  ASSERT_TRUE(bench.join(b, "from b", {author(2), 1, 100}));
  bench.fold(a, b);
  for (const auto* node : {&a, &b}) {
    EXPECT_FALSE(Bench::read(*node, "let go"));
    EXPECT_TRUE(Bench::read(*node, "kept"));
    EXPECT_TRUE(Bench::read(*node, "from b"));
  }
}

// What the codec refuses: an old form that carries what it cannot, and a delta that goes back.
TEST(LeaseSpace, TheCodecRefusesADeltaThatGoesBack) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  const auto& codec = *LeaseSpace::codec();
  const auto before = a.state;
  ASSERT_TRUE(bench.join(a, "work", {author(1), 1, 100}));
  ASSERT_TRUE(bench.join(a, "work", release_at(2)));
  EXPECT_TRUE(codec.encode_delta(before, a.state));
  EXPECT_FALSE(codec.encode_delta(a.state, before));
  // The old form over the new.
  auto older = old_head();
  auto oldest = old_head();
  older.clock[author(1)] = 5;
  const auto old_delta = codec.encode_delta(std::make_shared<LeaseHead>(oldest), std::make_shared<LeaseHead>(older));
  ASSERT_TRUE(old_delta);
  EXPECT_THROW((void)codec.apply_delta(a.state, *old_delta, nullptr), dannan::net::DecodeError);
  // A lower epoch floor.
  ASSERT_TRUE(bench.join(b, "other", {author(2), 1, 100}));
  const auto low = codec.encode_delta(before, b.state);
  ASSERT_TRUE(low);
  EXPECT_THROW((void)codec.apply_delta(a.state, *low, nullptr), dannan::net::DecodeError);
}

// What holds whatever nodes do apart and in whatever order their heads are folded. Nodes claim,
// take over and release on their own views, as LeaseKeeper does, and fold in pairs at random.
TEST(LeaseSpace, EveryOrderOfFoldsKeepsTheRules) {
  struct Grant {
    Lease lease;
    Dot dot;
  };
  const std::vector<std::string> names{"a", "b", "c"};
  size_t orders_apart = 0;
  for (uint32_t seed = 0; seed < 400; ++seed) {
    SCOPED_TRACE("seed " + std::to_string(seed));
    std::mt19937 random(seed);
    const auto pick = [&random](size_t below) { return static_cast<size_t>(random() % below); };
    Bench bench;
    std::vector<BenchNode> nodes;
    for (uint8_t id = 1; id <= 4; ++id) nodes.push_back(bench.node(id));
    std::map<std::string, std::vector<Grant>> grants;
    std::set<Dot> let_go;
    std::set<std::string> ever_released;
    // The last name is never released, so it is never without a holder once claimed.
    const auto grant = [&](BenchNode& node, const std::string& name) {
      const auto current = LeaseSpace::standing(LeaseSpace::head_of(node.state), name);
      ASSERT_TRUE(bench.join(node, name, {node.id, current ? current->epoch + 1 : 1, 1 + pick(1000)}));
      const auto* entry = Bench::entry(node, name);
      ASSERT_NE(entry, nullptr);
      ASSERT_TRUE(entry->dot);
      for (const auto& earlier : grants[name])
        ASSERT_FALSE(earlier.lease.epoch == entry->lease->epoch && earlier.lease.holder == entry->lease->holder) << "one epoch granted twice to one holder";
      grants[name].push_back({*entry->lease, *entry->dot});
    };
    for (int step = 0; step < 60; ++step) {
      auto& node = nodes[pick(nodes.size())];
      const auto& name = names[pick(names.size())];
      switch (pick(4)) {
        case 0:
        case 1:
          grant(node, name);
          break;
        case 2: {
          const auto* entry = Bench::entry(node, name);
          if (!entry || entry->lease->holder != node.id || name == names.back()) break;
          let_go.insert(*entry->dot);
          ever_released.insert(name);
          ASSERT_TRUE(bench.join(node, name, release_at(entry->lease->epoch + 1)));
          break;
        }
        default: {
          auto& other = nodes[pick(nodes.size())];
          if (&other != &node) bench.fold(node, other);
        }
      }
      if (HasFatalFailure()) return;
    }
    // Two observers take the four heads in different orders, then meet: one fold settles them.
    const auto take_all = [&](std::vector<size_t> order) {
      auto observer = nodes[order[0]];
      for (size_t i = 1; i < order.size(); ++i) {
        auto there = nodes[order[i]];
        bench.fold(observer, there);
      }
      return observer;
    };
    std::vector<size_t> order{0, 1, 2, 3};
    std::shuffle(order.begin(), order.end(), random);
    auto x = take_all(order);
    std::shuffle(order.begin(), order.end(), random);
    auto y = take_all(order);
    const auto& head_x = LeaseSpace::head_of(x.state);
    const auto& head_y = LeaseSpace::head_of(y.state);
    EXPECT_EQ(head_x.clock, head_y.clock);
    if (head_x.table != head_y.table || head_x.epoch_floor != head_y.epoch_floor) ++orders_apart;
    const auto met = LeaseSpace::fold(head_x, head_y);
    EXPECT_EQ(LeaseSpace::fold(met, head_x).table, met.table) << "the two do not settle";
    EXPECT_EQ(LeaseSpace::fold(head_y, met).table, met.table) << "the two do not settle";
    Bench::set(x, met);
    for (const auto& name : names) {
      SCOPED_TRACE("name " + name);
      const auto* entry = Bench::entry(x, name);
      if (!entry) {
        EXPECT_TRUE(grants[name].empty() || ever_released.count(name)) << "a lease nobody released is gone";
        for (const auto& earlier : grants[name]) EXPECT_LE(earlier.lease.epoch, Bench::epoch_floor(x));
        continue;
      }
      ASSERT_TRUE(entry->dot);
      EXPECT_FALSE(let_go.count(*entry->dot)) << "a release was undone";
      // A receiver may have admitted any other grant: this one is past them all, or is marked so
      // that its next grant is.
      const auto reached = std::max(entry->lease->epoch, entry->passed);
      for (const auto& earlier : grants[name]) {
        if (earlier.dot == *entry->dot) continue;
        if (entry->passed)
          EXPECT_LE(earlier.lease.epoch, reached);
        else
          EXPECT_LT(earlier.lease.epoch, entry->lease->epoch);
      }
    }
  }
  RecordProperty("orders_apart", static_cast<int>(orders_apart));
  std::cout << "folds in two orders that differed: " << orders_apart << " of 400\n";
}

}  // namespace
}  // namespace dagda::lease
