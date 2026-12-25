//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The register map (D6), the cases of TODO/2026-11-20-register-map.md in its order. Each
// says what the design requires. The merges are driven by hand over one node store, the
// owner's interfaces called exactly as Space and the reconciler call them; a commit's
// refusal, its claims and its outcome go through a real Space.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "dagda/heads/node_pack.h"
#include "dagda/heads/register_map.h"
#include "dagda/heads/space.h"
#include "dagda/test/fixtures/heads.h"
#include "dagda/test/fixtures/heads_space.h"
#include "dannan/encoding/base.h"

namespace dagda::heads {
namespace {

using namespace std::chrono_literals;
using dannan::sched::Budget;
using dannan::sched::Cursor;
using dannan::sched::Stop;
using test::author;
using test::fake_object;

Bytes text(std::string_view value) { return Bytes(value.begin(), value.end()); }

// A space whose concurrent writes resolve to the later one, asked for by name.
RegisterOptions later_write_wins() {
  RegisterOptions options;
  options.form.concurrent = ConcurrentRule::later_write_wins;
  return options;
}

RegisterOptions windowed(std::chrono::milliseconds window) {
  RegisterOptions options;
  options.form.tombstones = TombstonePolicy::within(window);
  return options;
}

RegisterOptions never_reused() {
  RegisterOptions options;
  options.form.tombstones = TombstonePolicy::never();
  options.form.tombstone_wins = true;
  return options;
}

// A node's head as a mutation and a reconciler see it.
struct BenchNode {
  NodeId id{};
  // Its author chain: the id unless a case gives it another, as a node that lost its disk has.
  NodeId chain{};
  Record record;
  State state;
  SpaceView view() const { return {record.generation, 0, record.hash, state, {}}; }
};

// Nodes over one node store, each commit and fold made by hand: what Space's mutation path
// and the reconciler call of the owner, in their order, and nothing else.
struct Bench {
  dannan::test::SteppedWall wall;
  dannan::test::SteppedTime time;
  MemoryTreeNodeStore own_store;
  // Its own, or another bench's: two nodes with their own clocks over one store.
  MemoryTreeNodeStore& store;
  RegisterMap map;
  Record founded;
  State founded_state;
  Bytes last_delta;  // the last commit's, as a peer would take it
  // What every holder is known to have (MutationContext::covered); none: not known, so no
  // keep-both tombstone is swept.
  std::optional<HeadClock> covered;
  // The host's identity the next commits carry (Space::mutate's), as a host's retry does; none by default.
  std::optional<ExternalIdentity> identity;

  explicit Bench(RegisterOptions options = {}, MemoryTreeNodeStore* shared = nullptr)
      : store(shared ? *shared : own_store), map(std::move(options), wall, time) {
    const auto genesis = genesis_record(map.codec()->genesis());
    founded_state = map.spec("test/registers").founding(store);
    founded = test::make_record(2, genesis.hash, map.codec()->encode_full(founded_state));
  }

  BenchNode node(uint8_t id) const { return {author(id), author(id), founded, founded_state}; }
  // The same node after losing its disk: its node id, a fresh author chain, the founding head.
  BenchNode node(uint8_t id, uint8_t chain) const { return {author(id), author(chain), founded, founded_state}; }

  RegisterWritten commit(BenchNode& node, std::vector<RegisterOp> ops) { return commit_with(map, node, std::move(ops)); }

  // A commit through another map over the same heads: a node that opened the space with other options.
  RegisterWritten commit_with(const RegisterMap& through, BenchNode& node, std::vector<RegisterOp> ops) {
    auto written = std::make_shared<RegisterWritten>();
    return run(through, node, through.mutation(std::move(ops), written), written);
  }

  // The owner's reform, through `through`: a full record, so no delta to replay.
  void reform(const RegisterMap& through, BenchNode& node) { (void)run(through, node, through.reform(), std::make_shared<RegisterWritten>()); }

  RegisterWritten run(const RegisterMap& through, BenchNode& node, const MutationFactory& factory, const std::shared_ptr<RegisterWritten>& written) {
    const auto fields = through.codec()->head_fields(node.state);
    const auto mine = fields.clock.find(node.chain);
    const Dot dot{node.chain, mine == fields.clock.end() ? 1 : mine->second + 1};
    const TreePause pause;
    const MutationContext context{node.record, node.state, fields, dot, identity, store, store, through.now(), pause, node.id, covered ? &*covered : nullptr};
    auto mutation = factory(node.state);
    mutation->edit(context);
    mutation->stamp(context);
    mutation->advance_clock(context);
    mutation->apply(context);
    auto next = mutation->state();
    const auto payload = through.codec()->encode_full(next);
    last_delta = mutation->delta();
    // A peer's replica takes the delta: it must replay to the same record. None: the record whole.
    if (!last_delta.empty()) {
      EXPECT_EQ(through.codec()->encode_full(through.codec()->apply_delta(node.state, last_delta, &store)), payload);
    }
    node.record = test::record_after(node.record, payload);
    node.state = std::move(next);
    return *written;
  }

  // What a reconciler of the pair mints, writing through `nodes`: the lower hash is the
  // primary, as MergeHeads takes them.
  Merge::Result fold_on(const BenchNode& a, const BenchNode& b, TreeNodeStore& nodes, Record& record, bool fork = false) const {
    const bool a_primary = a.record.hash < b.record.hash;
    const auto& primary = a_primary ? a : b;
    const auto& secondary = a_primary ? b : a;
    const TreePause pause;
    const MergeHeads heads{primary.record, secondary.record, primary.state, secondary.state, nodes, nodes, pause, fork};
    auto result = map.merge()->merge(std::nullopt, heads);
    if (result.state)
      record = test::make_record(std::max(a.record.generation, b.record.generation) + 1, primary.record.hash, map.codec()->encode_full(result.state));
    return result;
  }

  // Both nodes take the fold.
  Merge::Result fold(BenchNode& a, BenchNode& b) {
    Record record;
    auto result = fold_on(a, b, store, record);
    EXPECT_TRUE(result.state) << result.why;
    a.record = b.record = record;
    a.state = b.state = result.state;
    return result;
  }

  std::optional<Register> get(const BenchNode& node, std::string_view key) { return map.get(node.view(), key, store); }
  std::optional<Register> get_register(const BenchNode& node, std::string_view key) { return map.get_register(node.view(), key, store); }
  // What the tree holds, expired or not.
  std::optional<Register> held(const BenchNode& node, std::string_view key) { return map.tree().lookup(*RegisterMap::head_of(node.state).root, key, store); }
  uint64_t leaves(const BenchNode& node) { return map.tree().stats(*RegisterMap::head_of(node.state).root, store).leaves; }
};

// One node's space, founded, its commits through Space.
struct MapBed {
  test::SpaceBed bed;
  RegisterMap map;
  std::unique_ptr<Space> space;

  explicit MapBed(RegisterOptions options = {}) : map(std::move(options), bed.wall, bed.bed.time) {
    bed.spec = map.spec("test/registers");
    bed.bed.codec = map.codec();
    space = bed.open();
    const auto writer = bed.store.factory()();
    const auto state = bed.spec.founding(*writer);
    test::commit_record(space->replica(), test::make_record(2, bed.bed.genesis().hash, map.codec()->encode_full(state)));
  }

  SpaceView view() { return space->local(); }
  std::optional<Register> get(std::string_view key) {
    const auto reader = bed.store.factory()();
    return map.get(view(), key, *reader);
  }
};

// ---- The merge ----------------------------------------------------------------

// 1. Two writes to one key on two nodes: after the fold, both hold the greater (stamp, node id).
TEST(HeadsRegisterMap, TwoWritesToOneKeyFoldToTheGreaterOnBothNodes) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  const auto from_a = bench.commit(a, {RegisterOp::put("k", text("from a"))}).versions.at("k");
  const auto from_b = bench.commit(b, {RegisterOp::put("k", text("from b"))}).versions.at("k");
  const auto greater = std::max(from_a, from_b);
  bench.fold(a, b);
  for (const auto* node : {&a, &b}) {
    const auto held = bench.get(*node, "k");
    ASSERT_TRUE(held);
    EXPECT_EQ(held->version(), greater);
    EXPECT_EQ(held->value, text(greater == from_a ? "from a" : "from b"));
  }
}

// 2. A remove wins against a concurrent older write, and loses to a newer one.
TEST(HeadsRegisterMap, ARemoveWinsAgainstAnOlderWriteAndLosesToANewerOne) {
  {
    Bench bench;
    auto a = bench.node(1);
    auto b = bench.node(2);
    (void)bench.commit(a, {RegisterOp::put("x", text("x"))});
    const auto removed = bench.commit(a, {RegisterOp::remove("k")}).versions.at("k");
    const auto written = bench.commit(b, {RegisterOp::put("k", text("older"))}).versions.at("k");
    ASSERT_LT(written, removed);
    bench.fold(a, b);
    EXPECT_FALSE(bench.get(a, "k"));
    const auto tombstone = bench.get_register(b, "k");
    ASSERT_TRUE(tombstone);
    EXPECT_TRUE(tombstone->tombstone);
  }
  {
    Bench bench;
    auto a = bench.node(1);
    auto b = bench.node(2);
    const auto removed = bench.commit(a, {RegisterOp::remove("k")}).versions.at("k");
    (void)bench.commit(b, {RegisterOp::put("y", text("y"))});
    const auto written = bench.commit(b, {RegisterOp::put("k", text("newer"))}).versions.at("k");
    ASSERT_LT(removed, written);
    bench.fold(a, b);
    for (const auto* node : {&a, &b}) {
      const auto held = bench.get(*node, "k");
      ASSERT_TRUE(held);
      EXPECT_EQ(held->value, text("newer"));
    }
  }
}

// 3. The merge is a pure function of the two heads: both reconcilers of one pair mint the
// same commit, whichever way round they are handed it, and no base is read.
TEST(HeadsRegisterMap, BothReconcilersOfOnePairMintTheSameCommit) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  (void)bench.commit(a, {RegisterOp::put("k1", text("a1")), RegisterOp::put("k2", text("a2"), {fake_object(1)})});
  (void)bench.commit(b, {RegisterOp::put("k1", text("b1"))});
  (void)bench.commit(b, {RegisterOp::put("k3", text("b3")), RegisterOp::remove("k2")});
  EXPECT_FALSE(bench.map.merge()->reads_base());

  MemoryTreeNodeStore one = bench.store;
  MemoryTreeNodeStore other = bench.store;
  Record first;
  Record second;
  const auto result = bench.fold_on(a, b, one, first);
  (void)bench.fold_on(b, a, other, second);
  ASSERT_TRUE(result.state) << result.why;
  EXPECT_EQ(first.hash, second.hash);

  // Its delta on the primary replays to the same record.
  const auto& primary = a.record.hash < b.record.hash ? a : b;
  ASSERT_FALSE(result.delta.empty());
  EXPECT_EQ(bench.map.codec()->encode_full(bench.map.codec()->apply_delta(primary.state, result.delta, &one)),
            Bytes(first.payload.begin(), first.payload.end()));
}

// 4. Disjoint keys from two branches are both kept.
TEST(HeadsRegisterMap, DisjointKeysFromTwoBranchesAreBothKept) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  (void)bench.commit(a, {RegisterOp::put("a/1", text("one"))});
  (void)bench.commit(b, {RegisterOp::put("b/1", text("two"))});
  bench.fold(a, b);
  EXPECT_EQ(bench.get(a, "a/1")->value, text("one"));
  EXPECT_EQ(bench.get(a, "b/1")->value, text("two"));
}

// The order's tie: equal (stamp, node id) with different bytes cannot come from one node.
// Should it, a later-write-wins space's merge takes the lexically greater bytes,
// deterministically, and counts it. (A keep-both space keeps both: test 14.)
TEST(HeadsRegisterMap, AnEqualOrderWithOtherBytesTakesTheGreaterBytesAndIsAConflict) {
  Bench bench(later_write_wins());
  auto a = bench.node(1);
  auto again = bench.node(1);
  const auto one = bench.commit(a, {RegisterOp::put("k", text("aaa"))}).versions.at("k");
  const auto two = bench.commit(again, {RegisterOp::put("k", text("zzz"))}).versions.at("k");
  ASSERT_EQ(one, two);
  const auto result = bench.fold(a, again);
  EXPECT_EQ(result.conflicts_created, 1U);
  EXPECT_EQ(bench.get(a, "k")->value, text("zzz"));
}

// ---- Lamport --------------------------------------------------------------------

// 5. A node's next stamp is above every stamp in its parent's map, so a write after a fold
// beats everything it saw.
TEST(HeadsRegisterMap, AWriteAfterAFoldIsAboveEveryStampItSaw) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  for (int i = 0; i < 3; ++i) (void)bench.commit(a, {RegisterOp::put("k1", text("a" + std::to_string(i)))});
  (void)bench.commit(b, {RegisterOp::put("k2", text("b"))});
  bench.fold(a, b);

  uint64_t highest = 0;
  bench.map.tree().walk(*RegisterMap::head_of(b.state).root, bench.store,
                        [&](const std::string&, const Register& value) { highest = std::max(highest, value.stamp); });
  const auto next = bench.commit(b, {RegisterOp::put("k1", text("b after"))}).versions.at("k1");
  EXPECT_GT(next.stamp, highest);
  EXPECT_EQ(bench.get(b, "k1")->value, text("b after"));
}

// ---- Tombstones -------------------------------------------------------------------

// 6. Under a window: a tombstone past the window is dropped by the next mutation, never by a
// merge, and a fold with a branch still holding the old write does not revive it inside it.
TEST(HeadsRegisterMap, AWindowedTombstoneIsDroppedByAMutationAndNeverByAMerge) {
  Bench bench(windowed(1h));
  auto a = bench.node(1);
  (void)bench.commit(a, {RegisterOp::put("k", text("old"))});
  auto b = a;
  b.id = b.chain = author(2);
  (void)bench.commit(a, {RegisterOp::remove("k")});

  bench.wall.advance(30min);
  (void)bench.commit(a, {RegisterOp::put("other", text("o"))});
  ASSERT_EQ(bench.leaves(a), 1U);
  ASSERT_TRUE(bench.get_register(a, "k"));
  EXPECT_TRUE(bench.get_register(a, "k")->tombstone);

  bench.fold(a, b);
  EXPECT_FALSE(bench.get(a, "k"));
  EXPECT_FALSE(bench.get(b, "k"));

  // Past the window, a merge still keeps it.
  auto c = bench.node(3);
  (void)bench.commit(c, {RegisterOp::put("c", text("c"))});
  bench.wall.advance(2h);
  bench.fold(a, c);
  ASSERT_TRUE(bench.held(a, "k"));
  EXPECT_TRUE(bench.held(a, "k")->tombstone);

  // The next mutation touching its leaf drops it, once every holder is known to have the remove
  // (the default is keep-both, whose tombstones wait for that).
  bench.covered = bench.map.codec()->head_fields(a.state).clock;
  (void)bench.commit(a, {RegisterOp::put("another", text("x"))});
  EXPECT_FALSE(bench.held(a, "k"));
}

// 7. Under "never": a tombstone is kept across any number of mutations, however old.
TEST(HeadsRegisterMap, UnderNeverATombstoneIsKeptAcrossMutations) {
  RegisterOptions options;
  options.form.tombstones = TombstonePolicy::never();
  Bench bench(options);
  auto a = bench.node(1);
  (void)bench.commit(a, {RegisterOp::put("k", text("v"))});
  (void)bench.commit(a, {RegisterOp::remove("k")});
  for (int i = 0; i < 6; ++i) {
    bench.wall.advance(24h * 400);
    (void)bench.commit(a, {RegisterOp::put("n" + std::to_string(i), text("x"))});
  }
  ASSERT_EQ(bench.leaves(a), 1U);
  ASSERT_TRUE(bench.get_register(a, "k"));
  EXPECT_TRUE(bench.get_register(a, "k")->tombstone);
}

// ---- Expiry ---------------------------------------------------------------------

// 8. A key past its expiry reads as absent with no commit of its own, and the next mutation
// touching its leaf removes it.
TEST(HeadsRegisterMap, AnExpiredKeyReadsAbsentAndTheNextMutationOnItsLeafRemovesIt) {
  Bench bench;
  auto a = bench.node(1);
  (void)bench.commit(a, {RegisterOp::put("k", text("brief"), {}, bench.map.now() + 1'000'000'000), RegisterOp::put("near", text("n"))});
  ASSERT_TRUE(bench.get(a, "k"));
  const auto before = a.record.hash;

  bench.wall.advance(2s);
  EXPECT_FALSE(bench.get(a, "k"));
  EXPECT_FALSE(bench.get_register(a, "k"));
  EXPECT_EQ(a.record.hash, before);
  EXPECT_TRUE(bench.held(a, "k"));

  (void)bench.commit(a, {RegisterOp::put("other", text("o"))});
  ASSERT_EQ(bench.leaves(a), 1U);
  EXPECT_FALSE(bench.held(a, "k"));
  EXPECT_TRUE(bench.get(a, "near"));
}

// ---- The conditional write ----------------------------------------------------------

// 9. With `expect` matching, the write commits, and the outcome names the new version.
TEST(HeadsRegisterMap, AMatchingExpectCommits) {
  MapBed bed;
  const auto first = bed.map.commit(*bed.space, {RegisterOp::put("k", text("one"))});
  ASSERT_EQ(first.outcome.kind, CommitOutcome::Kind::committed);
  const auto version = first.written.at("k");
  EXPECT_EQ(version.node, bed.bed.self);
  EXPECT_EQ(bed.get("k")->version(), version);

  const auto second = bed.map.commit(*bed.space, {RegisterOp::put("k", text("two"), {}, {}, RegisterExpect::at(version))});
  EXPECT_EQ(second.outcome.kind, CommitOutcome::Kind::committed);
  EXPECT_EQ(bed.get("k")->value, text("two"));
  EXPECT_EQ(bed.get("k")->version(), second.written.at("k"));
  EXPECT_GT(second.written.at("k"), version);
}

// 10. With `expect` stale, the write is refused with a conflict and nothing commits.
TEST(HeadsRegisterMap, AStaleExpectIsRefusedAndNothingCommits) {
  MapBed bed;
  const auto stale = bed.map.commit(*bed.space, {RegisterOp::put("k", text("one"))}).written.at("k");
  (void)bed.map.commit(*bed.space, {RegisterOp::put("k", text("two"))});
  const auto head = bed.space->replica().committed().hash;
  EXPECT_THROW((void)bed.map.commit(*bed.space, {RegisterOp::put("other", text("o")), RegisterOp::put("k", text("three"), {}, {}, RegisterExpect::at(stale))}),
               RegisterConflict);
  EXPECT_EQ(bed.space->replica().committed().hash, head);
  EXPECT_EQ(bed.get("k")->value, text("two"));
  EXPECT_FALSE(bed.get("other"));
}

// 11. With `expect` absent and the key present, the write is refused.
TEST(HeadsRegisterMap, ExpectingAbsentOfAPresentKeyIsRefused) {
  MapBed bed;
  (void)bed.map.commit(*bed.space, {RegisterOp::put("k", text("one"))});
  const auto head = bed.space->replica().committed().hash;
  try {
    (void)bed.map.commit(*bed.space, {RegisterOp::put("k", text("two"), {}, {}, RegisterExpect::absent())});
    ADD_FAILURE() << "a write expecting absent over a present key commits";
  } catch (const RegisterConflict& conflict) {
    EXPECT_EQ(conflict.key(), "k");
    ASSERT_TRUE(conflict.found());
    EXPECT_EQ(conflict.found()->value, text("one"));
  }
  EXPECT_EQ(bed.space->replica().committed().hash, head);
}

// 12. Two nodes each pass their check at once: after the fold the greater order wins. Stated,
// not prevented: the check is against each node's own view.
TEST(HeadsRegisterMap, TwoNodesPassingTheirChecksAtOnceFoldByOrder) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  const auto read = bench.commit(a, {RegisterOp::put("k", text("base"))}).versions.at("k");
  bench.fold(a, b);
  const auto from_a = bench.commit(a, {RegisterOp::put("k", text("a"), {}, {}, RegisterExpect::at(read))}).versions.at("k");
  const auto from_b = bench.commit(b, {RegisterOp::put("k", text("b"), {}, {}, RegisterExpect::at(read))}).versions.at("k");
  bench.fold(a, b);
  const auto greater = std::max(from_a, from_b);
  EXPECT_EQ(bench.get(a, "k")->version(), greater);
  EXPECT_EQ(bench.get(b, "k")->version(), greater);
}

// ---- Reads ----------------------------------------------------------------------

// 13. get of an absent key, a tombstone and an expired key are all absent; a missing tree node
// fails rather than reading as absent.
TEST(HeadsRegisterMap, AbsentTombstonedAndExpiredReadAbsentAndAMissingNodeFails) {
  Bench bench;
  auto a = bench.node(1);
  (void)bench.commit(a, {RegisterOp::put("gone", text("g")), RegisterOp::put("brief", text("b"), {}, bench.map.now() + 1'000'000)});
  (void)bench.commit(a, {RegisterOp::remove("gone")});
  bench.wall.advance(1s);
  EXPECT_FALSE(bench.get(a, "never"));
  EXPECT_FALSE(bench.get(a, "gone"));
  EXPECT_FALSE(bench.get(a, "brief"));

  const MemoryTreeNodeStore empty;
  EXPECT_THROW((void)bench.map.get(a.view(), "never", empty), DecodeError);
  Budget budget;
  EXPECT_THROW((void)bench.map.list(a.view(), "", {}, budget, empty), DecodeError);
}

// 14. list by prefix over pages equals one walk of the same view, and nothing outside the prefix.
TEST(HeadsRegisterMap, AListByPrefixOverPagesEqualsOneWalk) {
  Bench bench;
  auto a = bench.node(1);
  std::vector<RegisterOp> ops;
  for (int i = 0; i < 300; ++i) ops.push_back(RegisterOp::put("p/" + std::to_string(i), text(std::to_string(i))));
  for (int i = 0; i < 20; ++i) ops.push_back(RegisterOp::put("q/" + std::to_string(i), text("q")));
  ops.push_back(RegisterOp::put("o", text("before the prefix")));
  ops.push_back(RegisterOp::put("p/brief", text("b"), {}, bench.map.now() + 1'000'000));
  (void)bench.commit(a, std::move(ops));
  (void)bench.commit(a, {RegisterOp::remove("p/7")});
  bench.wall.advance(1s);

  std::vector<std::pair<std::string, Register>> walked;
  bench.map.tree().for_each_with_prefix(*RegisterMap::head_of(a.state).root, bench.store, "p/", [&](const std::string& key, const Register& value) {
    if (!value.tombstone && !bench.map.expired(value)) walked.emplace_back(key, value);
  });
  ASSERT_EQ(walked.size(), 299U);

  std::vector<std::pair<std::string, Register>> paged;
  Cursor<std::string> cursor;
  size_t pages = 0;
  for (;;) {
    Budget budget;
    budget.operations(7);
    auto page = bench.map.list(a.view(), "p/", cursor, budget, bench.store);
    ++pages;
    for (auto& item : page.items) {
      EXPECT_TRUE(item.first.starts_with("p/"));
      paged.push_back(std::move(item));
    }
    if (page.complete()) break;
    EXPECT_EQ(page.stopped, Stop::budget);
    cursor = page.next;
    ASSERT_LT(pages, 1000U);
  }
  EXPECT_GT(pages, 1U);
  EXPECT_EQ(paged, walked);
}

// ---- The stamp seam ---------------------------------------------------------------

// 15. The stamp kind is recorded in the space's head, and a node opening it with another kind,
// or other options, is refused.
TEST(HeadsRegisterMap, TheOptionsAreRecordedInTheHeadAndAnotherOpeningIsRefused) {
  MapBed bed;
  EXPECT_EQ(RegisterMap::head_of(bed.view()).form, bed.map.options().form);
  EXPECT_EQ(RegisterMap::head_of(bed.view()).form.stamp, StampKind::lamport);
  EXPECT_FALSE(bed.map.refusal(bed.view()));

  // An HLC space with no clock to stamp by: refused at open, with its reason.
  RegisterOptions hlc;
  hlc.form.stamp = StampKind::hlc;
  EXPECT_THROW((void)RegisterMap(hlc, bed.bed.wall, bed.bed.bed.time), RegisterRefused);

  // Other options over this head.
  const RegisterMap other(never_reused(), bed.bed.wall, bed.bed.bed.time);
  ASSERT_TRUE(other.refusal(bed.view()));
  const auto reader = bed.bed.store.factory()();
  EXPECT_THROW((void)other.get(bed.view(), "k", *reader), RegisterRefused);
  EXPECT_THROW((void)other.commit(*bed.space, {RegisterOp::put("k", text("v"))}), RegisterRefused);

  // A head recording another stamp kind.
  auto recorded = std::make_shared<RegisterHead>(RegisterMap::head_of(bed.view()));
  recorded->form.stamp = StampKind::hlc;
  test::commit_record(bed.space->replica(), test::record_after(bed.space->replica().committed(), bed.map.codec()->encode_full(recorded)));
  const auto why = bed.map.refusal(bed.view());
  ASSERT_TRUE(why);
  EXPECT_NE(why->find("stamp=hlc"), std::string::npos);
  EXPECT_THROW((void)bed.map.commit(*bed.space, {RegisterOp::put("k", text("v"))}), RegisterRefused);
}

// ---- The users' additions ------------------------------------------------------------

// 16. Tombstone wins: a remove on A and a newer write on B; after the fold, a tombstone on both.
TEST(HeadsRegisterMap, UnderTombstoneWinsARemoveBeatsANewerWrite) {
  Bench bench(never_reused());
  auto a = bench.node(1);
  auto b = bench.node(2);
  const auto removed = bench.commit(a, {RegisterOp::remove("k")}).versions.at("k");
  (void)bench.commit(b, {RegisterOp::put("x", text("x"))});
  const auto written = bench.commit(b, {RegisterOp::put("k", text("newer"))}).versions.at("k");
  ASSERT_LT(removed, written);
  bench.fold(a, b);
  for (const auto* node : {&a, &b}) {
    EXPECT_FALSE(bench.get(*node, "k"));
    ASSERT_TRUE(bench.get_register(*node, "k"));
    EXPECT_TRUE(bench.get_register(*node, "k")->tombstone);
  }
}

// 17. Under never with tombstone wins a removed key is never written again on this node's view,
// and expecting it absent fails against its tombstone; get_register tells it from never-written.
TEST(HeadsRegisterMap, UnderNeverWithTombstoneWinsARemovedKeyIsNotReused) {
  Bench bench(never_reused());
  auto a = bench.node(1);
  (void)bench.commit(a, {RegisterOp::put("k", text("v"))});
  (void)bench.commit(a, {RegisterOp::remove("k")});
  EXPECT_THROW((void)bench.commit(a, {RegisterOp::put("k", text("again"))}), RegisterConflict);
  EXPECT_THROW((void)bench.commit(a, {RegisterOp::put("k", text("again"), {}, {}, RegisterExpect::absent())}), RegisterConflict);
  EXPECT_FALSE(bench.get(a, "k"));
  ASSERT_TRUE(bench.get_register(a, "k"));
  EXPECT_TRUE(bench.get_register(a, "k")->tombstone);
  EXPECT_FALSE(bench.get_register(a, "never"));

  // Under a window a removed key may be written again, and reads as absent to `expect`.
  Bench windowed_bench;
  auto w = windowed_bench.node(1);
  (void)windowed_bench.commit(w, {RegisterOp::put("k", text("v"))});
  (void)windowed_bench.commit(w, {RegisterOp::remove("k")});
  EXPECT_NO_THROW((void)windowed_bench.commit(w, {RegisterOp::put("k", text("again"), {}, {}, RegisterExpect::absent())}));
  EXPECT_EQ(windowed_bench.get(w, "k")->value, text("again"));
}

// 18. A branch older than the window: in a later-write-wins space it revives a removed key, a
// stated limit, as such a node is also past Dannan's forget and rejoins as new. In a keep-both
// space it does not: the node that removed the key has seen the old write's dot, so the merge
// knows the write as superseded, not as one it never saw.
TEST(HeadsRegisterMap, ABranchOlderThanTheWindowRevivesARemovedKey) {
  for (const bool keep : {false, true}) {
    auto options = windowed(1h);
    if (!keep) options.form.concurrent = ConcurrentRule::later_write_wins;
    Bench bench(options);
    auto a = bench.node(1);
    (void)bench.commit(a, {RegisterOp::put("k", text("old"))});
    auto away = a;
    away.id = away.chain = author(2);
    (void)bench.commit(a, {RegisterOp::remove("k")});
    bench.wall.advance(2h);
    // Every holder present has the remove, so keep-both sweeps it too: the away node is a branch
    // older than the window, not a member counted (retired, or past Dannan's forget).
    bench.covered = bench.map.codec()->head_fields(a.state).clock;
    (void)bench.commit(a, {RegisterOp::put("other", text("o"))});
    ASSERT_FALSE(bench.held(a, "k")) << keep;
    bench.fold(a, away);
    if (keep) {
      EXPECT_FALSE(bench.held(a, "k")) << "a write the remover had seen came back";
      EXPECT_EQ(RegisterMap::head_of(a.state).unsettled, 0U);
      continue;
    }
    ASSERT_TRUE(bench.get(a, "k"));
    EXPECT_EQ(bench.get(a, "k")->value, text("old"));
  }
}

// 19. The keys a commit or a fold changed are listed with both sides, and nothing else.
TEST(HeadsRegisterMap, ChangedListsWhatACommitOrAFoldChangedWithBothSides) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  (void)bench.commit(a, {RegisterOp::put("x", text("x")), RegisterOp::put("y", text("y")), RegisterOp::put("z", text("z"))});
  const auto before = a.view();
  (void)bench.commit(a, {RegisterOp::put("y", text("y2")), RegisterOp::remove("z")});
  const auto after = a.view();

  Budget budget;
  const auto page = bench.map.changed(before, after, "", {}, budget, bench.store);
  ASSERT_TRUE(page.complete());
  ASSERT_EQ(page.items.size(), 2U);
  EXPECT_EQ(page.items[0].key, "y");
  EXPECT_EQ(page.items[0].before->value, text("y"));
  EXPECT_EQ(page.items[0].after->value, text("y2"));
  EXPECT_EQ(page.items[1].key, "z");
  EXPECT_EQ(page.items[1].before->value, text("z"));
  EXPECT_TRUE(page.items[1].after->tombstone);

  // Bounded to the prefix, and paged.
  Budget one;
  one.operations(1);
  const auto first = bench.map.changed(before, after, "", {}, one, bench.store);
  ASSERT_EQ(first.items.size(), 1U);
  EXPECT_EQ(first.stopped, Stop::budget);
  Budget rest;
  const auto second = bench.map.changed(before, after, "", first.next, rest, bench.store);
  ASSERT_EQ(second.items.size(), 1U);
  EXPECT_EQ(second.items[0].key, "z");
  Budget bounded;
  EXPECT_EQ(bench.map.changed(before, after, "z", {}, bounded, bench.store).items.size(), 1U);

  // A fold: only what the other branch brought.
  (void)bench.commit(b, {RegisterOp::put("w", text("w"))});
  const auto unfolded = a.view();
  bench.fold(a, b);
  Budget folded;
  const auto fold_page = bench.map.changed(unfolded, a.view(), "", {}, folded, bench.store);
  ASSERT_EQ(fold_page.items.size(), 1U);
  EXPECT_EQ(fold_page.items[0].key, "w");
  EXPECT_FALSE(fold_page.items[0].before);
  EXPECT_EQ(fold_page.items[0].after->value, text("w"));
}

// 20. An object named by a register, superseded on another node and folded, is no longer named
// by the head, and one still named is. (The collector's half, on a node, the head's named objects
// answered by the register spaces' provider: NodeMaintenance.TheRegisterSpacesAnswerWhatTheirHeadsName.)
TEST(HeadsRegisterMap, AnObjectNoRegisterNamesIsNoLongerReachable) {
  Bench bench;
  auto a = bench.node(1);
  const auto superseded = fake_object(1);
  const auto kept = fake_object(2);
  const auto replacement = fake_object(3);
  (void)bench.commit(a, {RegisterOp::put("k", text("v"), {superseded}), RegisterOp::put("kept", text("v"), {kept})});
  auto b = a;
  b.id = b.chain = author(2);
  (void)bench.commit(b, {RegisterOp::put("k", text("v2"), {replacement})});
  bench.fold(a, b);
  EXPECT_EQ(bench.map.named_objects(a.view(), bench.store), (std::vector<ObjectId>{std::min(kept, replacement), std::max(kept, replacement)}));

  // A commit claims what its registers name under its dot.
  MapBed bed;
  bed.bed.barrier.here.insert(superseded);
  const auto commit = bed.map.commit(*bed.space, {RegisterOp::put("k", text("v"), {superseded})});
  EXPECT_EQ(commit.outcome.claims.data, std::vector<ObjectId>{superseded});
}

// 21. A register naming 4,096 refs round-trips and its leaf stays small; the value and refs
// bounds are refused at put.
TEST(HeadsRegisterMap, FourThousandRefsRoundTripAndTheBoundsAreRefusedAtPut) {
  Bench bench;
  auto a = bench.node(1);
  std::vector<ObjectId> refs;
  for (uint64_t i = 0; i < RegisterMap::refs_max; ++i) refs.push_back(fake_object(1000 + i));
  (void)bench.commit(a, {RegisterOp::put("k", text("many"), refs)});
  const auto held = bench.get(a, "k");
  ASSERT_TRUE(held);
  EXPECT_EQ(held->refs, refs);
  const auto root = *RegisterMap::head_of(a.state).root;
  ASSERT_EQ(bench.leaves(a), 1U);
  const auto leaf = bench.store.get(root);
  ASSERT_TRUE(leaf);
  EXPECT_LT(leaf->size(), 256U);

  EXPECT_NO_THROW((void)RegisterOp::put("k", Bytes(RegisterMap::value_max_bytes, 1)));
  EXPECT_THROW((void)RegisterOp::put("k", Bytes(RegisterMap::value_max_bytes + 1, 1)), std::invalid_argument);
  refs.push_back(fake_object(1));
  EXPECT_THROW((void)RegisterOp::put("k", text("v"), refs), std::invalid_argument);
}

// 21a. A peer's register whose child sequence is longer than its count, or whose levels do
// not descend, is a decode error: the read stops at the count, fetching nothing past it.
TEST(HeadsRegisterMap, AChildSequencePastItsCountOrNotDescendingIsRefused) {
  Bench bench;
  auto a = bench.node(1);
  std::vector<ObjectId> refs;
  for (uint64_t i = 0; i < 20; ++i) refs.push_back(fake_object(500 + i));
  (void)bench.commit(a, {RegisterOp::put("k", text("v"), refs)});
  const auto held = bench.held(a, "k");
  ASSERT_TRUE(held);
  ASSERT_EQ(held->refs, refs);
  // The sequence's root is the last node it puts. Its nodes are the register form's:
  // a child record is the object's id.
  const auto children = bench.map.tree().references(*held).children;
  ASSERT_FALSE(children.empty());
  const auto sequence = children.back();
  const std::array<uint8_t, 4> leaf_magic{'R', 'G', 'X', '1'};
  const std::array<uint8_t, 4> branch_magic{'R', 'G', 'Y', '1'};
  const auto leaf_of = [&](size_t from, size_t count) {
    dannan::net::Writer writer;
    writer.raw(leaf_magic);
    writer.u32(static_cast<uint32_t>(count));
    for (size_t i = from; i < from + count; ++i) writer.fixed(refs[i].bytes);
    return writer.take();
  };
  const auto branch_of = [&](uint8_t level, const std::vector<ObjectId>& nodes) {
    dannan::net::Writer writer;
    writer.raw(branch_magic);
    writer.u8(level);
    writer.u32(static_cast<uint32_t>(nodes.size()));
    for (const auto& node : nodes) {
      writer.fixed(node.bytes);
      writer.u64(1);
    }
    return writer.take();
  };
  // What a read asks of the store.
  struct Asking final : TreeNodeStore {
    explicit Asking(const MemoryTreeNodeStore& base) : inner(base) {}
    ObjectId put(std::span<const uint8_t>) override { throw std::logic_error("read only"); }
    std::optional<Bytes> get(const ObjectId& id) const override {
      asked.push_back(id);
      return inner.get(id);
    }
    const MemoryTreeNodeStore& inner;
    mutable std::vector<ObjectId> asked;
  };

  // Nineteen records, then one, then one more: twenty-one under a count of twenty.
  const auto head = bench.store.put(leaf_of(0, 19));
  const auto last = bench.store.put(leaf_of(19, 1));
  const auto beyond = bench.store.put(leaf_of(0, 1));
  bench.store.put_at(sequence, branch_of(1, {head, last, beyond}));
  Asking asking(bench.store);
  EXPECT_THROW((void)bench.map.get_register(a.view(), "k", asking), DecodeError);
  EXPECT_EQ(std::count(asking.asked.begin(), asking.asked.end(), beyond), 0);

  // The right twenty, the levels not descending: level 1 under level 1.
  const auto lower = bench.store.put(branch_of(1, {head, last}));
  bench.store.put_at(sequence, branch_of(1, {lower}));
  EXPECT_THROW((void)bench.get_register(a, "k"), DecodeError);
  // A node naming itself.
  bench.store.put_at(sequence, branch_of(1, {sequence}));
  EXPECT_THROW((void)bench.get_register(a, "k"), DecodeError);

  // Rebuilt as a well-formed two-level sequence, the same twenty read back.
  bench.store.put_at(sequence, branch_of(1, {head, last}));
  const auto read = bench.get_register(a, "k");
  ASSERT_TRUE(read);
  EXPECT_EQ(read->refs, refs);
}

// ---- The HLC stamp (going public, 0.5.0) -------------------------------------------------

// A durable ceiling held in memory, for a clock the case owns.
struct MemoryCeiling final : dannan::contract::HlcCeiling {
  uint64_t value = 0;
  uint64_t load() override { return value; }
  void raise(uint64_t unix_ms) override { value = unix_ms; }
};

// One node's hybrid clock on a wall the case moves.
struct NodeClock {
  dannan::test::SteppedWall wall;
  dannan::test::SteppedTime time;
  MemoryCeiling ceiling;
  dannan::contract::HybridClock clock;
  explicit NodeClock(uint64_t start_ms) : wall(start_ms), clock(wall, ceiling, std::chrono::seconds(5)) {}
};

RegisterOptions hlc_options(dannan::contract::HlcClock& clock) {
  RegisterOptions options;
  options.form.stamp = StampKind::hlc;
  options.hlc = &clock;
  return options;
}

// 22. A commit stamped beyond the bound is refused at acceptance, with the reason, and admitted
// once this node's wall has caught up: the head is judged by its highest stamp, never in the
// merge.
TEST(HeadsRegisterMap, ACommitStampedBeyondTheBoundIsRefusedAtAcceptance) {
  constexpr uint64_t start = 1793700000000ull;
  NodeClock ahead(start + 60'000);
  NodeClock here(start);
  Bench on_a(hlc_options(ahead.clock));
  auto a = on_a.node(1);
  (void)on_a.commit(a, {RegisterOp::put("k", text("from the future"))});
  const auto stamp = RegisterMap::head_of(a.state).lamport;
  EXPECT_GE(dannan::contract::HlcStamp{stamp}.unix_ms(), start + 60'000);

  const RegisterMap at_b(hlc_options(here.clock), here.wall, here.time);
  const auto spec = at_b.spec("test/registers");
  ASSERT_TRUE(spec.admit) << "an HLC space admits a peer's head";
  const auto refused = spec.admit(a.state, author(1));
  ASSERT_TRUE(refused);
  EXPECT_NE(refused->find("ahead"), std::string::npos) << *refused;
  // Nothing was merged into this clock by the refusal.
  EXPECT_LT(here.clock.now().unix_ms(), start + 60'000);

  here.wall.advance(std::chrono::milliseconds(60'000));
  EXPECT_FALSE(spec.admit(a.state, author(1)));
  // A Lamport space admits everything: it has no clock to judge by.
  EXPECT_FALSE(RegisterMap::spec("test/lamport", {}, here.wall, here.time).admit);
}

// 23. A node whose clock is out of bounds against its peers refuses a mutation with that
// reason, never waiting, and admits no peer's head meanwhile.
TEST(HeadsRegisterMap, ANodeOutOfBoundsRefusesAMutationAndAdmitsNothing) {
  NodeClock here(1793700000000ull);
  Bench bench(hlc_options(here.clock));
  auto a = bench.node(1);
  auto peer = bench.node(2);
  (void)bench.commit(peer, {RegisterOp::put("k", text("v"))});
  here.clock.set_out_of_bounds(true);
  EXPECT_THROW((void)bench.commit(a, {RegisterOp::put("k", text("w"))}), dannan::contract::ClockOutOfBounds);
  const auto refused = bench.map.spec("test/registers").admit(peer.state, author(2));
  ASSERT_TRUE(refused);
  EXPECT_NE(refused->find("self_out_of_bounds"), std::string::npos) << *refused;
  here.clock.set_out_of_bounds(false);
  EXPECT_FALSE(bench.map.spec("test/registers").admit(peer.state, author(2)));
  EXPECT_NO_THROW((void)bench.commit(a, {RegisterOp::put("k", text("w"))}));
}

// 24. A write after admitting a peer's head is above every stamp in it, though this node's own
// wall is behind: admission moved the clock, and a stamp is kept above the parent's highest.
TEST(HeadsRegisterMap, AWriteAfterAdmittingAPeersHeadIsAboveIt) {
  constexpr uint64_t start = 1793700000000ull;
  NodeClock on_a(start + 3'000);
  NodeClock on_b(start);
  Bench a_bench(hlc_options(on_a.clock));
  Bench b_bench(hlc_options(on_b.clock), &a_bench.store);
  auto a = a_bench.node(1);
  (void)a_bench.commit(a, {RegisterOp::put("k", text("from a"))});
  const auto a_stamp = RegisterMap::head_of(a.state).lamport;
  ASSERT_FALSE(b_bench.map.spec("test/registers").admit(a.state, author(1)));
  auto b = b_bench.node(2);
  b.record = a.record;
  b.state = a.state;
  const auto written = b_bench.commit(b, {RegisterOp::put("k", text("from b"))}).versions.at("k");
  EXPECT_GT(written.stamp, a_stamp);
  const auto held = b_bench.map.get(b.view(), "k", b_bench.store);
  ASSERT_TRUE(held);
  EXPECT_EQ(held->value, text("from b"));
  // A Lamport parent's highest stamp still bounds an HLC write from below.
  EXPECT_GT(written.stamp, RegisterMap::head_of(b_bench.founded_state).lamport);
}

// Space::admit runs the owner's judgement on the head a hash names, and admits what it cannot
// materialise, leaving acceptance to refuse it.
TEST(HeadsRegisterMap, ASpaceAdmitsByItsOwnersJudgement) {
  NodeClock here(1793700000000ull);
  MapBed bed(hlc_options(here.clock));
  // The founding carries no stamp, so there is nothing to judge until a write.
  EXPECT_FALSE(bed.space->admit(bed.space->replica().committed().hash, author(9)));
  (void)bed.map.commit(*bed.space, {RegisterOp::put("k", text("v"))});
  const auto committed = bed.space->replica().committed();
  EXPECT_FALSE(bed.space->admit(committed.hash, author(9)));
  here.clock.set_out_of_bounds(true);
  EXPECT_TRUE(bed.space->admit(committed.hash, author(9)));
  Hash256 unknown{};
  unknown.bytes.fill(0x5a);
  EXPECT_FALSE(bed.space->admit(unknown, author(9)));
}

// ---- The future stamp (TODO/2026-12-13-future-stamp.md, item 2) -----------------

constexpr uint64_t year_ms = 365ull * 24 * 3600 * 1000;

// The owner's status pairs, as the node publishes them under "heads.<space>.".
uint64_t status_of(const SpaceSpec& spec, std::string_view key) {
  EXPECT_TRUE(spec.status) << "a register space reports its stamp status";
  if (!spec.status) return ~0ull;
  for (const auto& [name, value] : spec.status())
    if (name == key) return value;
  ADD_FAILURE() << "no status key " << key;
  return ~0ull;
}

RegisterOptions logged_hlc_options(dannan::contract::HlcClock& clock, const std::shared_ptr<dannan::test::RecordingSink>& sink) {
  auto options = hlc_options(clock);
  options.logger = dannan::status::ScopedLogger(sink, "dagda.registers");
  return options;
}

// 25. (Design test 1.) A stored head a year ahead, a right clock, one commit: refused with
// RegisterStampAhead naming the space, the distance and the way out, and nothing written. Every
// peer would refuse the head the commit would have made.
TEST(HeadsRegisterMap, ACommitOnAHeadStampedAYearAheadIsRefused) {
  constexpr uint64_t start = 1793700000000ull;
  NodeClock fast(start + year_ms);
  NodeClock here(start);
  Bench fast_bench(hlc_options(fast.clock));
  Bench right(hlc_options(here.clock), &fast_bench.store);
  auto a = fast_bench.node(1);
  (void)fast_bench.commit(a, {RegisterOp::put("k", text("from the future"))});
  ASSERT_TRUE(right.map.spec("test/registers").admit(a.state, author(1))) << "a peer refuses the head ahead";

  auto b = right.node(2);
  b.record = a.record;
  b.state = a.state;
  const auto before = b.record;
  try {
    (void)right.commit(b, {RegisterOp::put("k", text("now"))});
    FAIL() << "a commit on a head a year ahead is refused";
  } catch (const RegisterStampAhead& refused) {
    EXPECT_EQ(refused.space(), "test/registers");
    EXPECT_GE(refused.ahead(), std::chrono::milliseconds(year_ms));
    const std::string what = refused.what();
    EXPECT_NE(what.find("test/registers"), std::string::npos) << what;
    EXPECT_NE(what.find("dagda-restamp"), std::string::npos) << what;
  }
  EXPECT_EQ(b.record.hash, before.hash);
  EXPECT_EQ(b.record.generation, before.generation);
  EXPECT_EQ(right.get(b, "k")->value, text("from the future"));
}

// A host builds and catches the refusal across the library's boundary: the type is exported, as
// every error Dagda throws is (it was not, its export lost beside keep-both's FormNotRead).
TEST(HeadsRegisterMap, AHostBuildsAndCatchesAStampAheadRefusal) {
  try {
    throw RegisterStampAhead("test/registers", std::chrono::milliseconds(9'000), std::chrono::milliseconds(5'000));
  } catch (const std::runtime_error& refused) {
    const auto* ahead = dynamic_cast<const RegisterStampAhead*>(&refused);
    ASSERT_NE(ahead, nullptr);
    EXPECT_EQ(ahead->space(), "test/registers");
    EXPECT_EQ(ahead->ahead(), std::chrono::milliseconds(9'000));
  }
}

// 26. (Design test 6.) A head a few seconds past the bound, through a real Space: the commit that
// made it stands, the next commits are refused with one error line between them, status says how
// far and how many; once the wall passes the head, one info line, status back to 0, and commits
// go on without the tool.
TEST(HeadsRegisterMap, AHeadAFewSecondsAheadClearsWhenTheWallPassesIt) {
  constexpr uint64_t start = 1793700000000ull;
  NodeClock fast(start + 8'000);
  auto sink = std::make_shared<dannan::test::RecordingSink>();
  MapBed bed(logged_hlc_options(fast.clock, sink));
  const auto spec = bed.map.spec("test/registers");
  EXPECT_EQ(status_of(spec, "stamp_ahead_ms"), 0u);

  (void)bed.map.commit(*bed.space, {RegisterOp::put("k", text("fast"))});
  const auto generation = bed.space->replica().committed().generation;
  EXPECT_EQ(status_of(spec, "stamp_ahead_ms"), 8'000u);
  EXPECT_THROW((void)bed.map.commit(*bed.space, {RegisterOp::put("k", text("one"))}), RegisterStampAhead);
  EXPECT_THROW((void)bed.map.commit(*bed.space, {RegisterOp::put("k", text("two"))}), RegisterStampAhead);
  EXPECT_EQ(bed.space->replica().committed().generation, generation) << "nothing written";
  EXPECT_EQ(status_of(spec, "stamp_ahead_refusals"), 2u);
  EXPECT_EQ(sink->count(dannan::status::LogLevel::error, "test/registers"), 1u) << sink->text();
  EXPECT_EQ(sink->count(dannan::status::LogLevel::info, "test/registers"), 0u) << sink->text();

  bed.bed.wall.advance(std::chrono::milliseconds(8'000));
  EXPECT_EQ(status_of(spec, "stamp_ahead_ms"), 0u);
  EXPECT_NO_THROW((void)bed.map.commit(*bed.space, {RegisterOp::put("k", text("caught up"))}));
  EXPECT_EQ(bed.get("k")->value, text("caught up"));
  EXPECT_EQ(sink->count(dannan::status::LogLevel::error, "test/registers"), 1u) << sink->text();
  EXPECT_EQ(sink->count(dannan::status::LogLevel::info, "test/registers"), 1u) << sink->text();
}

// 27. A space opened with its head already ahead says so at open, before any commit: an operator
// sees it on start.
TEST(HeadsRegisterMap, ASpaceOpenedWithItsHeadAheadSaysSoAtOpen) {
  constexpr uint64_t start = 1793700000000ull;
  NodeClock fast(start + 60'000);
  MapBed bed(hlc_options(fast.clock));
  (void)bed.map.commit(*bed.space, {RegisterOp::put("k", text("fast"))});

  NodeClock here(start);
  auto sink = std::make_shared<dannan::test::RecordingSink>();
  const RegisterMap reopened(logged_hlc_options(here.clock, sink), bed.bed.wall, bed.bed.bed.time);
  bed.space.reset();
  bed.bed.spec = reopened.spec("test/registers");
  bed.space = bed.bed.open();
  EXPECT_EQ(sink->count(dannan::status::LogLevel::error, "test/registers"), 1u) << sink->text();
  EXPECT_EQ(status_of(bed.bed.spec, "stamp_ahead_ms"), 60'000u);
}

// 28. (Design test 8.) A Lamport space is never refused, whatever its stamps: they are counts,
// not wall time.
TEST(HeadsRegisterMap, ALamportSpaceIsNeverRefusedForItsStamps) {
  Bench bench;
  auto a = bench.node(1);
  (void)bench.commit(a, {RegisterOp::put("k", text("v"))});
  auto head = std::make_shared<RegisterHead>(RegisterMap::head_of(a.state));
  head->lamport = dannan::contract::HlcStamp::of(bench.wall.unix_ms() + year_ms, 0).value;
  a.state = head;
  EXPECT_NO_THROW((void)bench.commit(a, {RegisterOp::put("k", text("w"))}));
  EXPECT_FALSE(bench.map.spec("test/registers").status) << "a Lamport space has no stamp status";
}

// ---- The restamp record (dagda-restamp, TODO/2026-12-13-future-stamp.md) ------------

RegisterRestamp restamp_of(uint8_t seed, uint64_t at_ms) {
  RegisterRestamp restamp;
  restamp.rewrote.bytes.fill(seed);
  restamp.at_ms = at_ms;
  return restamp;
}

// A head carrying a restamp, as the tool leaves it.
void mark_restamped(BenchNode& node, const RegisterRestamp& restamp) {
  auto head = std::make_shared<RegisterHead>(RegisterMap::head_of(node.state));
  head->restamp = restamp;
  node.state = head;
}

// 29. A head the tool never touched encodes as it did before the record existed; one it rewrote
// carries the record after it, and decodes back to it.
TEST(HeadsRegisterMap, ARestampRecordTrailsTheHeadAndAnUnmarkedHeadIsUnchanged) {
  Bench bench;
  auto a = bench.node(1);
  (void)bench.commit(a, {RegisterOp::put("k", text("v"))});
  const auto plain = bench.map.codec()->encode_full(a.state);
  EXPECT_FALSE(RegisterMap::head_of(bench.map.codec()->decode_full(plain)).restamp);
  mark_restamped(a, restamp_of(7, 1'700'000'000'000));
  const auto marked = bench.map.codec()->encode_full(a.state);
  ASSERT_EQ(marked.size(), plain.size() + 40);
  EXPECT_TRUE(std::equal(plain.begin(), plain.end(), marked.begin())) << "the record only trails the head";
  EXPECT_EQ(RegisterMap::head_of(bench.map.codec()->decode_full(marked)).restamp, restamp_of(7, 1'700'000'000'000));
  auto torn = marked;
  torn.pop_back();
  EXPECT_THROW((void)bench.map.codec()->decode_full(torn), std::exception) << "a torn record is refused, not read as none";
}

// 30. Every later commit keeps the record, and a peer replaying the commit's delta keeps it too
// (Bench::commit checks the replay is the same head).
TEST(HeadsRegisterMap, ACommitAfterARestampKeepsTheRecord) {
  Bench bench;
  auto a = bench.node(1);
  (void)bench.commit(a, {RegisterOp::put("k", text("v"))});
  mark_restamped(a, restamp_of(3, 42));
  (void)bench.commit(a, {RegisterOp::put("k", text("w"))});
  (void)bench.commit(a, {RegisterOp::remove("k")});
  EXPECT_EQ(RegisterMap::head_of(a.state).restamp, restamp_of(3, 42));
}

// 31. A fold keeps the record whichever side carries it, so a peer still holding the rewritten
// head can recognise any descendant of the restamp.
TEST(HeadsRegisterMap, AFoldKeepsTheRestampRecordOfEitherSide) {
  for (const bool on_a : {true, false}) {
    Bench bench;
    auto a = bench.node(1);
    auto b = bench.node(2);
    (void)bench.commit(a, {RegisterOp::put("k", text("from a"))});
    (void)bench.commit(b, {RegisterOp::put("j", text("from b"))});
    mark_restamped(on_a ? a : b, restamp_of(9, 5));
    bench.fold(a, b);
    EXPECT_EQ(RegisterMap::head_of(a.state).restamp, restamp_of(9, 5)) << (on_a ? "on a" : "on b");
  }
}

// A head of the given registers, built by hand so each stamp is exact.
State head_of_registers(const Bench& bench, const std::map<std::string, uint64_t>& stamps, uint8_t writer = 1) {
  Tree<Register>::Entries entries;
  for (const auto& [key, stamp] : stamps) {
    Register value;
    value.value = text(key);
    value.stamp = stamp;
    value.node = author(writer);
    entries[key] = value;
  }
  auto head = std::make_shared<RegisterHead>(RegisterMap::head_of(bench.founded_state));
  head->root = bench.map.tree().build(entries, bench.store);
  for (const auto& [key, stamp] : stamps) head->lamport = std::max(head->lamport, stamp);
  return head;
}

std::map<std::string, Register> registers_of(const Bench& bench, const State& state) {
  std::map<std::string, Register> out;
  bench.map.tree().for_each_with_prefix(*RegisterMap::head_of(state).root, bench.store, "",
                                        [&](const std::string& key, const Register& value) { out[key] = value; });
  return out;
}

constexpr uint64_t restamp_start = 1793700000000ull;
uint64_t stamp_at(uint64_t ms, uint64_t logical) { return (ms << 16) | logical; }

// 32. (Design test 3.) Register order is kept across the rewrite: three registers ahead at
// distinct stamps and two at or below --at keep their pairwise order, the kept ones their
// stamps, and the mapped ones start just above the highest kept stamp in --at's millisecond.
TEST(HeadsRegisterMap, ARestampKeepsRegisterOrderAndTheKeptStamps) {
  NodeClock clock(restamp_start);
  Bench bench(hlc_options(clock.clock));
  auto a = bench.node(1);
  (void)bench.commit(a, {RegisterOp::put("kept-1", text("1"))});
  (void)bench.commit(a, {RegisterOp::put("kept-2", text("2"))});
  // The map judges a parent's stamp by its own wall, so both walls move: the stamps are ahead only
  // of the --at and wall given to the rewrite.
  clock.wall.advance(std::chrono::milliseconds(year_ms));
  bench.wall.advance(std::chrono::milliseconds(year_ms));
  (void)bench.commit(a, {RegisterOp::put("ahead-1", text("3"))});
  (void)bench.commit(a, {RegisterOp::put("ahead-2", text("4")), RegisterOp::put("ahead-3", text("5"))});
  (void)bench.commit(a, {RegisterOp::remove("ahead-4")});
  const auto before = registers_of(bench, a.state);
  ASSERT_EQ(before.size(), 6u);

  const auto out = bench.map.restamp(a.state, a.record.hash, restamp_start, restamp_start + 1000, bench.store);
  EXPECT_EQ(out.kept, 2u);
  EXPECT_EQ(out.restamped, 4u);
  EXPECT_EQ(out.distinct, 3u) << "one commit's two registers share a stamp";
  const auto after = registers_of(bench, out.state);
  ASSERT_EQ(after.size(), before.size());
  for (const auto& [key, value] : before) {
    const auto& now = after.at(key);
    EXPECT_EQ(now.value, value.value) << key;
    EXPECT_EQ(now.node, value.node) << key;
    EXPECT_EQ(now.tombstone, value.tombstone) << key;
    if (key.starts_with("kept")) {
      EXPECT_EQ(now.stamp, value.stamp) << key;
    }
    EXPECT_LE(now.stamp, stamp_at(restamp_start + 1000, 0xFFFF)) << key;
    for (const auto& [other, other_value] : before) {
      const auto& other_now = after.at(other);
      EXPECT_EQ(value.stamp < other_value.stamp, now.stamp < other_now.stamp) << key << " against " << other;
      EXPECT_EQ(register_before(value, other_value, false), register_before(now, other_now, false)) << key << " against " << other;
    }
  }
  const uint64_t highest_kept = std::max(before.at("kept-1").stamp, before.at("kept-2").stamp);
  EXPECT_EQ(after.at("ahead-1").stamp, highest_kept + 1) << "mapped from just above the kept stamp in --at's millisecond";
  const auto& head = RegisterMap::head_of(out.state);
  EXPECT_EQ(head.lamport, highest_kept + 3);
  EXPECT_EQ(out.highest_after, head.lamport);
  ASSERT_TRUE(head.restamp);
  EXPECT_EQ(head.restamp->rewrote, a.record.hash);
  EXPECT_EQ(head.restamp->at_ms, restamp_start);
  EXPECT_EQ(head.clock.at(RegisterMap::restamp_author()), 1u);
  EXPECT_TRUE(head.merge_parents.empty());
  EXPECT_EQ(RegisterMap::head_of(bench.map.codec()->decode_full(bench.map.codec()->encode_full(out.state))), head);
}

// 33. (Design test 5.) The same head and --at give byte-identical heads.
TEST(HeadsRegisterMap, ARestampIsDeterministic) {
  NodeClock clock(restamp_start);
  Bench bench(hlc_options(clock.clock));
  const auto state =
      head_of_registers(bench, {{"a", stamp_at(restamp_start, 4)}, {"b", stamp_at(restamp_start + year_ms, 0)}, {"c", stamp_at(restamp_start + year_ms, 9)}});
  Hash256 hash{};
  hash.bytes.fill(5);
  const auto first = bench.map.restamp(state, hash, restamp_start, restamp_start, bench.store);
  const auto second = bench.map.restamp(state, hash, restamp_start, restamp_start, bench.store);
  EXPECT_EQ(bench.map.codec()->encode_full(first.state), bench.map.codec()->encode_full(second.state));
}

// 34. (Design test 9.) The remap's room: stamps ahead spill past --at's millisecond while they
// stay at or below the wall's, in order, above a kept stamp in --at's millisecond; past the
// wall the rewrite is refused with the counts.
TEST(HeadsRegisterMap, ARestampSpillsUpToTheWallAndIsRefusedPastIt) {
  NodeClock clock(restamp_start);
  Bench bench(hlc_options(clock.clock));
  const uint64_t far = restamp_start + year_ms;
  const auto state =
      head_of_registers(bench, {{"kept", stamp_at(restamp_start, 0xFFFE)}, {"x", stamp_at(far, 1)}, {"y", stamp_at(far, 2)}, {"z", stamp_at(far + 1, 0)}});
  Hash256 hash{};
  const auto spilled = registers_of(bench, bench.map.restamp(state, hash, restamp_start, restamp_start + 1, bench.store).state);
  EXPECT_EQ(spilled.at("kept").stamp, stamp_at(restamp_start, 0xFFFE));
  EXPECT_EQ(spilled.at("x").stamp, stamp_at(restamp_start, 0xFFFF));
  EXPECT_EQ(spilled.at("y").stamp, stamp_at(restamp_start + 1, 0));
  EXPECT_EQ(spilled.at("z").stamp, stamp_at(restamp_start + 1, 1));
  try {
    (void)bench.map.restamp(state, hash, restamp_start, restamp_start, bench.store);
    ADD_FAILURE() << "three stamps need room and one fits below the wall";
  } catch (const RegisterRestampRefused& refused) {
    const std::string why = refused.what();
    EXPECT_NE(why.find("3 distinct stamps"), std::string::npos) << why;
    EXPECT_NE(why.find("and 1 fit"), std::string::npos) << why;
  }
  EXPECT_THROW((void)bench.map.restamp(state, hash, restamp_start + 1, restamp_start, bench.store), RegisterRestampRefused) << "--at ahead of the wall";
  Bench lamport;
  EXPECT_THROW((void)lamport.map.restamp(head_of_registers(lamport, {{"k", 1}}), hash, restamp_start, restamp_start, lamport.store), RegisterRestampRefused)
      << "a Lamport space has nothing to restamp";
}

// 35. (Design test 10.) The restamp commit's stamp is at or below the wall, and when nothing is
// ahead it is --at, or the highest kept stamp above it.
TEST(HeadsRegisterMap, ARestampsOwnStampIsAtOrBelowTheWall) {
  NodeClock clock(restamp_start);
  Bench bench(hlc_options(clock.clock));
  Hash256 hash{};
  auto state = head_of_registers(bench, {{"a", stamp_at(restamp_start - 10, 3)}});
  auto head = std::make_shared<RegisterHead>(RegisterMap::head_of(state));
  head->lamport = stamp_at(restamp_start + year_ms, 0);  // a stamp once carried by a register since removed
  auto out = bench.map.restamp(head, hash, restamp_start, restamp_start, bench.store);
  EXPECT_EQ(out.distinct, 0u);
  EXPECT_EQ(RegisterMap::head_of(out.state).lamport, stamp_at(restamp_start, 0));
  EXPECT_EQ(out.highest_before, stamp_at(restamp_start + year_ms, 0));
  state = head_of_registers(bench, {{"a", stamp_at(restamp_start, 7)}});
  out = bench.map.restamp(state, hash, restamp_start, restamp_start, bench.store);
  EXPECT_EQ(RegisterMap::head_of(out.state).lamport, stamp_at(restamp_start, 7));
  EXPECT_LE(RegisterMap::head_of(out.state).lamport, stamp_at(restamp_start, 0xFFFF));
}

// 36. (Design test 11.) A rewritten node and an unrewritten holder refuse each other, each
// saying how to end it: the holder refuses the restamp of a head it still holds, and keeps its
// head; the rewritten node refuses the old head, naming its restamp. Both count it in
// stamp_ahead_peer. Restamped alike, the holder holds the rewrite and admits it.
TEST(HeadsRegisterMap, ARestampAndAnUnrewrittenHolderRefuseEachOther) {
  NodeClock clock(restamp_start);
  MapBed node(hlc_options(clock.clock));
  const auto nodes = node.bed.store.factory()();
  // The head as every holder had it: stamped a year ahead by a clock since put right.
  Register value;
  value.value = text("v");
  value.stamp = stamp_at(restamp_start + year_ms, 0);
  value.node = author(1);
  auto ahead = std::make_shared<RegisterHead>(RegisterMap::head_of(node.view().state));
  Tree<Register>::Entries entries;
  entries["k"] = value;
  ahead->root = node.map.tree().build(entries, *nodes);
  ahead->lamport = value.stamp;
  ++ahead->clock[author(1)];
  const auto old_head = test::record_after(node.space->replica().committed(), node.map.codec()->encode_full(ahead));
  test::commit_record(node.space->replica(), old_head);
  const auto head_hex = dannan::encoding::hex(old_head.hash.bytes);

  // Another holder's rewrite of it, offered to this one, which was not rewritten.
  const auto out = node.map.restamp(ahead, old_head.hash, restamp_start, restamp_start, *nodes);
  const auto rewrite = test::record_after(old_head, node.map.codec()->encode_full(out.state));
  ASSERT_TRUE(node.space->replica().store_commit(rewrite, {}));
  auto refused = node.space->admit(rewrite.hash, author(2));
  ASSERT_TRUE(refused);
  EXPECT_NE(refused->find("still holds"), std::string::npos) << *refused;
  EXPECT_NE(refused->find("--head " + head_hex + " --at " + std::to_string(restamp_start)), std::string::npos) << *refused;
  EXPECT_EQ(node.space->replica().committed().hash, old_head.hash) << "the holder's head is unchanged";
  EXPECT_EQ(status_of(node.bed.spec, "stamp_ahead_peer"), 1u);

  // Restamped here alike: the rewrite is this node's head, and it is admitted.
  ASSERT_TRUE(node.space->replica().accept_commit({rewrite.generation, rewrite.hash, 1, {author(1)}}));
  ASSERT_EQ(node.view().hash, rewrite.hash);
  EXPECT_FALSE(node.space->admit(rewrite.hash, author(2)));

  // Now the rewritten side: a holder still offering the old head is refused, naming the restamp.
  refused = node.bed.spec.admit(ahead, author(3));
  ASSERT_TRUE(refused);
  EXPECT_NE(refused->find("rewritten here by restamp of " + head_hex), std::string::npos) << *refused;
  EXPECT_NE(refused->find("run dagda-restamp there with --head " + head_hex), std::string::npos) << *refused;
  EXPECT_EQ(status_of(node.bed.spec, "stamp_ahead_peer"), 2u);
  EXPECT_EQ(node.view().hash, rewrite.hash) << "neither head goes back ahead";
}

// ---- Keep both ------------------------------------------------------------------
// TODO/2026-12-24-keep-both-design-2.md; each case carries its number in section 15.

// What a read answered: the value, then its siblings.
std::vector<Bytes> values_of(const std::optional<Register>& read) {
  std::vector<Bytes> out;
  if (!read) return out;
  out.push_back(read->value);
  for (const auto& sibling : read->siblings) out.push_back(sibling.value);
  return out;
}

std::vector<Bytes> sorted(std::vector<Bytes> values) {
  // Compared by hand: the library's own comparison of byte vectors trips a string bound warning inside the sort on this compiler.
  std::sort(values.begin(), values.end(), [](const Bytes& left, const Bytes& right) {
    for (size_t at = 0; at < left.size() && at < right.size(); ++at) {
      if (left[at] != right[at]) return left[at] < right[at];
    }
    return left.size() < right.size();
  });
  return values;
}

std::string magic_of(std::span<const uint8_t> bytes) { return std::string(reinterpret_cast<const char*>(bytes.data()), std::min<size_t>(bytes.size(), 8)); }

std::vector<RegisterToken> tokens_of(const std::optional<Register>& read) { return read ? RegisterMap::tokens(*read) : std::vector<RegisterToken>{}; }

// The owner's settle: everything the key holds on this node's view, replaced by one value.
RegisterWritten settle(Bench& bench, BenchNode& node, const std::string& key, std::string_view value, std::vector<ObjectId> refs = {}) {
  const auto read = bench.get_register(node, key);
  EXPECT_TRUE(read) << key;
  return bench.commit(node, {RegisterOp::put(key, text(value), std::move(refs), {}, RegisterExpect::settling(tokens_of(read)))});
}

// The refusal of one op on a node's view, the node left as it was; none when the op passes.
std::optional<RegisterConflict> refusal_of(Bench& bench, const BenchNode& node, RegisterOp op) {
  auto copy = node;
  try {
    (void)bench.commit(copy, {std::move(op)});
  } catch (const RegisterConflict& conflict) {
    return conflict;
  }
  return std::nullopt;
}

// 23. A later-write-wins space founded by name: the lesser of a concurrent pair is dropped
// at the heal, as before 0.9.0, and its head and delta are the forms of before 0.9.0.
TEST(HeadsRegisterKeepBoth, ALaterWriteWinsSpaceByNameDropsTheLesserInTheOldForms) {
  Bench bench(later_write_wins());
  auto a = bench.node(1);
  auto b = bench.node(2);
  const auto from_a = bench.commit(a, {RegisterOp::put("k", text("from a"))}).versions.at("k");
  EXPECT_EQ(magic_of(bench.last_delta), "DGRGDLT1");
  const auto from_b = bench.commit(b, {RegisterOp::put("k", text("from b"))}).versions.at("k");
  const auto greater = std::max(from_a, from_b);
  bench.fold(a, b);
  for (const auto* node : {&a, &b}) {
    const auto held = bench.get(*node, "k");
    ASSERT_TRUE(held);
    EXPECT_EQ(held->version(), greater);
    EXPECT_TRUE(held->siblings.empty());
    EXPECT_FALSE(held->dot);
    EXPECT_EQ(magic_of(node->record.payload), "DGRGHED1");
    EXPECT_EQ(bench.map.codec()->head_fields(node->state).policy.size(), 11U);
    EXPECT_EQ(RegisterMap::head_of(node->state).unsettled, 0U);
  }
}

// 22 (the open). A head of the old form is served as it is to a node that opens it with
// the default; later-write-wins asked by name on a keep-both head is refused at the open.
TEST(HeadsRegisterKeepBoth, AnOldHeadIsServedAsItIsAndLaterWriteWinsByNameOnAKeepBothHeadIsRefused) {
  Bench old(later_write_wins());
  auto a = old.node(1);
  auto b = old.node(2);
  const RegisterMap opened(RegisterOptions{}, old.wall, old.time);
  EXPECT_FALSE(opened.refusal(a.view())) << *opened.refusal(a.view());
  (void)old.commit_with(opened, a, {RegisterOp::put("k", text("from a"))});
  (void)old.commit_with(opened, b, {RegisterOp::put("k", text("from b"))});
  EXPECT_EQ(magic_of(a.record.payload), "DGRGHED1");
  old.fold(a, b);
  const auto read = opened.get(a.view(), "k", old.store);
  ASSERT_TRUE(read);
  EXPECT_TRUE(read->siblings.empty()) << "the space keeps the rule it was founded with until its owner reforms it";
  EXPECT_EQ(magic_of(a.record.payload), "DGRGHED1");

  Bench kept;
  auto c = kept.node(1);
  (void)kept.commit(c, {RegisterOp::put("k", text("v"))});
  EXPECT_EQ(magic_of(c.record.payload), "DGRGHED2");
  const RegisterMap named(later_write_wins(), kept.wall, kept.time);
  const auto refused = named.refusal(c.view());
  ASSERT_TRUE(refused);
  EXPECT_NE(refused->find("concurrent=keep_both"), std::string::npos) << *refused;
  EXPECT_NE(refused->find("concurrent=later_write_wins"), std::string::npos) << *refused;
  EXPECT_THROW((void)kept.commit_with(named, c, {RegisterOp::put("k", text("w"))}), RegisterRefused);
}

// 8. Equal content from both sides is one register. Equal meaning in other bytes is two.
TEST(HeadsRegisterKeepBoth, EqualContentFromBothSidesIsNoSiblingAndOtherBytesAreOne) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  const auto object = fake_object(1);
  (void)bench.commit(a, {RegisterOp::put("same", text("v"), {object}), RegisterOp::put("other", text("v by a"))});
  (void)bench.commit(b, {RegisterOp::put("same", text("v"), {object}), RegisterOp::put("other", text("v by b"))});
  bench.fold(a, b);
  (void)bench.commit(a, {RegisterOp::remove("gone")});
  (void)bench.commit(b, {RegisterOp::remove("gone")});
  bench.fold(a, b);
  for (const auto* node : {&a, &b}) {
    const auto same = bench.get(*node, "same");
    ASSERT_TRUE(same);
    EXPECT_TRUE(same->siblings.empty());
    EXPECT_EQ(same->node, std::max(a.id, b.id)) << "the greater of the two is the one kept";
    const auto other = bench.get(*node, "other");
    ASSERT_TRUE(other);
    EXPECT_EQ(other->siblings.size(), 1U);
    const auto gone = bench.get_register(*node, "gone");
    ASSERT_TRUE(gone);
    EXPECT_TRUE(gone->tombstone);
    EXPECT_TRUE(gone->siblings.empty()) << "two removes are equal content";
    EXPECT_EQ(RegisterMap::head_of(node->state).unsettled, 1U);
    EXPECT_EQ(RegisterMap::head_of(node->state).widest, 2U);
  }
}

// 17. Sibling growth over repeated disk loss is bounded by the author chains: one node losing
// its disk four times while the entry stays unsettled writes the key on five chains, and the
// entry holds five registers, one per chain, however often each is folded in again. A node
// that sees the entry unsettled writes nothing more to it blind, so its own writes add none.
TEST(HeadsRegisterKeepBoth, SiblingsOverRepeatedDiskLossAreOnePerAuthorChain) {
  Bench bench;
  auto a = bench.node(1);
  (void)bench.commit(a, {RegisterOp::put("k", text("chain 1"))});
  // Each chain's own head, as it wrote the key, before any fold.
  std::vector<BenchNode> lost;
  for (uint8_t chain = 2; chain <= 5; ++chain) {
    auto fresh = bench.node(1, static_cast<uint8_t>(10 + chain));
    (void)bench.commit(fresh, {RegisterOp::put("k", text("chain " + std::to_string(chain)))});
    lost.push_back(fresh);
    bench.fold(a, fresh);
    const auto read = bench.get_register(a, "k");
    ASSERT_TRUE(read);
    EXPECT_EQ(read->siblings.size() + 1, chain) << "one register per chain";
    EXPECT_EQ(RegisterMap::head_of(a.state).widest, chain);
    // Each earlier chain folded in again adds nothing.
    for (auto& earlier : lost) {
      auto again = earlier;
      bench.fold(a, again);
    }
    ASSERT_TRUE(bench.get_register(a, "k"));
    EXPECT_EQ(bench.get_register(a, "k")->siblings.size() + 1, chain) << "a chain folded in twice is held twice";
    const auto blind = refusal_of(bench, a, RegisterOp::put("k", text("blind")));
    ASSERT_TRUE(blind) << "a blind write onto an unsettled entry was taken";
    EXPECT_EQ(blind->kind(), RegisterConflictKind::unsettled);
  }
  EXPECT_EQ(RegisterMap::head_of(a.state).unsettled, 1U);
}

// 17, the warning: a node warns when an entry passes the member count, once for each new
// width past it, and not again for a width it has warned of.
TEST(HeadsRegisterKeepBoth, AnEntryWiderThanTheMembersIsWarnedOfOncePerWidth) {
  auto sink = std::make_shared<dannan::test::RecordingSink>();
  RegisterOptions options;
  options.logger = dannan::status::ScopedLogger(sink, "dagda.registers");
  options.members = [] { return size_t{2}; };
  Bench bench(options);
  auto a = bench.node(1);
  (void)bench.commit(a, {RegisterOp::put("k", text("chain 1"))});
  std::vector<BenchNode> lost;
  const auto warned = [&] { return sink->count(dannan::status::LogLevel::warn, "more registers than the cluster has members"); };
  for (uint8_t chain = 2; chain <= 4; ++chain) {
    auto fresh = bench.node(1, static_cast<uint8_t>(10 + chain));
    (void)bench.commit(fresh, {RegisterOp::put("k", text("chain " + std::to_string(chain)))});
    lost.push_back(fresh);
    bench.fold(a, fresh);
    for (auto& earlier : lost) {
      auto again = earlier;
      bench.fold(a, again);
    }
    EXPECT_EQ(warned(), chain <= 2 ? 0u : chain - 2u) << "width " << int(chain) << ": " << sink->text();
  }
}

// 27. A host that reads only the value fields sees what it saw before keep-both: get answers
// the greatest register, list one item per key. `changed` names a key whose siblings changed,
// even when its value did not, and again when a settle takes them away.
TEST(HeadsRegisterKeepBoth, ValueReadersSeeOneValueAndChangedNamesASiblingChange) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  (void)bench.commit(a, {RegisterOp::put("k", text("mine")), RegisterOp::put("other", text("o"))});
  (void)bench.commit(b, {RegisterOp::put("k", text("theirs"))});
  const auto before = a.view();
  const auto value_before = bench.get(a, "k");
  ASSERT_TRUE(value_before);
  auto b_copy = b;
  bench.fold(a, b_copy);
  const auto split = a.view();

  const auto value = bench.get(a, "k");
  ASSERT_TRUE(value);
  const auto greatest = bench.get_register(a, "k");
  ASSERT_TRUE(greatest);
  ASSERT_EQ(greatest->siblings.size(), 1U);
  EXPECT_EQ(value->value, greatest->value);
  Budget budget;
  const auto listed = bench.map.list(split, "", {}, budget, bench.store);
  ASSERT_TRUE(listed.complete());
  ASSERT_EQ(listed.items.size(), 2U) << "one item per key, siblings or none";
  EXPECT_EQ(listed.items[0].first, "k");
  EXPECT_EQ(listed.items[0].second.value, greatest->value);

  Budget changes;
  const auto came = bench.map.changed(before, split, "", {}, changes, bench.store);
  ASSERT_TRUE(came.complete());
  ASSERT_EQ(came.items.size(), 1U) << "only the key the fold changed";
  EXPECT_EQ(came.items[0].key, "k");
  ASSERT_TRUE(came.items[0].before && came.items[0].after);
  EXPECT_TRUE(came.items[0].before->siblings.empty());
  EXPECT_EQ(came.items[0].after->siblings.size(), 1U) << "the notice carries the sibling";
  if (value_before->value == value->value) {
    EXPECT_NE(came.items[0].before, came.items[0].after) << "the value stood, the siblings moved";
  }

  (void)settle(bench, a, "k", "settled");
  const auto settled = a.view();
  Budget again;
  const auto went = bench.map.changed(split, settled, "", {}, again, bench.store);
  ASSERT_TRUE(went.complete());
  ASSERT_EQ(went.items.size(), 1U);
  EXPECT_EQ(went.items[0].before->siblings.size(), 1U);
  ASSERT_TRUE(went.items[0].after);
  EXPECT_TRUE(went.items[0].after->siblings.empty()) << "the settle's notice shows the siblings gone";
  EXPECT_EQ(went.items[0].after->value, text("settled"));
}

// 20. The reform (design section 9). The old space is later-write-wins; `opened` is a node
// on 0.9.0 opening it with the default, which serves it as it is until the owner reforms it.
struct Reformed {
  static RegisterOptions old_form(RegisterOptions options) {
    options.form.concurrent = ConcurrentRule::later_write_wins;
    return options;
  }
  explicit Reformed(const RegisterOptions& options = {}) : old(old_form(options)), opened(options, old.wall, old.time) {}
  Bench old;
  RegisterMap opened;
  std::optional<Register> read(const BenchNode& node, std::string_view key) { return opened.get_register(node.view(), key, old.store); }
  // Settles `key` on `node` to `value`, naming every register it holds.
  void settle(BenchNode& node, std::string_view key, std::string_view value) {
    const auto held = read(node, key);
    ASSERT_TRUE(held);
    (void)old.commit_with(opened, node, {RegisterOp::put(std::string(key), text(value), {}, {}, RegisterExpect::settling(RegisterMap::tokens(*held)))});
  }
  // `into` takes the merge of itself and `from`; `from` keeps its own head, still cut off.
  void heal(BenchNode& into, const BenchNode& from) {
    Record record;
    auto result = old.fold_on(into, from, old.store, record);
    ASSERT_TRUE(result.state) << result.why;
    into.record = record;
    into.state = result.state;
  }
};

size_t adopted_in(const Register& read) {
  size_t n = read.adopted ? 1 : 0;
  for (const auto& sibling : read.siblings) n += sibling.adopted ? 1 : 0;
  return n;
}

bool holds_value(const Register& read, std::string_view value) {
  if (read.value == text(value)) return true;
  return std::any_of(read.siblings.begin(), read.siblings.end(), [&](const Register& sibling) { return sibling.value == text(value); });
}

// (a) A node cut off before the reform, its stamps behind, writes on the old form after it in
// real time: its write is kept at the heal, adopted, beside the reformed side's own.
TEST(HeadsRegisterKeepBoth, AWriteOnTheOldFormAcrossTheReformIsAdoptedAtTheHeal) {
  Reformed bed;
  auto a = bed.old.node(1);
  auto b = bed.old.node(2);
  (void)bed.old.commit(a, {RegisterOp::put("k", text("before")), RegisterOp::put("same", text("s"))});
  bed.old.fold(a, b);
  bed.old.reform(bed.opened, a);
  EXPECT_EQ(magic_of(a.record.payload), "DGRGHED2");
  EXPECT_EQ(RegisterMap::head_of(a.state).reform.author, a.chain);
  for (int i = 0; i < 3; ++i) (void)bed.old.commit_with(bed.opened, a, {RegisterOp::put("busy", text(std::to_string(i)))});
  (void)bed.old.commit(b, {RegisterOp::put("k", text("old form"))});
  ASSERT_LT(RegisterMap::head_of(b.state).lamport, RegisterMap::head_of(a.state).lamport) << "b's stamps are behind";

  bed.heal(a, b);
  EXPECT_EQ(magic_of(a.record.payload), "DGRGHED2");
  const auto k = bed.read(a, "k");
  ASSERT_TRUE(k);
  ASSERT_EQ(k->siblings.size(), 1U);
  EXPECT_TRUE(holds_value(*k, "old form"));
  EXPECT_TRUE(holds_value(*k, "before")) << "b's clock never saw the reform: the reformed side's register stands";
  EXPECT_EQ(adopted_in(*k), 1U);
  const auto same = bed.read(a, "same");
  ASSERT_TRUE(same);
  EXPECT_TRUE(same->siblings.empty()) << "a register both hold alike is one";
}

// (b) Two reforms at once on two sides: one head after the heal whichever node mints it, the
// lower reform governing, nothing dropped.
TEST(HeadsRegisterKeepBoth, TwoReformsAtOnceHealToOneHeadAndDropNothing) {
  Reformed bed;
  auto a = bed.old.node(1);
  auto b = bed.old.node(2);
  (void)bed.old.commit(a, {RegisterOp::put("k", text("before")), RegisterOp::put("same", text("s"))});
  bed.old.fold(a, b);
  bed.old.reform(bed.opened, a);
  bed.old.reform(bed.opened, b);
  (void)bed.old.commit_with(bed.opened, a, {RegisterOp::put("x", text("from a"))});
  (void)bed.old.commit_with(bed.opened, b, {RegisterOp::put("k", text("from b")), RegisterOp::put("y", text("from b"))});
  const auto lower = std::min(RegisterMap::head_of(a.state).reform, RegisterMap::head_of(b.state).reform,
                              [](const Dot& l, const Dot& r) { return std::tie(l.author.bytes, l.sequence) < std::tie(r.author.bytes, r.sequence); });

  Record one;
  Record two;
  const auto first = bed.old.fold_on(a, b, bed.old.store, one);
  const auto second = bed.old.fold_on(b, a, bed.old.store, two);
  ASSERT_TRUE(first.state) << first.why;
  ASSERT_TRUE(second.state) << second.why;
  EXPECT_EQ(one.hash, two.hash) << "two reconcilers mint one commit";
  EXPECT_EQ(RegisterMap::head_of(first.state).reform, lower);
  a.record = one;
  a.state = first.state;
  ASSERT_TRUE(bed.read(a, "x"));
  ASSERT_TRUE(bed.read(a, "y"));
  const auto k = bed.read(a, "k");
  ASSERT_TRUE(k);
  EXPECT_EQ(k->siblings.size(), 1U) << "b replaced a register a's reform held, which b's clock never covered: both stand";
  EXPECT_TRUE(holds_value(*k, "before"));
  EXPECT_TRUE(holds_value(*k, "from b"));
  const auto same = bed.read(a, "same");
  ASSERT_TRUE(same);
  EXPECT_TRUE(same->siblings.empty());
}

// (e) The coordinator's case: an adopted register settled, another key written on the old
// side, that head merged again: the settled register does not come back, and the merge
// is one commit whoever mints it.
TEST(HeadsRegisterKeepBoth, ASettledAdoptedRegisterDoesNotComeBackFromTheOldSide) {
  Reformed bed;
  auto a = bed.old.node(1);
  auto b = bed.old.node(2);
  bed.old.reform(bed.opened, a);
  (void)bed.old.commit(b, {RegisterOp::put("k", text("r"))});
  bed.heal(a, b);
  const auto adopted = bed.read(a, "k");
  ASSERT_TRUE(adopted);
  ASSERT_TRUE(adopted->adopted);
  bed.settle(a, "k", "settled");
  (void)bed.old.commit(b, {RegisterOp::put("other", text("o"))});

  Record one;
  Record two;
  const auto first = bed.old.fold_on(a, b, bed.old.store, one);
  const auto second = bed.old.fold_on(b, a, bed.old.store, two);
  ASSERT_TRUE(first.state) << first.why;
  EXPECT_EQ(one.hash, two.hash);
  a.record = one;
  a.state = first.state;
  const auto k = bed.read(a, "k");
  ASSERT_TRUE(k);
  EXPECT_EQ(k->value, text("settled"));
  EXPECT_TRUE(k->siblings.empty()) << "r is answered by its mark";
  ASSERT_TRUE(bed.read(a, "other"));
}

// (f) A node that wrote on the old form loses its disk and writes again under its node id
// while a cut-off peer alone holds its earlier write: that write is adopted at the peer's
// heal, not dropped as answered (a mark names one register, never a stamp's span).
TEST(HeadsRegisterKeepBoth, AnEarlierWriteOfANodeThatLostItsDiskIsAdoptedNotAnswered) {
  Reformed bed;
  auto a = bed.old.node(1);
  auto c = bed.old.node(3);
  auto peer = bed.old.node(4);
  (void)bed.old.commit(c, {RegisterOp::put("k", text("first"))});
  bed.old.fold(peer, c);
  auto again = bed.old.node(3, 30);
  (void)bed.old.commit(again, {RegisterOp::put("k", text("second"))});
  bed.old.reform(bed.opened, a);
  bed.heal(a, again);
  ASSERT_TRUE(bed.read(a, "k"));
  bed.settle(a, "k", "settled");

  bed.heal(a, peer);
  const auto k = bed.read(a, "k");
  ASSERT_TRUE(k);
  EXPECT_EQ(k->siblings.size(), 1U);
  EXPECT_TRUE(holds_value(*k, "first")) << "the cut-off peer's copy of c's first write is adopted";
  EXPECT_TRUE(holds_value(*k, "settled"));
  EXPECT_FALSE(holds_value(*k, "second")) << "the write the owner settled stays answered";
}

// (g) The ninth mark on one entry pushes out the least by (stamp, token), the same on every
// node; the marks are swept by a commit in their leaf once every holder's head covers the
// reform, and kept while one does not.
TEST(HeadsRegisterKeepBoth, TheNinthMarkPushesOutTheLeastAndTheMarksGoOnceEveryHolderCoversTheReform) {
  Reformed bed;
  auto a = bed.old.node(1);
  bed.old.reform(bed.opened, a);
  std::vector<BenchNode> away;
  for (uint8_t id = 10; id < 10 + RegisterMap::answered_max + 1; ++id) {
    away.push_back(bed.old.node(id));
    (void)bed.old.commit(away.back(), {RegisterOp::put("k", text("from " + std::to_string(id)))});
    bed.heal(a, away.back());
  }
  const auto held = bed.read(a, "k");
  ASSERT_TRUE(held);
  ASSERT_EQ(adopted_in(*held), RegisterMap::answered_max + 1);
  std::vector<RegisterAnswered> expected;
  const auto tokens = RegisterMap::tokens(*held);
  expected.push_back({held->stamp, tokens[0]});
  for (size_t i = 0; i < held->siblings.size(); ++i) expected.push_back({held->siblings[i].stamp, tokens[i + 1]});
  std::sort(expected.begin(), expected.end(),
            [](const RegisterAnswered& l, const RegisterAnswered& r) { return std::tie(l.stamp, l.token.bytes) > std::tie(r.stamp, r.token.bytes); });
  expected.resize(RegisterMap::answered_max);

  // b never saw the reform: what every holder has does not cover it.
  bed.old.covered = bed.old.map.codec()->head_fields(away.front().state).clock;
  bed.settle(a, "k", "settled");
  auto entry = bed.old.held(a, "k");
  ASSERT_TRUE(entry);
  EXPECT_EQ(entry->answered, expected) << "the eight greatest by (stamp, token) are kept";
  EXPECT_FALSE(bed.read(a, "k")->answered.size()) << "a mark is shown to no read";

  (void)bed.old.commit_with(bed.opened, a, {RegisterOp::put("kk", text("same leaf"))});
  entry = bed.old.held(a, "k");
  ASSERT_TRUE(entry);
  EXPECT_EQ(entry->answered.size(), RegisterMap::answered_max) << "a holder not past the reform holds the marks";

  bed.old.covered = bed.old.map.codec()->head_fields(a.state).clock;
  (void)bed.old.commit_with(bed.opened, a, {RegisterOp::put("kk", text("again"))});
  entry = bed.old.held(a, "k");
  ASSERT_TRUE(entry);
  EXPECT_TRUE(entry->answered.empty()) << "every holder covers the reform: no member holds the old form";
  EXPECT_EQ(entry->value, text("settled"));
}

// (h) An adopted register removed and the tombstone past its window and covered, the old head
// that still holds the register merged again: it does not return. The tombstone's own rule
// would let it go; the entry is kept, shown to no read, while it holds marks, and its marks
// go only once every holder covers the reform (g). The holders' clock is set by hand to name
// the remover alone, so the two rules part.
TEST(HeadsRegisterKeepBoth, ARemovedAdoptedRegisterDoesNotReturnAfterItsTombstoneWindow) {
  Reformed bed(windowed(1h));
  auto a = bed.old.node(1);
  auto b = bed.old.node(2);
  auto d = bed.old.node(4);
  bed.old.reform(bed.opened, a);
  (void)bed.old.commit(b, {RegisterOp::put("k", text("r"))});
  bed.heal(a, b);
  ASSERT_TRUE(bed.read(a, "k") && bed.read(a, "k")->adopted);
  d.record = a.record;
  d.state = a.state;
  (void)bed.old.commit_with(bed.opened, d, {RegisterOp::remove("k")});
  ASSERT_TRUE(bed.old.held(d, "k") && bed.old.held(d, "k")->tombstone);
  ASSERT_FALSE(bed.old.held(d, "k")->answered.empty()) << "the remove marks the adopted register it takes out";

  const auto mine = bed.old.map.codec()->head_fields(d.state).clock;
  bed.old.covered = HeadClock{{d.chain, mine.at(d.chain)}};
  bed.old.wall.advance(2h);
  // Removed reads as no register, or as the lone tombstone get_register shows.
  const auto removed = [&](const BenchNode& node) {
    const auto got = bed.read(node, "k");
    return !got || (got->tombstone && got->siblings.empty());
  };
  (void)bed.old.commit_with(bed.opened, d, {RegisterOp::put("kk", text("same leaf"))});
  EXPECT_TRUE(removed(d));
  EXPECT_TRUE(bed.old.held(d, "k")) << "the entry went with its marks";

  (void)bed.old.commit(b, {RegisterOp::put("other", text("o"))});
  bed.heal(d, b);
  EXPECT_TRUE(removed(d)) << "the removed adopted register came back from the old side";
  ASSERT_TRUE(bed.read(d, "other"));
}

// (c) and (d) ask every member whether it reads the keep-both form: its node advert says so
// (forms_advert), remembered as the latest record of it the roster holds.
dannan::membership::NodeRecord member(uint8_t id, std::map<std::string, dannan::net::Bytes> adverts, bool heard = true) {
  dannan::membership::NodeRecord record;
  record.id = author(id);
  if (heard) record.incarnation = author(static_cast<uint8_t>(id + 100));
  record.adverts = std::move(adverts);
  return record;
}

// The check blocks on a member showing a Dagda advert without the word (an older Dagda, or one
// rolled back), on one not yet heard, and never on one heard showing nothing of Dagda.
TEST(HeadsRegisterKeepBoth, TheFormCheckBlocksOnAnOlderDagdaAndOnAMemberNotHeardAndNotOnOneWithNoDagda) {
  const auto reads = dannan::membership::u64_advert(forms_keep_both);
  const std::vector<dannan::membership::NodeRecord> roster{
      member(1, {}, false),                                            // this node, never counted
      member(2, {{forms_advert, reads}, {"dagda.wrap", {1}}}),         // reads the form
      member(3, {{"dagda.wrap", {1}}}),                                // an older Dagda
      member(4, {{"dagda/extents", {1}}}),                             // an older Dagda, by its store's advert
      member(5, {}, false),                                            // never heard
      member(6, {{"lir/inbox", {1}}}),                                 // heard, nothing of Dagda
      member(7, {{forms_advert, dannan::membership::u64_advert(0)}}),  // a word without keep-both
  };
  EXPECT_EQ(members_not_reading_keep_both(roster, author(1)), (std::vector<NodeId>{author(3), author(4), author(5), author(7)}));
}

// (c) The reform is refused, naming them, while a member has not said it reads the form, and
// writes nothing; once it has, the reform goes. A member that comes back on an older build then
// blocks a next reform, and the space already reformed stands, read and written.
TEST(HeadsRegisterKeepBoth, TheReformIsRefusedNamingAMemberThatHasNotSaidItReadsTheForm) {
  auto unread = std::make_shared<std::vector<NodeId>>(std::vector<NodeId>{author(3)});
  RegisterOptions options;
  options.unread = [unread] { return *unread; };
  Reformed bed(options);
  auto a = bed.old.node(1);
  (void)bed.old.commit(a, {RegisterOp::put("k", text("v"))});
  const auto before = a.record.hash;
  try {
    bed.old.reform(bed.opened, a);
    ADD_FAILURE() << "the reform went with member 3 not heard";
  } catch (const FormNotRead& refused) {
    EXPECT_EQ(refused.members(), *unread);
    EXPECT_NE(std::string(refused.what()).find(to_string(author(3))), std::string::npos) << refused.what();
    EXPECT_NE(dynamic_cast<const HeadsNotReady*>(&refused), nullptr) << "retryable";
  }
  EXPECT_EQ(a.record.hash, before) << "nothing written";
  EXPECT_EQ(RegisterMap::head_of(a.state).form.concurrent, ConcurrentRule::later_write_wins);

  unread->clear();
  bed.old.reform(bed.opened, a);
  ASSERT_EQ(RegisterMap::head_of(a.state).form.concurrent, ConcurrentRule::keep_both);

  unread->push_back(author(3));  // member 3 back on an older build
  (void)bed.old.commit_with(bed.opened, a, {RegisterOp::put("k", text("after"))});
  ASSERT_TRUE(bed.read(a, "k"));
  EXPECT_EQ(bed.read(a, "k")->value, text("after")) << "a space already reformed stands";
  EXPECT_THROW(bed.old.reform(bed.opened, a), RegisterRefused) << "a head already keep-both is refused as before";
}

// (d) Founding a keep-both space by default is refused while a member has not said it reads the
// form, naming it, retryable, with no head built and never a later-write-wins one instead; it
// founds once the member is heard. A later-write-wins space asked for by name founds regardless.
TEST(HeadsRegisterKeepBoth, FoundingAKeepBothSpaceIsRefusedNamingAMemberThatHasNotSaidItReadsTheForm) {
  dannan::test::SteppedWall wall;
  dannan::test::SteppedTime time;
  MemoryTreeNodeStore store;
  auto unread = std::make_shared<std::vector<NodeId>>(std::vector<NodeId>{author(5)});
  RegisterOptions options;
  options.founding = {{"seed", text("s")}};
  options.unread = [unread] { return *unread; };
  const RegisterMap map(options, wall, time);
  const auto spec = map.spec("test/founding");
  try {
    (void)spec.founding(store);
    ADD_FAILURE() << "founded with member 5 not heard";
  } catch (const FormNotRead& refused) {
    EXPECT_EQ(refused.members(), *unread);
    EXPECT_NE(dynamic_cast<const HeadsNotReady*>(&refused), nullptr) << "retryable";
  }
  unread->clear();
  const auto founded = spec.founding(store);
  EXPECT_EQ(RegisterMap::head_of(founded).form.concurrent, ConcurrentRule::keep_both);

  unread->push_back(author(5));
  auto by_name = options;
  by_name.form.concurrent = ConcurrentRule::later_write_wins;
  const RegisterMap old(by_name, wall, time);
  EXPECT_EQ(RegisterMap::head_of(old.spec("test/by-name").founding(store)).form.concurrent, ConcurrentRule::later_write_wins);
}

// 21. A head of a rule byte this build does not know is a form it does not know, not a corrupt
// record: its decode says so (UnknownForm), and a replica answers it not stored, counts it apart
// and warns, serving its own head still.
TEST(HeadsRegisterKeepBoth, AHeadOfAnUnknownRuleIsRefusedAsAnUnknownFormAndCounted) {
  // Tombstones kept for ever, so the window is zero and its bytes read the same in either order.
  RegisterOptions kept;
  kept.form.tombstones = TombstonePolicy::never();
  Bench bench(kept);
  auto a = bench.node(1);
  (void)bench.commit(a, {RegisterOp::put("k", text("v"))});
  Bytes payload(a.record.payload.begin(), a.record.payload.end());
  // The form: stamp, tombstone kind, window (u64), tombstone_wins, then the rule byte.
  const auto& form = RegisterMap::head_of(a.state).form;
  ASSERT_EQ(form.tombstones.window.count(), 0) << "the window's eight bytes are zero in either order";
  std::vector<uint8_t> pattern{static_cast<uint8_t>(form.stamp), static_cast<uint8_t>(form.tombstones.kind)};
  pattern.insert(pattern.end(), 8, 0);
  pattern.push_back(form.tombstone_wins ? 1 : 0);
  pattern.push_back(static_cast<uint8_t>(ConcurrentRule::keep_both));
  const auto at = std::search(payload.begin(), payload.end(), pattern.begin(), pattern.end());
  ASSERT_NE(at, payload.end()) << "the head's form was not found";
  *(at + static_cast<std::ptrdiff_t>(pattern.size() - 1)) = 7;
  EXPECT_THROW((void)bench.map.codec()->decode_full(payload), UnknownForm);

  MapBed bed;
  const auto& sink = bed.bed.sink;
  (void)bed.map.commit(*bed.space, {RegisterOp::put("mine", text("m"))});
  const auto own = bed.space->replica().committed();
  Record later;
  later.generation = own.generation + 1;
  later.previous = own.hash;
  later.payload = payload;
  later.hash = record_hash(later.generation, later.previous, later.payload);
  EXPECT_FALSE(bed.space->replica().store_commit(later, {}));
  EXPECT_EQ(bed.space->replica().diagnostics().unknown_form_refused, 1U);
  EXPECT_EQ(sink->count(dannan::status::LogLevel::warn, "which this build does not know"), 1U) << sink->text();
  EXPECT_EQ(bed.space->replica().committed().hash, own.hash) << "its own head serves";
}

// 24. The worst leaf: every key of a full leaf (entry_max_fanout keys, each as long as the tree
// allows) conflicted between two nodes with the largest registers, eight refs each. The fold's
// every node stays within the node bound, and every key reads its value with the other as its
// sibling. The sizes are reported: they settle the inline threshold of siblings (design section 4).
TEST(HeadsRegisterKeepBoth, TheWorstLeafConflictedOnEveryKeyStaysWithinTheNodeBound) {
  Bench bench;
  const auto& form = bench.map.tree().form();
  const auto fanout = form.limits.entry_max_fanout;
  std::vector<std::string> keys;
  for (uint32_t n = 0; keys.size() < fanout; ++n) {
    auto key = "worst/" + std::to_string(n) + "/";
    key.resize(form.limits.key_max_bytes, 'k');
    const auto bytes = std::span(reinterpret_cast<const uint8_t*>(key.data()), key.size());
    if (!is_tree_boundary(tree_boundary_hash(form.entry_domain, 0, bytes), form.limits.entry_target_fanout)) keys.push_back(std::move(key));
  }
  // Eight, the most a register keeps in its leaf.
  const auto inline_refs = form.limits.child_inline_max;
  auto refs = [&](uint8_t node, size_t key) {
    std::vector<ObjectId> out(inline_refs);
    for (size_t i = 0; i < out.size(); ++i) {
      out[i].bytes[0] = node;
      out[i].bytes[1] = static_cast<uint8_t>(i);
      out[i].bytes[2] = static_cast<uint8_t>(key);
      out[i].bytes[3] = static_cast<uint8_t>(key >> 8);
    }
    return out;
  };
  auto write_all = [&](BenchNode& node, uint8_t fill) {
    for (size_t at = 0; at < keys.size(); at += 32) {
      std::vector<RegisterOp> ops;
      for (size_t i = at; i < std::min(keys.size(), at + 32); ++i)
        ops.push_back(RegisterOp::put(keys[i], Bytes(RegisterMap::value_max_bytes, fill), refs(fill, i)));
      (void)bench.commit(node, std::move(ops));
    }
  };
  auto a = bench.node(1);
  auto b = bench.node(2);
  write_all(a, 'a');
  write_all(b, 'b');
  ASSERT_EQ(bench.leaves(a), 1U) << "the keys must make one full leaf";
  const auto one = bench.map.tree().stats(*RegisterMap::head_of(a.state).root, bench.store);

  (void)bench.fold(a, b);
  const auto two = bench.map.tree().stats(*RegisterMap::head_of(a.state).root, bench.store);
  std::cout << "[ worst leaf ] one register a key: largest node " << one.largest_node_bytes << " bytes, tree " << one.bytes << " bytes; two: largest node "
            << two.largest_node_bytes << " bytes, tree " << two.bytes << " bytes, " << two.child_nodes << " child nodes; the bound " << NodePack::max_node_bytes
            << " bytes\n";
  EXPECT_LE(two.largest_node_bytes, NodePack::max_node_bytes);
  EXPECT_EQ(RegisterMap::head_of(a.state).unsettled, keys.size());
  for (size_t i = 0; i < keys.size(); i += 17) {
    const auto got = bench.get_register(a, keys[i]);
    ASSERT_TRUE(got) << i;
    ASSERT_EQ(got->siblings.size(), 1U) << i;
    EXPECT_EQ(got->value.size(), RegisterMap::value_max_bytes);
    EXPECT_EQ(got->siblings[0].value.size(), RegisterMap::value_max_bytes);
    EXPECT_NE(got->value[0], got->siblings[0].value[0]);
    EXPECT_EQ(got->refs.size(), inline_refs);
    EXPECT_EQ(got->siblings[0].refs.size(), inline_refs);
  }
}

// Every node of a head's tree that bears `magic`.
std::vector<ObjectId> nodes_bearing(Bench& bench, const BenchNode& node, std::string_view magic) {
  std::vector<ObjectId> nodes;
  bench.map.tree().collect_nodes(*RegisterMap::head_of(node.state).root, bench.store, nodes);
  std::vector<ObjectId> out;
  for (const auto& id : nodes) {
    const auto bytes = bench.store.get(id);
    if (bytes && bytes->size() >= 4 && std::string_view(reinterpret_cast<const char*>(bytes->data()), 4) == magic) out.push_back(id);
  }
  return out;
}

// 24 (the spill, a). A later-write-wins leaf holding the largest register is today's bytes,
// written out here field by field: the spill is a keep-both form's alone.
TEST(HeadsRegisterKeepBoth, ALaterWriteWinsLeafOfTheLargestRegisterIsTodaysBytes) {
  Bench bench(later_write_wins());
  auto a = bench.node(1);
  const std::vector<ObjectId> refs{fake_object(1), fake_object(2)};
  (void)bench.commit(a, {RegisterOp::put("k", Bytes(RegisterMap::value_max_bytes, 'v'), refs)});
  const auto held = bench.held(a, "k");
  ASSERT_TRUE(held);
  ASSERT_FALSE(held->dot);
  dannan::net::Writer want;
  want.raw(std::array<uint8_t, 4>{'R', 'G', 'L', '1'});
  want.u32(1);
  want.string("k");
  want.u8(0);  // no flag
  want.u64(held->stamp);
  want.fixed(held->node.bytes);
  want.i64(held->written_ns);
  want.bytes(Bytes(RegisterMap::value_max_bytes, 'v'));
  want.u8(1);  // refs inline
  want.u32(2);
  for (const auto& ref : refs) want.fixed(ref.bytes);
  const auto leaf = bench.store.get(*RegisterMap::head_of(a.state).root);
  ASSERT_TRUE(leaf);
  EXPECT_EQ(*leaf, want.take());
}

// 24 (the spill, b and c). Siblings past the inline threshold go to a spill node the leaf
// names: its objects are counted with the entry and its node is collected and claimed with
// the tree, so nothing spilled is swept; a walk that meets a node it does not know refuses it
// by its magic rather than stepping past it.
TEST(HeadsRegisterKeepBoth, ASpilledSiblingIsCountedCollectedAndClaimed) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  (void)bench.commit(a, {RegisterOp::put("k", Bytes(RegisterMap::value_max_bytes, 'a'), {fake_object(1)})});
  (void)bench.commit(b, {RegisterOp::put("k", Bytes(RegisterMap::value_max_bytes, 'b'), {fake_object(2)})});
  const auto before = *RegisterMap::head_of(a.state).root;
  (void)bench.fold(a, b);
  const auto root = *RegisterMap::head_of(a.state).root;

  const auto spills = nodes_bearing(bench, a, "RGS1");
  ASSERT_EQ(spills.size(), 1U) << "a 64 KiB sibling is past the inline threshold";
  const auto leaf = bench.store.get(root);
  ASSERT_TRUE(leaf);
  EXPECT_LT(leaf->size(), RegisterMap::value_max_bytes + 4096U) << "the leaf holds one value, not two";

  const auto held = bench.held(a, "k");
  ASSERT_TRUE(held);
  ASSERT_EQ(held->siblings.size(), 1U);
  const auto references = bench.map.tree().references(*held);
  for (const auto seed : {1, 2}) EXPECT_NE(std::find(references.data.begin(), references.data.end(), fake_object(seed)), references.data.end()) << seed;
  EXPECT_NE(std::find(references.children.begin(), references.children.end(), spills[0]), references.children.end()) << "the census counts the spill node";

  std::vector<ObjectId> claimed;
  bench.map.tree().collect_changes(before, root, bench.store, claimed);
  EXPECT_NE(std::find(claimed.begin(), claimed.end(), spills[0]), claimed.end()) << "the commit claims the spill node";
  const auto children = bench.map.tree().node_children(*leaf);
  EXPECT_NE(std::find(children.begin(), children.end(), TreeNodeChild{false, spills[0]}), children.end());
  const auto spill = bench.store.get(spills[0]);
  ASSERT_TRUE(spill);
  const auto spilled = bench.map.tree().node_children(*spill);
  const auto sibling_ref = held->siblings[0].refs.at(0);
  EXPECT_NE(std::find(spilled.begin(), spilled.end(), TreeNodeChild{true, sibling_ref}), spilled.end());

  auto refused = [](const std::function<void()>& run, std::string_view magic) {
    try {
      run();
      ADD_FAILURE() << "a node of " << magic << " was not refused";
    } catch (const DecodeError& error) {
      EXPECT_NE(std::string(error.what()).find(magic), std::string::npos) << error.what();
    }
  };
  Bytes unknown = text("QQQ1");
  unknown.resize(64);
  refused([&] { (void)bench.map.tree().node_children(unknown); }, "QQQ1");
  refused(
      [&] {
        Bytes out;
        TreeChildReader(bench.store, bench.map.tree().form()).read(spills[0], out, 1);
      },
      "RGS1");
}

// 24 (the spill, d). One key with more siblings than one spill node holds: the spill is a
// sequence of two nodes or more, each within its bound, and every sibling reads back.
TEST(HeadsRegisterKeepBoth, SiblingsPastOneSpillNodesBoundGoToASecond) {
  constexpr size_t spill_bound = 1U << 20;  // the keep-both form's spill node
  constexpr uint8_t writers = 18;           // seventeen 64 KiB siblings pass the bound
  Bench bench;
  std::vector<BenchNode> nodes;
  for (uint8_t n = 1; n <= writers; ++n) {
    nodes.push_back(bench.node(n));
    (void)bench.commit(nodes.back(), {RegisterOp::put("k", Bytes(RegisterMap::value_max_bytes, static_cast<uint8_t>('A' + n)), {fake_object(n)})});
  }
  for (size_t n = 1; n < nodes.size(); ++n) (void)bench.fold(nodes[0], nodes[n]);
  const auto spills = nodes_bearing(bench, nodes[0], "RGS1");
  EXPECT_GE(spills.size(), 2U);
  for (const auto& id : spills) EXPECT_LE(bench.store.get(id)->size(), spill_bound);
  const auto got = bench.get_register(nodes[0], "k");
  ASSERT_TRUE(got);
  ASSERT_EQ(got->siblings.size(), writers - 1U);
  std::set<uint8_t> fills{got->value.at(0)};
  for (const auto& sibling : got->siblings) {
    EXPECT_EQ(sibling.value.size(), RegisterMap::value_max_bytes);
    fills.insert(sibling.value.at(0));
  }
  EXPECT_EQ(fills.size(), writers) << "every writer's value is held once";
  const auto references = bench.map.tree().references(*bench.held(nodes[0], "k"));
  for (uint8_t n = 1; n <= writers; ++n) EXPECT_NE(std::find(references.data.begin(), references.data.end(), fake_object(n)), references.data.end()) << int(n);
}

// 26. The merge is commutative, associative and idempotent, and two reconcilers of a pair
// mint one commit.
TEST(HeadsRegisterKeepBoth, TheMergeIsCommutativeAssociativeAndIdempotent) {
  Bench bench;
  const auto a = [&] {
    auto node = bench.node(1);
    (void)bench.commit(node, {RegisterOp::put("k", text("a")), RegisterOp::put("ka", text("a"))});
    return node;
  }();
  const auto b = [&] {
    auto node = bench.node(2);
    (void)bench.commit(node, {RegisterOp::put("k", text("b")), RegisterOp::put("kb", text("b"), {fake_object(2)})});
    return node;
  }();
  const auto c = [&] {
    auto node = bench.node(3);
    (void)bench.commit(node, {RegisterOp::put("k", text("c")), RegisterOp::remove("ka")});
    return node;
  }();

  MemoryTreeNodeStore one = bench.store;
  MemoryTreeNodeStore other = bench.store;
  Record first;
  Record second;
  const auto result = bench.fold_on(a, b, one, first);
  (void)bench.fold_on(b, a, other, second);
  ASSERT_TRUE(result.state) << result.why;
  EXPECT_EQ(first.hash, second.hash);
  const auto& primary = a.record.hash < b.record.hash ? a : b;
  ASSERT_FALSE(result.delta.empty());
  EXPECT_EQ(magic_of(result.delta), "DGRGDLT2");
  EXPECT_EQ(bench.map.codec()->encode_full(bench.map.codec()->apply_delta(primary.state, result.delta, &one)),
            Bytes(first.payload.begin(), first.payload.end()));

  auto a1 = a, b1 = b, c1 = c;
  bench.fold(a1, b1);
  bench.fold(a1, c1);
  auto a2 = a, b2 = b, c2 = c;
  bench.fold(b2, c2);
  bench.fold(a2, b2);
  const auto& left = RegisterMap::head_of(a1.state);
  const auto& right = RegisterMap::head_of(a2.state);
  EXPECT_EQ(left.root, right.root);
  EXPECT_EQ(left.clock, right.clock);
  EXPECT_EQ(left.unsettled, right.unsettled);
  EXPECT_EQ(left.unsettled, 2U);
  EXPECT_EQ(left.widest, 3U);
  EXPECT_EQ(sorted(values_of(bench.get(a1, "k"))), (std::vector<Bytes>{text("a"), text("b"), text("c")}));
  EXPECT_EQ(values_of(bench.get(a1, "k")), values_of(bench.get(a2, "k")));
  EXPECT_FALSE(bench.get(a1, "ka") && bench.get(a1, "ka")->siblings.empty()) << "a put against a remove is a conflict";

  // A head merged again with one it already holds changes nothing of the tree.
  auto a3 = a1, b3 = b;
  bench.fold(a3, b3);
  EXPECT_EQ(RegisterMap::head_of(a3.state).root, left.root);
  EXPECT_EQ(RegisterMap::head_of(a3.state).unsettled, left.unsettled);
}

// 3. A remove against a put is a conflict whichever is the value; where the tombstone is
// the value a get answers absent, and the entry is read and listed with the put beside it.
TEST(HeadsRegisterKeepBoth, ARemoveAgainstAPutIsAConflictWhicheverIsTheValue) {
  {
    Bench bench;
    auto a = bench.node(1);
    auto b = bench.node(2);
    (void)bench.commit(a, {RegisterOp::put("x", text("x"))});
    const auto removed = bench.commit(a, {RegisterOp::remove("k")}).versions.at("k");
    const auto written = bench.commit(b, {RegisterOp::put("k", text("the put"))}).versions.at("k");
    ASSERT_LT(written, removed);
    bench.fold(a, b);
    for (const auto* node : {&a, &b}) {
      EXPECT_FALSE(bench.get(*node, "k")) << "the remove is the value: a host reading only the value sees it win";
      const auto entry = bench.get_register(*node, "k");
      ASSERT_TRUE(entry);
      EXPECT_TRUE(entry->tombstone);
      ASSERT_EQ(entry->siblings.size(), 1U);
      EXPECT_EQ(entry->siblings.front().value, text("the put"));
      Budget budget;
      const auto page = bench.map.list(node->view(), "k", {}, budget, bench.store);
      ASSERT_EQ(page.items.size(), 1U) << "a mirror built from the list sees the held put";
      EXPECT_TRUE(page.items.front().second.tombstone);
      EXPECT_EQ(page.items.front().second.siblings.size(), 1U);
    }
  }
  {
    Bench bench;
    auto a = bench.node(1);
    auto b = bench.node(2);
    const auto removed = bench.commit(a, {RegisterOp::remove("k")}).versions.at("k");
    (void)bench.commit(b, {RegisterOp::put("y", text("y"))});
    const auto written = bench.commit(b, {RegisterOp::put("k", text("the put"))}).versions.at("k");
    ASSERT_LT(removed, written);
    bench.fold(a, b);
    for (const auto* node : {&a, &b}) {
      const auto held = bench.get(*node, "k");
      ASSERT_TRUE(held);
      EXPECT_EQ(held->value, text("the put"));
      ASSERT_EQ(held->siblings.size(), 1U);
      EXPECT_TRUE(held->siblings.front().tombstone);
    }
  }
}

// 7. An entry holds at most one register per author chain, over repeated splits: a node
// writes nothing more to an entry it sees unsettled, and each settle replaces what it saw.
TEST(HeadsRegisterKeepBoth, AnEntryHoldsAtMostOneRegisterPerAuthorChainOverRepeatedSplits) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  auto c = bench.node(3);
  (void)bench.commit(a, {RegisterOp::put("k", text("0 a"))});
  (void)bench.commit(b, {RegisterOp::put("k", text("0 b"))});
  (void)bench.commit(c, {RegisterOp::put("k", text("0 c"))});
  for (int round = 0; round < 4; ++round) {
    bench.fold(a, b);
    bench.fold(a, c);
    bench.fold(b, c);
    const auto tag = std::to_string(round);
    for (auto* node : {&a, &b, &c}) {
      EXPECT_EQ(sorted(values_of(bench.get(*node, "k"))), (std::vector<Bytes>{text(tag + " a"), text(tag + " b"), text(tag + " c")})) << "round " << round;
      EXPECT_TRUE(refusal_of(bench, *node, RegisterOp::put("k", text("blind")))) << "round " << round;
      EXPECT_EQ(RegisterMap::head_of(node->state).widest, 3U);
    }
    const auto next = std::to_string(round + 1);
    (void)settle(bench, a, "k", next + " a");
    (void)settle(bench, b, "k", next + " b");
    (void)settle(bench, c, "k", next + " c");
  }
}

// Keep-both design section 12, case 18b: node 1 is put back from a reverted snapshot and writes
// k2 under the number its write of k1 had, which node 2's head already covers. Told the heads
// fork, the merge trusts no coverage: k2 is kept, beside k1.
TEST(HeadsRegisterKeepBoth, AtAForkARegisterWhoseDotTheOtherClockCoversIsKept) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  auto reverted = a;
  (void)bench.commit(a, {RegisterOp::put("k1", text("first"))});
  const auto first = bench.get_register(a, "k1");
  (void)bench.commit(b, {RegisterOp::put("b", text("b"))});
  bench.fold(a, b);
  (void)bench.commit(reverted, {RegisterOp::put("k2", text("again"))});
  const auto again = bench.get_register(reverted, "k2");
  ASSERT_TRUE(first && again);
  ASSERT_EQ(again->dot, first->dot) << "the reverted node issues its number again; the case proves nothing";
  Record record;
  const auto result = bench.fold_on(b, reverted, bench.store, record, true);
  ASSERT_TRUE(result.state) << result.why;
  BenchNode merged = b;
  merged.record = record;
  merged.state = result.state;
  const auto k2 = bench.get(merged, "k2");
  ASSERT_TRUE(k2) << "the write made after the revert is lost";
  EXPECT_EQ(k2->value, text("again"));
  const auto k1 = bench.get(merged, "k1");
  ASSERT_TRUE(k1);
  EXPECT_EQ(k1->value, text("first"));
}

// The walk that tells a fork is asked for only by a space that keeps both: a later-write-wins
// one never holds a keep-both head, so no fork changes its merge.
TEST(HeadsRegisterKeepBoth, OnlyASpaceThatKeepsBothAsksWhetherTheHeadsFork) {
  dannan::test::SteppedWall wall;
  dannan::test::SteppedTime time;
  EXPECT_TRUE(RegisterMap({}, wall, time).merge()->reads_fork());
  EXPECT_FALSE(RegisterMap(later_write_wins(), wall, time).merge()->reads_fork());
}

// docs/guide/restore.md, the fork rule's limits 1 and 3: a host's retry of one write, taken by two
// nodes while they are apart, raises the host's entry of both clocks, so the heads are told as a
// fork. A node that keeps less history merges them as no fork; when its merge meets one that kept
// both, the write is still held: each register bears its own node's dot, which the other side's
// clock does not cover, so neither merge has a register to drop.
// A pin, never red: it holds because a register bears its own node's dot and never the host's
// identity. A change that makes a register carry the host's identity makes the two retried
// registers share a dot the other clock covers, and must make this test fail first.
TEST(HeadsRegisterKeepBoth, AHostRetryToldAsAForkKeepsItsWriteThroughANonForkMerge) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  bench.identity = ExternalIdentity{author(9), 1};
  (void)bench.commit(a, {RegisterOp::put("k", text("the write"))});
  (void)bench.commit(b, {RegisterOp::put("k", text("the write"))});
  bench.identity.reset();
  for (const auto* node : {&a, &b}) {
    const auto clock = bench.map.codec()->head_fields(node->state).clock;
    const auto host = clock.find(author(9));
    ASSERT_TRUE(host != clock.end() && host->second == 1U) << "the retry did not raise the host's entry; the case proves nothing";
  }
  const auto from_a = bench.get_register(a, "k");
  const auto from_b = bench.get_register(b, "k");
  ASSERT_TRUE(from_a && from_b);
  ASSERT_FALSE(from_a->dot == from_b->dot) << "each node writes under its own dot";

  const auto merged = [&](const BenchNode& left, const BenchNode& right, bool fork) {
    Record record;
    const auto result = bench.fold_on(left, right, bench.store, record, fork);
    EXPECT_TRUE(result.state) << result.why;
    BenchNode out = left;
    out.record = record;
    out.state = result.state;
    return out;
  };
  const auto expect_the_write = [&](const BenchNode& node, const std::string& where) {
    const auto read = bench.get(node, "k");
    ASSERT_TRUE(read) << where << ": the write is lost";
    for (const auto& value : values_of(read)) EXPECT_EQ(value, text("the write")) << where;
  };
  const auto kept = merged(a, b, true);
  expect_the_write(kept, "the merge told the fork");
  const auto lesser = merged(a, b, false);
  expect_the_write(lesser, "the merge of the node with less history");
  expect_the_write(merged(kept, lesser, false), "the two merges folded as no fork");
  expect_the_write(merged(kept, lesser, true), "the two merges folded as a fork");
}
// 2. A three-way split with a partial heal first: three registers, one value on every node.
TEST(HeadsRegisterKeepBoth, AThreeWaySplitWithAPartialHealHoldsThreeRegisters) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  auto c = bench.node(3);
  const auto from_a = bench.commit(a, {RegisterOp::put("k", text("from a"), {fake_object(1)})}).versions.at("k");
  const auto from_b = bench.commit(b, {RegisterOp::put("k", text("from b"), {fake_object(2)})}).versions.at("k");
  const auto from_c = bench.commit(c, {RegisterOp::put("k", text("from c"), {fake_object(3)})}).versions.at("k");
  bench.fold(a, b);
  EXPECT_EQ(values_of(bench.get(a, "k")).size(), 2U);
  bench.fold(a, c);
  bench.fold(b, c);
  const auto expected = values_of(bench.get(a, "k"));
  ASSERT_EQ(expected.size(), 3U);
  for (const auto* node : {&a, &b, &c}) {
    const auto read = bench.get(*node, "k");
    ASSERT_TRUE(read);
    EXPECT_EQ(read->version(), std::max({from_a, from_b, from_c}));
    EXPECT_EQ(values_of(read), expected) << "one value and one order on every node";
    EXPECT_EQ(sorted(values_of(read)), (std::vector<Bytes>{text("from a"), text("from b"), text("from c")}));
    ASSERT_EQ(read->siblings.size(), 2U);
    EXPECT_GT(read->siblings[0].version(), read->siblings[1].version());
    EXPECT_EQ(RegisterMap::head_of(node->state).unsettled, 1U);
    EXPECT_EQ(RegisterMap::head_of(node->state).widest, 3U);
    auto named = bench.map.named_objects(node->view(), bench.store);
    EXPECT_EQ(named.size(), 3U) << "every register of the entry keeps its objects named";
    Budget budget;
    const auto page = bench.map.unsettled(node->view(), "", {}, budget, bench.store);
    ASSERT_EQ(page.items.size(), 1U);
    EXPECT_EQ(page.items.front().first, "k");
    EXPECT_EQ(values_of(page.items.front().second), expected);
  }
}

// 9. Each expectation against an entry with siblings is refused with the entry and the
// reason as a value; a settle naming exactly its registers passes. On an entry of one
// register its token passes and any other is stale.
TEST(HeadsRegisterKeepBoth, EveryExpectationAgainstAnUnsettledEntryIsRefusedButASettleNamingItsRegisters) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  (void)bench.commit(a, {RegisterOp::put("k", text("from a"))});
  (void)bench.commit(b, {RegisterOp::put("k", text("from b"))});
  bench.fold(a, b);
  const auto read = bench.get_register(a, "k");
  ASSERT_TRUE(read);
  ASSERT_EQ(read->siblings.size(), 1U);
  const auto tokens = RegisterMap::tokens(*read);
  ASSERT_EQ(tokens.size(), 2U);
  EXPECT_NE(tokens[0], tokens[1]);

  const auto unsettled_with_the_entry = [&](const std::optional<RegisterConflict>& conflict, const char* what) {
    ASSERT_TRUE(conflict) << what;
    EXPECT_EQ(conflict->kind(), RegisterConflictKind::unsettled) << what;
    EXPECT_EQ(conflict->key(), "k");
    ASSERT_TRUE(conflict->found()) << what;
    EXPECT_EQ(conflict->found()->value, read->value);
    ASSERT_EQ(conflict->conflicted().size(), 1U) << what;
    const auto& entry = conflict->conflicted().front().entry;
    ASSERT_EQ(entry.size(), 2U) << what;
    EXPECT_EQ(entry[0].token, tokens[0]);
    EXPECT_EQ(entry[1].token, tokens[1]);
    EXPECT_EQ(entry[0].value.value, read->value);
    EXPECT_EQ(entry[1].value.value, read->siblings.front().value);
  };
  unsettled_with_the_entry(refusal_of(bench, a, RegisterOp::put("k", text("blind"))), "any");
  unsettled_with_the_entry(refusal_of(bench, a, RegisterOp::put("k", text("at"), {}, {}, RegisterExpect::at(read->version()))), "at the value's version");
  unsettled_with_the_entry(refusal_of(bench, a, RegisterOp::put("k", text("absent"), {}, {}, RegisterExpect::absent())), "absent");
  unsettled_with_the_entry(refusal_of(bench, a, RegisterOp::remove("k")), "a blind remove");

  const auto partial = refusal_of(bench, a, RegisterOp::put("k", text("half"), {}, {}, RegisterExpect::settling({tokens[0]})));
  ASSERT_TRUE(partial);
  EXPECT_EQ(partial->kind(), RegisterConflictKind::stale);
  ASSERT_EQ(partial->conflicted().size(), 1U);
  EXPECT_EQ(partial->conflicted().front().entry.size(), 2U);

  (void)bench.commit(a, {RegisterOp::put("k", text("settled"), {}, {}, RegisterExpect::settling({tokens[1], tokens[0]}))});
  const auto after = bench.get_register(a, "k");
  ASSERT_TRUE(after);
  EXPECT_EQ(after->value, text("settled"));
  EXPECT_TRUE(after->siblings.empty());
  EXPECT_EQ(RegisterMap::head_of(a.state).unsettled, 0U);
  EXPECT_EQ(RegisterMap::head_of(a.state).widest, 0U);

  const auto one = RegisterMap::tokens(*after);
  ASSERT_EQ(one.size(), 1U);
  const auto stale = refusal_of(bench, a, RegisterOp::put("k", text("stale"), {}, {}, RegisterExpect::settling({tokens[0]})));
  ASSERT_TRUE(stale);
  EXPECT_EQ(stale->kind(), RegisterConflictKind::stale);
  ASSERT_EQ(stale->conflicted().size(), 1U);
  ASSERT_EQ(stale->conflicted().front().entry.size(), 1U);
  EXPECT_EQ(stale->conflicted().front().entry.front().token, one.front());
  (void)bench.commit(a, {RegisterOp::put("k", text("again"), {}, {}, RegisterExpect::settling(one))});
  EXPECT_EQ(bench.get(a, "k")->value, text("again"));
  EXPECT_EQ(RegisterExpect::settling({}).kind, RegisterExpect::Kind::absent);
  EXPECT_TRUE(refusal_of(bench, a, RegisterOp::put("k", text("none"), {}, {}, RegisterExpect::settling({}))));
}

// 12. A tombstone older than the window on one side of a split and a put on the other: both
// kept at the heal, because the tombstone is not swept until every holder's last reported head
// covers it. Once they all do, the window sweeps it as before.
TEST(HeadsRegisterKeepBoth, ATombstonePastItsWindowWaitsForEveryHolderAndAPutFromASplitIsKeptBesideIt) {
  Bench bench(windowed(1h));
  auto a = bench.node(1);
  auto b = bench.node(2);
  (void)bench.commit(a, {RegisterOp::put("k", text("old")), RegisterOp::put("gone", text("old"))});
  bench.fold(a, b);
  // The split: b holds what both had, and a removes the key.
  bench.covered = bench.map.codec()->head_fields(b.state).clock;
  (void)bench.commit(a, {RegisterOp::remove("k")});
  bench.wall.advance(2h);
  (void)bench.commit(a, {RegisterOp::put("other", text("o"))});
  ASSERT_TRUE(bench.held(a, "k")) << "the tombstone was swept while a holder had not seen it";
  EXPECT_TRUE(bench.held(a, "k")->tombstone);

  (void)bench.commit(b, {RegisterOp::put("k", text("theirs"))});
  bench.fold(a, b);
  const auto entry = bench.held(a, "k");
  ASSERT_TRUE(entry);
  EXPECT_EQ(entry->siblings.size(), 1U) << "the put and the remove are both kept at the heal";
  EXPECT_EQ(RegisterMap::head_of(a.state).unsettled, 1U);

  // Every holder has covered a's remove of the other key: past the window, it goes.
  (void)bench.commit(a, {RegisterOp::remove("gone")});
  bench.covered = bench.map.codec()->head_fields(a.state).clock;
  bench.wall.advance(2h);
  (void)bench.commit(a, {RegisterOp::put("another", text("o"))});
  EXPECT_FALSE(bench.held(a, "gone")) << "a tombstone every holder covered outlived its window";
  ASSERT_TRUE(bench.held(a, "k")) << "the unsettled entry was swept";
}

// What an old copy brings back once a tombstone is swept: a register the remover had seen stays
// gone, its dot being in the clock; a put the remover never saw comes back alone, with no
// tombstone left to stand beside it (add wins; docs/guide/registers.md).
TEST(HeadsRegisterKeepBoth, AnOldCopyBringsBackOnlyThePutsTheRemoverNeverSaw) {
  Bench bench(windowed(1h));
  auto a = bench.node(1);
  auto b = bench.node(2);
  (void)bench.commit(a, {RegisterOp::put("seen", text("old")), RegisterOp::put("k", text("old"))});
  bench.fold(a, b);
  (void)bench.commit(b, {RegisterOp::put("k", text("unseen"))});
  (void)bench.commit(a, {RegisterOp::remove("seen"), RegisterOp::remove("k")});
  bench.covered = bench.map.codec()->head_fields(a.state).clock;  // b is counted as no holder
  bench.wall.advance(2h);
  (void)bench.commit(a, {RegisterOp::put("other", text("o"))});
  ASSERT_FALSE(bench.held(a, "k"));
  ASSERT_FALSE(bench.held(a, "seen"));

  bench.fold(a, b);
  EXPECT_FALSE(bench.held(a, "seen")) << "a register the remover had seen came back";
  const auto k = bench.held(a, "k");
  ASSERT_TRUE(k);
  EXPECT_EQ(k->value, text("unseen"));
  EXPECT_FALSE(k->tombstone);
  EXPECT_TRUE(k->siblings.empty());
}

// 13. A commit of several keys with conflicted ones is refused whole, every conflicted
// entry in the refusal; one commit settles them and puts another key.
TEST(HeadsRegisterKeepBoth, ACommitWithConflictedKeysIsRefusedWholeNamingEachAndOneCommitSettlesThem) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  (void)bench.commit(a, {RegisterOp::put("k1", text("a1")), RegisterOp::put("k2", text("a2"))});
  (void)bench.commit(b, {RegisterOp::put("k1", text("b1")), RegisterOp::put("k2", text("b2"))});
  bench.fold(a, b);
  try {
    auto copy = a;
    (void)bench.commit(copy, {RegisterOp::put("free", text("f")), RegisterOp::put("k1", text("x")), RegisterOp::put("k2", text("y"))});
    ADD_FAILURE() << "a commit touching unsettled keys passed";
  } catch (const RegisterConflict& conflict) {
    ASSERT_EQ(conflict.conflicted().size(), 2U);
    EXPECT_EQ(conflict.conflicted()[0].key, "k1");
    EXPECT_EQ(conflict.conflicted()[1].key, "k2");
    for (const auto& conflicted : conflict.conflicted()) {
      EXPECT_EQ(conflicted.kind, RegisterConflictKind::unsettled);
      EXPECT_EQ(conflicted.entry.size(), 2U);
    }
  }
  EXPECT_FALSE(bench.get(a, "free"));

  (void)bench.commit(a, {RegisterOp::put("k1", text("s1"), {}, {}, RegisterExpect::settling(tokens_of(bench.get_register(a, "k1")))),
                         RegisterOp::remove("k2", RegisterExpect::settling(tokens_of(bench.get_register(a, "k2")))), RegisterOp::put("free", text("f"))});
  bench.fold(a, b);
  for (const auto* node : {&a, &b}) {
    EXPECT_EQ(values_of(bench.get(*node, "k1")), (std::vector<Bytes>{text("s1")}));
    EXPECT_FALSE(bench.get(*node, "k2"));
    const auto removed = bench.get_register(*node, "k2");
    ASSERT_TRUE(removed);
    EXPECT_TRUE(removed->tombstone);
    EXPECT_TRUE(removed->siblings.empty());
    EXPECT_TRUE(bench.get(*node, "free"));
    EXPECT_EQ(RegisterMap::head_of(node->state).unsettled, 0U);
  }
}

// 14. Equal versions with different bytes are two registers with two tokens: a version
// names neither, a settle names both. One dot with two contents (a forked chain) likewise.
TEST(HeadsRegisterKeepBoth, EqualVersionsWithOtherBytesAreTwoTokensAndASettleNamesThem) {
  for (const bool forked : {false, true}) {
    Bench bench;
    auto a = bench.node(1);
    auto again = forked ? bench.node(1) : bench.node(1, 9);
    const auto one = bench.commit(a, {RegisterOp::put("k", text("aaa"))}).versions.at("k");
    const auto two = bench.commit(again, {RegisterOp::put("k", text("zzz"))}).versions.at("k");
    ASSERT_EQ(one, two);
    const auto result = bench.fold(a, again);
    EXPECT_EQ(result.conflicts_created, 1U) << forked;
    const auto read = bench.get(a, "k");
    ASSERT_TRUE(read);
    ASSERT_EQ(read->siblings.size(), 1U) << forked;
    EXPECT_EQ(read->version(), read->siblings.front().version());
    const auto tokens = RegisterMap::tokens(*read);
    EXPECT_GT(tokens[0], tokens[1]) << "past the version the order is the token's";
    EXPECT_EQ(values_of(bench.get(again, "k")), values_of(read));
    const auto by_version = refusal_of(bench, a, RegisterOp::put("k", text("x"), {}, {}, RegisterExpect::at(one)));
    ASSERT_TRUE(by_version);
    EXPECT_EQ(by_version->kind(), RegisterConflictKind::unsettled);
    (void)bench.commit(a, {RegisterOp::put("k", text("zzz"), {}, {}, RegisterExpect::settling(tokens))});
    EXPECT_EQ(values_of(bench.get(a, "k")), (std::vector<Bytes>{text("zzz")}));
  }
}

// 4. A settle: one register on every node after, and only what it kept is named.
TEST(HeadsRegisterKeepBoth, ASettleLeavesOneRegisterAndNamesOnlyWhatItKept) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  const auto of_a = fake_object(1);
  const auto of_b = fake_object(2);
  (void)bench.commit(a, {RegisterOp::put("k", text("a"), {of_a})});
  (void)bench.commit(b, {RegisterOp::put("k", text("b"), {of_b})});
  const auto result = bench.fold(a, b);
  const auto& claimed = result.claims.data;
  EXPECT_NE(std::find(claimed.begin(), claimed.end(), of_a), claimed.end()) << "the merge claims both sides' objects";
  EXPECT_NE(std::find(claimed.begin(), claimed.end(), of_b), claimed.end());
  EXPECT_EQ(bench.map.named_objects(a.view(), bench.store), (std::vector<ObjectId>{std::min(of_a, of_b), std::max(of_a, of_b)}));

  (void)settle(bench, a, "k", "kept", {of_a});
  EXPECT_EQ(bench.map.named_objects(a.view(), bench.store), (std::vector<ObjectId>{of_a}));
  bench.fold(a, b);
  for (const auto* node : {&a, &b}) {
    EXPECT_EQ(values_of(bench.get(*node, "k")), (std::vector<Bytes>{text("kept")}));
    EXPECT_EQ(bench.map.named_objects(node->view(), bench.store), (std::vector<ObjectId>{of_a}));
    EXPECT_EQ(RegisterMap::head_of(node->state).unsettled, 0U);
  }
}

// 5. Two settles of one entry in a split: differently, a conflict of the two settles and
// nothing of what they settled; alike, one register.
TEST(HeadsRegisterKeepBoth, TwoSettlesOfOneEntryInASplitAreAConflictOfTwoAndAlikeAreOne) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  (void)bench.commit(a, {RegisterOp::put("k", text("from a"))});
  (void)bench.commit(b, {RegisterOp::put("k", text("from b"))});
  bench.fold(a, b);
  (void)settle(bench, a, "k", "settled by a");
  (void)settle(bench, b, "k", "settled by b");
  bench.fold(a, b);
  for (const auto* node : {&a, &b}) EXPECT_EQ(sorted(values_of(bench.get(*node, "k"))), (std::vector<Bytes>{text("settled by a"), text("settled by b")}));
  (void)settle(bench, a, "k", "alike");
  (void)settle(bench, b, "k", "alike");
  bench.fold(a, b);
  for (const auto* node : {&a, &b}) {
    EXPECT_EQ(values_of(bench.get(*node, "k")), (std::vector<Bytes>{text("alike")}));
    EXPECT_EQ(RegisterMap::head_of(node->state).unsettled, 0U);
  }
}

// 15. The value expired with a live sibling: the sibling is read, and is the one register
// a write then meets.
TEST(HeadsRegisterKeepBoth, AnExpiredValueYieldsToItsLiveSibling) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  const auto expiry = bench.map.now() + std::chrono::duration_cast<std::chrono::nanoseconds>(1min).count();
  (void)bench.commit(b, {RegisterOp::put("x", text("x"))});
  const auto stays = bench.commit(a, {RegisterOp::put("k", text("stays"))}).versions.at("k");
  const auto lapses = bench.commit(b, {RegisterOp::put("k", text("lapses"), {}, expiry)}).versions.at("k");
  ASSERT_LT(stays, lapses);
  bench.fold(a, b);
  EXPECT_EQ(values_of(bench.get(a, "k")), (std::vector<Bytes>{text("lapses"), text("stays")}));
  bench.wall.advance(2min);
  for (const auto* node : {&a, &b}) EXPECT_EQ(values_of(bench.get(*node, "k")), (std::vector<Bytes>{text("stays")}));
  (void)bench.commit(a, {RegisterOp::put("k", text("next"))});
  EXPECT_EQ(values_of(bench.get(a, "k")), (std::vector<Bytes>{text("next")}));
  EXPECT_EQ(RegisterMap::head_of(a.state).unsettled, 0U);
}

// 10. The collector frees neither side's objects while the entry is unsettled: the head names
// every register's refs, which is what the register spaces' provider answers the collector
// (NodeMaintenance.TheRegisterSpacesAnswerWhatTheirHeadsName), and a settle releases only what
// it did not keep.
TEST(HeadsRegisterKeepBoth, TheObjectsOfEverySideStayNamedWhileTheEntryIsUnsettled) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  const auto mine = fake_object(41);
  const auto theirs = fake_object(42);
  (void)bench.commit(a, {RegisterOp::put("k", text("mine"), {mine})});
  (void)bench.commit(b, {RegisterOp::put("k", text("theirs"), {theirs})});
  bench.fold(a, b);
  bench.fold(b, a);
  const std::vector<ObjectId> both{std::min(mine, theirs), std::max(mine, theirs)};
  EXPECT_EQ(bench.map.named_objects(a.view(), bench.store), both) << "a side's objects went unnamed at the heal";
  EXPECT_EQ(bench.map.named_objects(b.view(), bench.store), both);

  (void)settle(bench, a, "k", "settled", {theirs});
  EXPECT_EQ(bench.map.named_objects(a.view(), bench.store), std::vector<ObjectId>{theirs});
}

// 11. A tombstone in an unsettled entry outlives the tombstone window, as the value or as
// a sibling: the window never settles a key.
TEST(HeadsRegisterKeepBoth, ATombstoneInAnUnsettledEntryOutlivesTheTombstoneWindow) {
  Bench bench(windowed(1h));
  auto a = bench.node(1);
  auto b = bench.node(2);
  (void)bench.commit(a, {RegisterOp::remove("sibling")});
  (void)bench.commit(a, {RegisterOp::remove("value")});
  (void)bench.commit(b, {RegisterOp::put("sibling", text("put")), RegisterOp::put("value", text("put"))});
  bench.fold(a, b);
  ASSERT_TRUE(bench.held(a, "sibling"));
  ASSERT_FALSE(bench.held(a, "sibling")->tombstone);
  ASSERT_TRUE(bench.held(a, "value")->tombstone);
  bench.wall.advance(2h);
  (void)bench.commit(a, {RegisterOp::put("other", text("o"))});
  ASSERT_EQ(bench.leaves(a), 1U) << "the commit swept the leaf both keys are in";
  for (const char* key : {"sibling", "value"}) {
    const auto held = bench.held(a, key);
    ASSERT_TRUE(held) << key;
    EXPECT_EQ(held->siblings.size(), 1U) << key;
  }
}

// 16. A member that loses its disk and writes again under its node id with a fresh author
// chain: its earlier write, held by a peer, is kept beside the new one though their
// versions are equal.
TEST(HeadsRegisterKeepBoth, AWriteFromBeforeADiskLossIsKeptBesideTheSameNodesLaterWrite) {
  Bench bench;
  auto b = bench.node(2);
  auto c = bench.node(3);
  const auto earlier = bench.commit(b, {RegisterOp::put("k", text("before the loss"))}).versions.at("k");
  (void)bench.commit(c, {RegisterOp::put("other", text("c"))});
  bench.fold(b, c);
  auto reborn = bench.node(2, 22);
  const auto later = bench.commit(reborn, {RegisterOp::put("k", text("after the loss"))}).versions.at("k");
  ASSERT_EQ(earlier, later) << "the stamp repeats: a version does not tell the two apart";
  bench.fold(reborn, c);
  for (const auto* node : {&reborn, &c}) {
    const auto read = bench.get(*node, "k");
    ASSERT_TRUE(read);
    EXPECT_EQ(sorted(values_of(read)), (std::vector<Bytes>{text("after the loss"), text("before the loss")}));
    const auto tokens = RegisterMap::tokens(*read);
    ASSERT_EQ(tokens.size(), 2U);
    EXPECT_NE(tokens[0], tokens[1]);
  }
}

// Section 6's known non-associativity. Two registers alike in content, one of which a third
// node saw and overwrote: merging the alike pair first keeps one register, the overwrite;
// merging the overwrite with the one it saw first keeps the other of the pair beside it.
// Nothing a writer had not seen is lost in either, and the two results merge to one.
TEST(HeadsRegisterKeepBoth, AnOverwriteOfOneOfAnAlikePairConvergesWhicheverPairIsMergedFirst) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  (void)bench.commit(a, {RegisterOp::put("k", text("alike"))});
  (void)bench.commit(b, {RegisterOp::put("k", text("alike"))});
  // The third node saw the second's write, and overwrote it.
  BenchNode c{author(3), author(3), b.record, b.state};
  (void)bench.commit(c, {RegisterOp::put("k", text("over"))});

  auto a1 = a, b1 = b, c1 = c;
  bench.fold(a1, b1);
  ASSERT_EQ(bench.get(a1, "k")->node, b.id) << "of the alike pair the greater is kept: the one the third node saw";
  bench.fold(a1, c1);
  EXPECT_EQ(values_of(bench.get(a1, "k")), (std::vector<Bytes>{text("over")}));
  EXPECT_EQ(RegisterMap::head_of(a1.state).unsettled, 0U);

  auto a2 = a, b2 = b, c2 = c;
  bench.fold(b2, c2);
  EXPECT_EQ(values_of(bench.get(b2, "k")), (std::vector<Bytes>{text("over")}));
  bench.fold(a2, b2);
  EXPECT_EQ(values_of(bench.get(a2, "k")), (std::vector<Bytes>{text("over"), text("alike")})) << "the first node's write was never seen by the overwriter";
  EXPECT_EQ(RegisterMap::head_of(a2.state).unsettled, 1U);

  // The two groupings' heads, merged: every node converges on the overwrite alone.
  bench.fold(a1, a2);
  for (const auto* node : {&a1, &a2}) {
    EXPECT_EQ(values_of(bench.get(*node, "k")), (std::vector<Bytes>{text("over")}));
    EXPECT_EQ(RegisterMap::head_of(node->state).unsettled, 0U);
    EXPECT_EQ(RegisterMap::head_of(node->state).widest, 0U);
  }
}

// 25. A restamp of a head with a conflicted entry, on two holders: the same bytes on both,
// every register of the entry mapped by the one table, their order kept, and a token read
// before the rewrite stale after it.
TEST(HeadsRegisterKeepBoth, ARestampRewritesEveryRegisterOfAConflictedEntryAlikeOnEveryHolder) {
  NodeClock clock(restamp_start);
  Bench bench(hlc_options(clock.clock));
  auto a = bench.node(1);
  (void)bench.commit(a, {RegisterOp::put("kept", text("kept"))});
  auto b = bench.node(2);
  b.record = a.record;
  b.state = a.state;
  clock.wall.advance(std::chrono::milliseconds(year_ms));
  bench.wall.advance(std::chrono::milliseconds(year_ms));
  (void)bench.commit(a, {RegisterOp::put("k", text("from a"))});
  (void)bench.commit(b, {RegisterOp::put("x", text("x"))});
  (void)bench.commit(b, {RegisterOp::put("k", text("from b"))});
  bench.fold(a, b);
  const auto before = bench.get_register(a, "k");
  ASSERT_TRUE(before);
  ASSERT_EQ(before->siblings.size(), 1U);
  ASSERT_GT(before->version(), before->siblings.front().version());
  const auto old_tokens = RegisterMap::tokens(*before);
  const uint64_t wall_ms = restamp_start + 1000;
  EXPECT_EQ(bench.map.stamps_past(a.state, wall_ms, bench.store).registers, 3U) << "a sibling past the wall is a register past the wall";

  // Two holders of the head, each rewriting its own copy.
  MemoryTreeNodeStore other = bench.store;
  const auto one = bench.map.restamp(a.state, a.record.hash, restamp_start, wall_ms, bench.store);
  const auto two = bench.map.restamp(b.state, b.record.hash, restamp_start, wall_ms, other);
  EXPECT_EQ(bench.map.codec()->encode_full(one.state), bench.map.codec()->encode_full(two.state));
  EXPECT_EQ(one.kept, 1U);
  EXPECT_EQ(one.restamped, 3U) << "the sibling is a register too";
  EXPECT_EQ(one.distinct, 3U);
  EXPECT_EQ(bench.map.stamps_past(one.state, wall_ms, bench.store).registers, 0U);
  EXPECT_EQ(RegisterMap::head_of(one.state).unsettled, 1U);

  BenchNode rewritten = a;
  rewritten.record = test::record_after(a.record, bench.map.codec()->encode_full(one.state));
  rewritten.state = one.state;
  const auto after = bench.get_register(rewritten, "k");
  ASSERT_TRUE(after);
  ASSERT_EQ(after->siblings.size(), 1U);
  EXPECT_EQ(after->value, before->value);
  EXPECT_EQ(after->siblings.front().value, before->siblings.front().value);
  EXPECT_TRUE(after->dot == before->dot) << "a restamp leaves the dots alone";
  EXPECT_TRUE(after->siblings.front().dot == before->siblings.front().dot);
  EXPECT_LE(after->stamp, stamp_at(wall_ms, 0xFFFF));
  EXPECT_LE(after->siblings.front().stamp, stamp_at(wall_ms, 0xFFFF)) << "a sibling left ahead would put the space back ahead";
  EXPECT_GT(after->version(), after->siblings.front().version());

  const auto stale = refusal_of(bench, rewritten, RegisterOp::put("k", text("s"), {}, {}, RegisterExpect::settling(old_tokens)));
  ASSERT_TRUE(stale);
  EXPECT_EQ(stale->kind(), RegisterConflictKind::stale);
  (void)settle(bench, rewritten, "k", "settled");
  EXPECT_EQ(values_of(bench.get(rewritten, "k")), (std::vector<Bytes>{text("settled")}));
}

// One refusal for both rules: a later-write-wins commit too names every key its expectations
// failed on, each with what it holds, and commits nothing.
TEST(HeadsRegisterKeepBoth, ALaterWriteWinsCommitNamesEveryKeyItsExpectationsFailedOn) {
  Bench bench(later_write_wins());
  auto a = bench.node(1);
  (void)bench.commit(a, {RegisterOp::put("k1", text("1")), RegisterOp::put("k2", text("2"))});
  try {
    auto copy = a;
    (void)bench.commit(copy, {RegisterOp::put("free", text("f")), RegisterOp::put("k1", text("x"), {}, {}, RegisterExpect::absent()),
                              RegisterOp::put("k2", text("y"), {}, {}, RegisterExpect::absent())});
    ADD_FAILURE() << "a commit with two failed expectations passed";
  } catch (const RegisterConflict& conflict) {
    ASSERT_EQ(conflict.conflicted().size(), 2U);
    EXPECT_EQ(conflict.conflicted()[0].key, "k1");
    EXPECT_EQ(conflict.conflicted()[1].key, "k2");
    for (const auto& conflicted : conflict.conflicted()) {
      EXPECT_EQ(conflicted.kind, RegisterConflictKind::stale);
      EXPECT_EQ(conflicted.entry.size(), 1U);
    }
    EXPECT_EQ(conflict.key(), "k1") << "key() and found() speak of the first, as before";
    ASSERT_TRUE(conflict.found());
    EXPECT_EQ(conflict.found()->value, text("1"));
  }
  EXPECT_FALSE(bench.get(a, "free"));
}

// The sweep: a commit drops a neighbour in its leaf only once every register the neighbour
// holds has expired. While one is live the entry stays whole, counted as stored.
TEST(HeadsRegisterKeepBoth, ANeighbourSweepsAnEntryOnlyOnceEveryRegisterOfItHasExpired) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  const auto soon = bench.map.now() + std::chrono::duration_cast<std::chrono::nanoseconds>(1min).count();
  const auto later = bench.map.now() + std::chrono::duration_cast<std::chrono::nanoseconds>(10min).count();
  (void)bench.commit(a, {RegisterOp::put("k", text("soon"), {}, soon)});
  (void)bench.commit(b, {RegisterOp::put("k", text("later"), {}, later)});
  bench.fold(a, b);
  ASSERT_EQ(RegisterMap::head_of(a.state).unsettled, 1U);

  bench.wall.advance(2min);
  (void)bench.commit(a, {RegisterOp::put("other", text("o"))});
  ASSERT_EQ(bench.leaves(a), 1U) << "the commit swept the leaf the key is in";
  const auto held = bench.held(a, "k");
  ASSERT_TRUE(held) << "an entry with a live register was swept";
  EXPECT_EQ(held->siblings.size(), 1U) << "the expired register stays stored beside the live one";
  EXPECT_EQ(RegisterMap::head_of(a.state).unsettled, 1U) << "the count is of entries as stored";
  EXPECT_EQ(values_of(bench.get(a, "k")), (std::vector<Bytes>{text("later")}));

  bench.wall.advance(10min);
  (void)bench.commit(a, {RegisterOp::put("another", text("o"))});
  EXPECT_FALSE(bench.held(a, "k")) << "every register of it had expired";
  EXPECT_EQ(RegisterMap::head_of(a.state).unsettled, 0U);
  EXPECT_EQ(RegisterMap::head_of(a.state).widest, 0U);
}

// The head's widest is a bound, not a count: no entry holds more registers than it says. It
// is not lowered while any entry is unsettled, and is zero exactly when none is.
TEST(HeadsRegisterKeepBoth, TheWidestIsAHighWaterMarkUntilNothingIsUnsettled) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  auto c = bench.node(3);
  (void)bench.commit(a, {RegisterOp::put("narrow", text("a")), RegisterOp::put("wide", text("a"))});
  (void)bench.commit(b, {RegisterOp::put("narrow", text("b")), RegisterOp::put("wide", text("b"))});
  (void)bench.commit(c, {RegisterOp::put("wide", text("c"))});
  bench.fold(a, b);
  bench.fold(a, c);
  ASSERT_EQ(RegisterMap::head_of(a.state).unsettled, 2U);
  ASSERT_EQ(RegisterMap::head_of(a.state).widest, 3U);

  (void)settle(bench, a, "wide", "w");
  EXPECT_EQ(RegisterMap::head_of(a.state).unsettled, 1U);
  EXPECT_EQ(RegisterMap::head_of(a.state).widest, 3U) << "the widest entry left holds two; the mark stays where it was";
  ASSERT_TRUE(bench.held(a, "narrow"));
  EXPECT_EQ(bench.held(a, "narrow")->siblings.size(), 1U);

  (void)settle(bench, a, "narrow", "n");
  EXPECT_EQ(RegisterMap::head_of(a.state).unsettled, 0U);
  EXPECT_EQ(RegisterMap::head_of(a.state).widest, 0U);
}

// list and the unsettled page answer what a read would: an expired register is left out of
// both, though the head's count, of entries as stored, still counts its entry.
TEST(HeadsRegisterKeepBoth, ListAndTheUnsettledPageLeaveExpiredRegistersOut) {
  Bench bench;
  auto a = bench.node(1);
  auto b = bench.node(2);
  const auto expiry = bench.map.now() + std::chrono::duration_cast<std::chrono::nanoseconds>(1min).count();
  (void)bench.commit(a, {RegisterOp::put("gone", text("g1"), {}, expiry), RegisterOp::put("k", text("stays"))});
  (void)bench.commit(b, {RegisterOp::put("gone", text("g2"), {}, expiry), RegisterOp::put("k", text("lapses"), {}, expiry)});
  bench.fold(a, b);
  {
    Budget budget;
    EXPECT_EQ(bench.map.list(a.view(), "", {}, budget, bench.store).items.size(), 2U);
    EXPECT_EQ(bench.map.unsettled(a.view(), "", {}, budget, bench.store).items.size(), 2U);
  }
  bench.wall.advance(2min);
  Budget budget;
  const auto listed = bench.map.list(a.view(), "", {}, budget, bench.store);
  ASSERT_EQ(listed.items.size(), 1U);
  EXPECT_EQ(listed.items.front().first, "k");
  EXPECT_EQ(listed.items.front().second.value, text("stays"));
  EXPECT_TRUE(listed.items.front().second.siblings.empty());
  EXPECT_TRUE(bench.map.unsettled(a.view(), "", {}, budget, bench.store).items.empty()) << "no key holds more than one live register";
  EXPECT_EQ(RegisterMap::head_of(a.state).unsettled, 2U) << "the count is of entries as stored";
}

// A later-write-wins delta whose register carries a keep-both mark is refused as it is
// decoded, and the refusal names the rule. No holder of before 0.9.0 writes one: its writer
// sets the tombstone and expiry bits only.
TEST(HeadsRegisterKeepBoth, ALaterWriteWinsDeltaCarryingAKeepBothMarkIsRefusedByName) {
  Bench bench(later_write_wins());
  auto a = bench.node(1);
  const std::string key = "the-key-found-by-its-name";
  (void)bench.commit(a, {RegisterOp::put(key, text("v"))});
  auto delta = bench.last_delta;
  EXPECT_NO_THROW(bench.map.codec()->check_delta(delta));
  const auto found = std::search(delta.begin(), delta.end(), key.begin(), key.end());
  ASSERT_NE(found, delta.end());
  // The register's flags follow its key. Bit 8, adopted, adds no bytes of its own.
  const auto flags = static_cast<size_t>(found - delta.begin()) + key.size();
  ASSERT_LT(flags, delta.size());
  ASSERT_EQ(delta[flags], 0U);
  delta[flags] = 8;
  try {
    bench.map.codec()->check_delta(delta);
    ADD_FAILURE() << "a later-write-wins delta with an adopted register was taken";
  } catch (const DecodeError& refused) {
    EXPECT_NE(std::string(refused.what()).find("later-write-wins"), std::string::npos) << refused.what();
  }
}

}  // namespace
}  // namespace dagda::heads
