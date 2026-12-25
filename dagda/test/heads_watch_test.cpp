//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Slice 1's change notice (the three-systems design, D4, "Head spaces: placement, k,
// notices"): a watch is told when this node's committed head moves, posted to the
// watcher's executor, with the head before and after; changed() names the keys whose
// entries differ between two heads, a page at a time, reading only where their trees
// differ. Lugh's "disabled on A, refused on B" is B's notice plus the changed keys.

#include <gtest/gtest.h>

#include <atomic>
#include <boost/asio/execution.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/require.hpp>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "dagda/heads/space.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/heads.h"
#include "dagda/test/fixtures/heads_space.h"
#include "dagda/test/fixtures/store.h"
#include "dagda/test/fixtures/tree.h"
#include "dannan/test/fixtures/gate.h"

namespace dagda::heads {
namespace {

using namespace std::chrono_literals;
using test::make_group;
using test::neutral_mutation;
using test::neutral_tree;
using test::NeutralEditing;
using test::NeutralEntries;
using test::SpaceBed;

// Notices as a watcher keeps them.
struct Told {
  std::mutex mutex;
  std::condition_variable changed;
  std::vector<HeadMoved> moves;
  void add(const HeadMoved& move) {
    {
      std::lock_guard lock(mutex);
      moves.push_back(move);
    }
    changed.notify_all();
  }
  std::vector<HeadMoved> taken() {
    std::lock_guard lock(mutex);
    return moves;
  }
  bool wait_until(const std::function<bool(const std::vector<HeadMoved>&)>& done, std::chrono::milliseconds within) {
    std::unique_lock lock(mutex);
    return changed.wait_for(lock, within, [&] { return done(moves); });
  }
};

HeadIdentity identity_of(const Record& record) { return {record.generation, record.hash}; }

std::vector<std::string> all_changed(Space& space, const HeadIdentity& before, const HeadIdentity& after, uint64_t per_page = 1000) {
  std::vector<std::string> out;
  dannan::sched::Cursor<std::string> from;
  for (;;) {
    dannan::sched::Budget budget;
    budget.operations(per_page);
    const auto page = space.changed(neutral_tree(), before, after, from, budget);
    out.insert(out.end(), page.items.begin(), page.items.end());
    if (page.stopped == dannan::sched::Stop::end) return out;
    from = page.next;
  }
}

// The notice goes to the watcher's executor, never inline (the executor rule): nothing
// is told until that executor runs, and then the move from the founded head to the
// commit.
TEST(HeadsWatch, AMoveOfTheHeadIsPostedToTheWatchersExecutorNotCalledInline) {
  SpaceBed bed;
  auto space = bed.open();
  bed.found(*space);
  const auto founded = space->replica().committed_identity();
  boost::asio::io_context io;
  Told told;
  space->watch(io.get_executor(), [&](HeadMoved move) { told.add(move); });

  const auto outcome = space->mutate_delta(neutral_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["b"] = make_group(2); }));
  ASSERT_EQ(outcome.kind, CommitOutcome::Kind::committed);
  EXPECT_TRUE(told.taken().empty());

  io.run();
  const auto moves = told.taken();
  ASSERT_EQ(moves.size(), 1U);
  EXPECT_EQ(moves[0].before, founded);
  EXPECT_EQ(moves[0].after, identity_of(outcome.record));
}

// Each move is told once, in order, the one's after the next's before.
TEST(HeadsWatch, EveryMoveIsToldOnceAndTheyChain) {
  SpaceBed bed;
  auto space = bed.open();
  bed.found(*space);
  boost::asio::io_context io;
  Told told;
  space->watch(io.get_executor(), [&](HeadMoved move) { told.add(move); });
  std::vector<Record> commits;
  for (int i = 0; i < 3; ++i)
    commits.push_back(
        space->mutate_delta(neutral_mutation([i](NeutralEditing& editing) { editing.delta.upsert_keys["k" + std::to_string(i)] = make_group(i); })).record);
  io.run();
  const auto moves = told.taken();
  ASSERT_EQ(moves.size(), 3U);
  for (size_t i = 0; i < moves.size(); ++i) {
    EXPECT_EQ(moves[i].after, identity_of(commits[i]));
    if (i > 0) {
      EXPECT_EQ(moves[i].before, moves[i - 1].after);
    }
  }
}

// An executor whose first post is held before it is queued until a second post has been
// queued: two moves told on two threads, the later one's notice queued first.
struct HoldingFirstPost {
  dannan::test::Gate first;
  std::atomic<int> posts{0};
};

struct HoldingExecutor {
  boost::asio::io_context::executor_type inner;
  HoldingFirstPost* held;

  boost::asio::execution_context& query(boost::asio::execution::context_t) const noexcept { return inner.context(); }
  HoldingExecutor require(boost::asio::execution::blocking_t::never_t) const { return *this; }
  template <typename Function>
  void execute(Function function) const {
    const auto post = ++held->posts;
    if (post == 1) held->first.enter_and_wait();
    boost::asio::require(inner, boost::asio::execution::blocking.never).execute(std::move(function));
    if (post == 2) held->first.open();
  }
  friend bool operator==(const HoldingExecutor& a, const HoldingExecutor& b) noexcept { return a.inner == b.inner && a.held == b.held; }
};

// Stored and accepted, as a peer's commit is taken: accept() holds no mutation lock, so two
// threads may each move the head and tell of it.
void taken_from_a_peer(Space& space, const Record& record) {
  ASSERT_TRUE(space.replica().store_commit(record));
  ASSERT_TRUE(space.accept(Acceptance{record.generation, record.hash, 1, {test::author(1)}}));
}

// Two moves told on two threads are delivered in the order of the moves, whatever order their
// notices reach the executor: the first move's post is held until the second's has been queued,
// and still the first move is delivered first, its after the second's before.
TEST(HeadsWatch, MovesToldOnTwoThreadsAreDeliveredInTheOrderOfTheMoves) {
  SpaceBed bed;
  auto space = bed.open();
  auto head = bed.found(*space);
  const auto founded = space->replica().committed();
  head.notes.set("one", "");
  const auto first = test::record_of(founded.generation + 1, founded.hash, head);
  head.notes.set("two", "");
  const auto second = test::record_of(first.generation + 1, first.hash, head);

  boost::asio::io_context io;
  HoldingFirstPost held;
  dannan::test::GateOpener opener(held.first);
  Told told;
  space->watch(HoldingExecutor{io.get_executor(), &held}, [&](HeadMoved move) { told.add(move); });

  std::thread earlier([&] { taken_from_a_peer(*space, first); });
  ASSERT_TRUE(held.first.wait_for_entries(1));
  taken_from_a_peer(*space, second);
  earlier.join();
  io.run();

  const auto moves = told.taken();
  ASSERT_EQ(moves.size(), 2U);
  EXPECT_EQ(moves[0].before, identity_of(founded));
  EXPECT_EQ(moves[0].after, identity_of(first)) << "the later move was delivered first";
  EXPECT_EQ(moves[1].before, identity_of(first));
  EXPECT_EQ(moves[1].after, identity_of(second));
}

// An acceptance that moves nothing (one already held) tells nothing.
TEST(HeadsWatch, AnAcceptanceThatMovesNothingTellsNothing) {
  SpaceBed bed;
  auto space = bed.open();
  bed.found(*space);
  const auto outcome = space->mutate_delta(neutral_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["b"] = make_group(2); }));
  boost::asio::io_context io;
  Told told;
  space->watch(io.get_executor(), [&](HeadMoved move) { told.add(move); });
  const auto certificate = space->replica().acceptance(outcome.record.hash);
  ASSERT_TRUE(certificate);
  EXPECT_TRUE(space->accept(*certificate));
  io.run();
  EXPECT_TRUE(told.taken().empty());
}

// A watch withdrawn is told nothing after; another watcher still is.
TEST(HeadsWatch, AWithdrawnWatchIsToldNothingMore) {
  SpaceBed bed;
  auto space = bed.open();
  bed.found(*space);
  boost::asio::io_context io;
  Told gone;
  Told kept;
  const auto token = space->watch(io.get_executor(), [&](HeadMoved move) { gone.add(move); });
  space->watch(io.get_executor(), [&](HeadMoved move) { kept.add(move); });
  space->unwatch(token);
  space->mutate_delta(neutral_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["b"] = make_group(2); }));
  io.run();
  EXPECT_TRUE(gone.taken().empty());
  EXPECT_EQ(kept.taken().size(), 1U);
}

// ---- unwatch fences delivery (0.8.6) -------------------------------------------
// Once unwatch returns nothing more is delivered for the token: a consumer that unwatches and
// then frees what its notice writes to must never be written to after.

// A notice posted and not yet run is dropped by unwatch.
TEST(HeadsWatch, ANoticeHeldWhenTheWatchIsWithdrawnIsNotDelivered) {
  SpaceBed bed;
  auto space = bed.open();
  bed.found(*space);
  boost::asio::io_context io;
  Told told;
  const auto token = space->watch(io.get_executor(), [&](HeadMoved move) { told.add(move); });
  space->mutate_delta(neutral_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["b"] = make_group(2); }));
  space->unwatch(token);
  io.run();
  EXPECT_TRUE(told.taken().empty());
}

// unwatch from inside the watch's own notice returns at once, and the notice runs once though a
// second was already posted.
TEST(HeadsWatch, UnwatchFromInsideTheNoticeReturnsAndTheNoticeRunsOnce) {
  SpaceBed bed;
  auto space = bed.open();
  bed.found(*space);
  boost::asio::io_context io;
  Told told;
  uint64_t token = 0;
  token = space->watch(io.get_executor(), [&](HeadMoved move) {
    told.add(move);
    space->unwatch(token);
  });
  for (int i = 0; i < 2; ++i)
    space->mutate_delta(neutral_mutation([i](NeutralEditing& editing) { editing.delta.upsert_keys["k" + std::to_string(i)] = make_group(i); }));
  io.run();
  EXPECT_EQ(told.taken().size(), 1U);
  EXPECT_EQ(space->watches(), 0U);
}

// unwatch on one thread while the notice runs on another returns only once the notice has: the
// notice is latched until unwatch has withdrawn the token and is closing its gate.
TEST(HeadsWatch, UnwatchWaitsForTheNoticeRunningOnAnotherThread) {
  SpaceBed bed;
  auto space = bed.open();
  bed.found(*space);
  boost::asio::io_context io;
  dannan::test::Gate latch;
  dannan::test::GateOpener opener(latch);
  std::atomic<bool> finished{false};
  const auto token = space->watch(io.get_executor(), [&](HeadMoved) {
    latch.enter_and_wait();
    finished = true;
  });
  space->mutate_delta(neutral_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["b"] = make_group(2); }));
  std::thread runner([&] { io.run(); });
  ASSERT_TRUE(latch.wait_for_entries(1));
  auto unwatched = std::async(std::launch::async, [&] {
    space->unwatch(token);
    return finished.load();
  });
  // Withdrawn from the map, then the gate: unwatch is past the one and at the other.
  ASSERT_TRUE(test::wait_until([&] { return space->watches() == 0; }, 10s));
  latch.open();
  ASSERT_EQ(unwatched.wait_for(10s), std::future_status::ready);
  EXPECT_TRUE(unwatched.get()) << "unwatch returned while the notice still ran";
  runner.join();
}

// The space ended with notices queued: nothing is delivered.
TEST(HeadsWatch, ASpaceDestroyedWithNoticesQueuedDeliversNothing) {
  SpaceBed bed;
  auto space = bed.open();
  bed.found(*space);
  boost::asio::io_context io;
  Told told;
  space->watch(io.get_executor(), [&](HeadMoved move) { told.add(move); });
  space->mutate_delta(neutral_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["b"] = make_group(2); }));
  space.reset();
  io.run();
  EXPECT_TRUE(told.taken().empty());
}

// changed(): exactly the keys whose entries differ: one changed, one erased, one added;
// the unchanged keys are not named.
TEST(HeadsChanged, NamesTheKeysWhoseEntriesDifferAndNoOthers) {
  SpaceBed bed;
  auto space = bed.open();
  bed.found(*space, NeutralEntries{{"a", make_group(1)}, {"b", make_group(2)}, {"c", make_group(3)}, {"e", make_group(5)}});
  const auto before = space->replica().committed_identity();
  const auto outcome = space->mutate_delta(neutral_mutation([](NeutralEditing& editing) {
    editing.delta.upsert_keys["b"] = make_group(20);
    editing.delta.erase_keys.push_back("c");
    editing.delta.upsert_keys["d"] = make_group(4);
  }));
  EXPECT_EQ(all_changed(*space, before, identity_of(outcome.record)), (std::vector<std::string>{"b", "c", "d"}));
  // And the other way: the same keys.
  EXPECT_EQ(all_changed(*space, identity_of(outcome.record), before), (std::vector<std::string>{"b", "c", "d"}));
}

// Between a head and itself nothing differs, and the page is complete.
TEST(HeadsChanged, AHeadAgainstItselfHasNothingChanged) {
  SpaceBed bed;
  auto space = bed.open();
  bed.found(*space);
  const auto head = space->replica().committed_identity();
  dannan::sched::Budget budget;
  budget.operations(10);
  const auto page = space->changed(neutral_tree(), head, head, {}, budget);
  EXPECT_TRUE(page.items.empty());
  EXPECT_EQ(page.stopped, dannan::sched::Stop::end);
}

// One budget operation per key: a page stops at its budget and the next resumes after
// its cursor, together naming every key once, in key order.
TEST(HeadsChanged, PagesByTheBudgetAndResumesAfterTheCursor) {
  SpaceBed bed;
  auto space = bed.open();
  bed.found(*space);
  const auto before = space->replica().committed_identity();
  const auto outcome = space->mutate_delta(neutral_mutation([](NeutralEditing& editing) {
    for (int i = 0; i < 10; ++i) editing.delta.upsert_keys["k" + std::to_string(i)] = make_group(i);
  }));
  dannan::sched::Budget budget;
  budget.operations(4);
  const auto first = space->changed(neutral_tree(), before, identity_of(outcome.record), {}, budget);
  EXPECT_EQ(first.items, (std::vector<std::string>{"k0", "k1", "k2", "k3"}));
  EXPECT_EQ(first.stopped, dannan::sched::Stop::budget);
  EXPECT_EQ(all_changed(*space, before, identity_of(outcome.record), 4),
            (std::vector<std::string>{"k0", "k1", "k2", "k3", "k4", "k5", "k6", "k7", "k8", "k9"}));
}

// The cost follows the change, not the tree: one key changed in a tree of 4,000 reads a
// few nodes on each side, far fewer than the tree holds.
TEST(HeadsChanged, ReadsOnlyWhereTheTreesDiffer) {
  SpaceBed bed;
  auto space = bed.open();
  NeutralEntries entries;
  for (int i = 0; i < 4000; ++i) entries["user/" + std::to_string(10000 + i)] = make_group(i);
  bed.found(*space, entries);
  const auto before = space->replica().committed_identity();
  const auto outcome = space->mutate_delta(neutral_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["user/12000"] = make_group(-1); }));
  const auto held = space->replica().materialized(before.hash);
  ASSERT_TRUE(held);
  const auto reader = bed.store.factory()();
  const auto stats = neutral_tree().stats(*test::NeutralCodec::as_head(held->state)->root, *reader);
  const auto read_before = bed.costs.tree_nodes_read.load();
  EXPECT_EQ(all_changed(*space, before, identity_of(outcome.record)), std::vector<std::string>{"user/12000"});
  const auto read = bed.costs.tree_nodes_read.load() - read_before;
  EXPECT_LE(read, 4 * (stats.depth + 1));
  EXPECT_LT(read, stats.leaves + stats.branches);
}

// Lugh's case, on the installed fixture's cluster through the Context: a commit on node a
// is noticed on node b with the head it moved to, and b's changed() names the one key.
TEST(HeadsWatchCluster, ACommitOnOneNodeIsNoticedOnItsPeerWithTheKeyItChanged) {
  // Outlive the cluster: b may post to them until it stops.
  Told told;
  test::ClusterIo watcher;
  test::Cluster cluster;
  test::ClusterNodeOptions options;
  options.spaces.push_back(test::founded_spec("lugh/watch"));
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto id = a.api().heads().id_of("lugh/watch");
  // b watches from the founded head: a quiet node stands at genesis until something reads
  // the space, and a watch taken there would be told, rightly, of the founding's keys too.
  const auto read = b.api().heads().read(id, dagda::HeadRead::converged, 10s);
  ASSERT_TRUE(read.finished) << read.why;
  ASSERT_GE(b.dagda_node().spaces()->find(id)->replica().committed_generation(), 2U);
  const auto watching = b.api().heads().watch(id, watcher.context.get_executor(), [&](HeadMoved move) { told.add(move); });
  ASSERT_TRUE(watching.watching) << watching.why;
  const auto result =
      a.api().heads().mutate_delta(id, neutral_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["user/7"] = make_group(7); }), 10s);
  ASSERT_TRUE(result.finished) << result.why;
  ASSERT_TRUE(result.outcome);

  // b may pass through no head between; whatever it passes through, its last move
  // reaches a's commit.
  const auto target = identity_of(result.outcome->record);
  ASSERT_TRUE(told.wait_until([&](const std::vector<HeadMoved>& moves) { return !moves.empty() && moves.back().after == target; }, 10s));
  const auto moves = told.taken();

  dannan::sched::Budget budget;
  budget.operations(100);
  const auto changes = b.api().heads().changed(neutral_tree(), id, moves.front().before, moves.back().after, {}, budget);
  ASSERT_TRUE(changes.finished) << changes.why;
  EXPECT_EQ(changes.page.items, std::vector<std::string>{"user/7"});
  EXPECT_EQ(changes.page.stopped, dannan::sched::Stop::end);
}

// Through the Context, a space not open here is evidence, not a throw: no watch, and no
// changes, each saying why.
TEST(HeadsWatchCluster, ASpaceNotOpenHereIsRefusedWithWhy) {
  test::Cluster cluster;
  auto& a = cluster.add("a", test::ClusterNodeOptions{});
  cluster.start_all();
  boost::asio::io_context io;
  const auto id = a.api().heads().id_of("nowhere");
  const auto watching = a.api().heads().watch(id, io.get_executor(), [](HeadMoved) {});
  EXPECT_FALSE(watching.watching);
  EXPECT_FALSE(watching.why.empty());
  dannan::sched::Budget budget;
  const auto changes = a.api().heads().changed(neutral_tree(), id, {}, {}, {}, budget);
  EXPECT_FALSE(changes.finished);
  EXPECT_FALSE(changes.why.empty());
}

}  // namespace
}  // namespace dagda::heads
