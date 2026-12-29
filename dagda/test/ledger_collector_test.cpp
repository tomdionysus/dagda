//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Requirements L17 to L22: garbage collection on one node, through the
// owner's ReachabilityProvider, its three gates and its two sweeps.
//
// Moved from Macha (develop 5a06d3c), every assertion kept:
// tests/test_storage_metadata.cpp test_retention_claim_is_physical_gc_barrier;
// tests/test_hydration_catalogue.cpp, the CONTROL GC block of
// test_catalogue_on_one_node_predicts_caches_and_protects_its_control_objects
// ("CONTROL publication is data-before-metadata"), with the catalogue's root
// epoch as the provider's CONTROL epoch and its 5 ms sleeps as stepped time.
// The rest of that case, and the catalogue's own cases in
// test_catalogue_maintenance.cpp, test the catalogue: what they gave the
// ledger (an inventory complete only at the head, a release of what nothing
// refers to) is the provider's answer here.
//
// New: the pass that built an inventory takes away only what the complete one
// before it agrees on, and nothing without one; an incomplete release is never published; a claim from an unseen branch
// survives the sweeps; the grace runs on this node's own clock; tombstone
// collection's decisions; a removal never races a new CONTROL epoch. Time,
// steady and wall, is stepped.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "dagda/ledger/collector.h"
#include "dagda/ledger/delete_records.h"
#include "dagda/ledger/holds.h"
#include "dagda/ledger/owed_copies.h"
#include "dagda/ledger/retention.h"
#include "dagda/ledger/retention_ledger.h"
#include "dagda/ledger/unreferenced_since.h"
#include "dagda/store/control_store.h"
#include "dagda/test/fixtures/reachability.h"
#include "dagda/test/fixtures/store.h"

namespace dagda::ledger {
namespace {

using namespace std::chrono_literals;
using contract::Garbage;
using contract::GarbageBatch;
using contract::Hash256;
using contract::Reachability;
using contract::RetentionClass;
using test::pattern;

constexpr auto data = RetentionClass::data;
constexpr auto control = RetentionClass::control;
constexpr uint64_t mib = 1024 * 1024;

Hash256 head_of(uint8_t n) {
  Hash256 out{};
  out.bytes[0] = n;
  return out;
}

// An offer of `id` that reached fewer than every node known.
ControlDebt offer_of(const ObjectId& id) {
  ControlDebt out;
  out.id = id;
  return out;
}

Reachability complete_release(contract::RetentionClock clock, std::vector<ObjectId> referenced = {}) {
  Reachability out;
  out.data = std::move(referenced);
  out.clock = std::move(clock);
  out.complete = true;
  return out;
}

// One node's stores, claims, ledger and collector over a test provider: a
// grace of an hour, a retry window of a second. `by_claims`: its sweep removes only what was
// claimed here and is released, as a node's with no owner.
struct GcBed {
  test::StoreBed bed;
  std::filesystem::path state = bed.dir.path() / "state";
  std::filesystem::path disk = bed.dir.path() / "disk";
  std::unique_ptr<store::StoragePool> pool;
  std::unique_ptr<store::LocalStore> control_store;
  std::unique_ptr<RetentionStore> retention;
  std::unique_ptr<RetentionLedger> ledger;
  // What this node's running operations hold.
  std::unique_ptr<Holds> holds;
  // Told each time a sweep asks whether an object is held here, before the answer.
  std::function<void(const ObjectId&)> before_held;
  std::unique_ptr<UnreferencedSince> data_seen;
  std::unique_ptr<UnreferencedSince> control_seen;
  test::TestProvider provider;
  std::vector<std::string> traces;
  // What CONTROL objects are owed, told of each removal as the node's record is.
  std::unique_ptr<OwedCopies> owed;
  std::vector<ObjectId> told_removed;
  // What deletes here named.
  std::unique_ptr<DeleteRecords> deletes;
  // The copies whose claim's space cannot be told; `unplaced_budget` claims a pass.
  std::unique_ptr<UnplacedClaims> unplaced;
  // Told as a CONTROL object is about to go, past every check.
  std::function<void(const ObjectId&)> before_removal;
  // Whether a CONTROL object may go sooner, and what the members answer; each question asked.
  std::function<bool(const ObjectId&)> sooner = [](const ObjectId&) { return false; };
  std::function<std::vector<ObjectId>(const std::vector<ObjectId>&)> unkept = [](const std::vector<ObjectId>& ids) { return ids; };
  std::vector<std::vector<ObjectId>> asked;
  // Background work's share: how long it is owed for, and what inventories were charged to it.
  std::chrono::nanoseconds share_wait{};
  std::vector<std::chrono::nanoseconds> spent;
  std::unique_ptr<Collector> collector;

  explicit GcBed(bool by_claims = false, size_t unplaced_budget = 1024) {
    std::filesystem::create_directories(disk);
    pool = bed.pool(state, {{disk, 64 * mib}});
    EXPECT_TRUE(test::wait_until([&] { return pool->online_backends() == 1; }));
    control_store = store::open_control_store(state, {}, bed.key, bed.node_local, bed.services());
    retention = std::make_unique<RetentionStore>(state, bed.key, test::quiet_logger(), bed.ports.files());
    ledger = std::make_unique<RetentionLedger>(*retention, *pool, *control_store, bed.time);
    data_seen = std::make_unique<UnreferencedSince>(state / "retention" / "unreferenced-data.bin", bed.node_local, test::quiet_logger(), bed.ports.files());
    control_seen =
        std::make_unique<UnreferencedSince>(state / "retention" / "unreferenced-control.bin", bed.node_local, test::quiet_logger(), bed.ports.files());
    owed = std::make_unique<OwedCopies>(state / "owed-copies.bin", bed.node_local, test::quiet_logger(), bed.ports.files());
    deletes = std::make_unique<DeleteRecords>(state / "retention" / "ledger-deleted", bed.node_local, test::quiet_logger(), bed.ports.files());
    unplaced = std::make_unique<UnplacedClaims>(*retention, *pool, *control_store);
    holds = std::make_unique<Holds>(pool->claim_locks());
    CollectorOptions options;
    options.unplaced_budget = unplaced_budget;
    options.garbage_grace = 1h;
    options.retry_window = 1s;
    options.held_here = [this](const ObjectId& id) {
      if (before_held) before_held(id);
      return holds->held(id);
    };
    options.before_control_removal = [this](const ObjectId& id) {
      if (before_removal) before_removal(id);
    };
    options.control_removed = [this](const ObjectId& removed) {
      told_removed.push_back(removed);
      (void)owed->forget_control({removed}, [this](const ObjectId& id) { return !control_store->has(id); });
    };
    options.control_sooner = [this](const ObjectId& id) { return sooner(id); };
    options.control_unkept = [this](const std::vector<ObjectId>& ids) {
      asked.push_back(ids);
      return unkept(ids);
    };
    if (by_claims)
      options.data_sweepable = [this](const ObjectId& id) {
        const auto claims = retention->claims(data, id);
        return !claims.removed.empty() && claims.adds.empty();
      };
    collector = std::make_unique<Collector>(
        *ledger, provider, *pool, *control_store, *data_seen, *control_seen, options,
        CollectorServices{dannan::status::ScopedLogger(bed.sink, "gc"),
                          bed.observations,
                          bed.time,
                          bed.wall,
                          {},
                          [this] { return share_wait; },
                          [this](std::chrono::nanoseconds used) { spent.push_back(used); },
                          deletes.get(),
                          unplaced.get()},
        nullptr, [this](std::string_view kind, std::string_view detail) { traces.push_back(std::string(kind) + " " + std::string(detail)); });
  }

  // An object in the pool written two days ago.
  ObjectId put_old(uint8_t salt) {
    const auto bytes = pattern(32 * 1024, salt);
    const auto id = store::object_id(bytes);
    EXPECT_TRUE(pool->put(id, bytes));
    std::filesystem::last_write_time(test::object_path(disk, id), std::filesystem::file_time_type::clock::now() - 48h);
    return id;
  }
  PassReport pass() {
    PassDue due;
    due.garbage_due = true;
    due.gc_due = true;
    return collector->pass(due);
  }
  bool traced(std::string_view text) const {
    return std::any_of(traces.begin(), traces.end(), [&](const std::string& line) { return line.find(text) != std::string::npos; });
  }
};

// Macha: test_retention_claim_is_physical_gc_barrier.
TEST(LedgerCollector, ARetentionClaimIsAPhysicalGcBarrier) {
  test::StoreBed bed;
  const auto state = bed.dir.path() / "state";
  const auto disk = bed.dir.path() / "disk";
  std::filesystem::create_directories(disk);
  auto pool = bed.pool(state, {{disk, 64 * mib}});
  pool->refresh();
  RetentionStore retention(state, bed.key, test::quiet_logger(), bed.ports.files());

  auto bytes = pattern(128 * 1024 + 17);
  const auto id = store::object_id(bytes);
  ASSERT_TRUE(pool->put(id, bytes));
  auto physical = test::object_path(disk, id);
  ASSERT_TRUE(std::filesystem::exists(physical));
  std::filesystem::last_write_time(physical, std::filesystem::file_time_type::clock::now() - 48h);

  const auto origin = NodeId::random();
  retention.retain(data, id, {origin, 1});
  std::vector<ObjectId> none;
  const store::StoragePool::ClaimCheck claimed = [&](const ObjectId& candidate) { return retention.retained(data, candidate); };
  auto protected_pass = pool->gc_step(none, none, 0ms, 128, {}, claimed);
  EXPECT_TRUE(protected_pass.complete);
  EXPECT_TRUE(pool->has(id));

  // The head has observed and removed the only reference: the claim goes
  // first, then physical GC may reclaim the object.
  EXPECT_EQ(retention.release_unreferenced(data, none, RetentionClock{{origin, 1}}, 16), 1u);
  EXPECT_FALSE(retention.retained(data, id));
  auto reclaim_pass = pool->gc_step(none, none, 0ms, 128, {}, claimed);
  EXPECT_TRUE(reclaim_pass.complete);
  EXPECT_FALSE(pool->has(id));
}

// Nothing happens unless tombstone collection or GC is due: no inventory is
// asked for, no gate is reached.
TEST(LedgerCollector, NothingHappensUnlessSomethingIsDue) {
  GcBed gc;
  const auto report = gc.collector->pass(PassDue{});
  EXPECT_EQ(gc.provider.inventories, 0);
  EXPECT_FALSE(report.tombstones);
  EXPECT_FALSE(report.data);
}

// An inventory is never used destructively in the pass that built it; the
// next pass uses it, and an unreferenced, unclaimed object goes only once
// this node has seen it so for the grace on its own clock.
TEST(LedgerCollector, AnInventoryIsNeverUsedDestructivelyInThePassThatBuiltIt) {
  GcBed gc;
  gc.provider.answer.complete = true;
  gc.provider.head = head_of(1);
  gc.provider.heads[head_of(1)] = complete_release({});
  const auto orphan = gc.put_old(1);

  auto first = gc.pass();
  EXPECT_TRUE(first.rebuilt_inventory);
  for (const auto& verdict : {*first.tombstones, *first.control, *first.data}) EXPECT_EQ(verdict.reason, "inventory rebuilt this pass");
  EXPECT_TRUE(gc.traced("control-gate-in-rebuilding-pass shut"));
  EXPECT_EQ(gc.data_seen->size(), 0u);
  EXPECT_TRUE(gc.pool->has(orphan));

  // Not rebuilt again: the generation stands.
  auto second = gc.pass();
  EXPECT_FALSE(second.rebuilt_inventory);
  EXPECT_TRUE(second.data->permitted);
  EXPECT_TRUE(second.swept_data.deferred);
  EXPECT_EQ(gc.provider.inventories, 1);
  EXPECT_TRUE(gc.pool->has(orphan));

  gc.bed.wall.advance(30min);
  (void)gc.pass();
  EXPECT_TRUE(gc.pool->has(orphan));
  gc.bed.wall.advance(31min);
  const auto swept = gc.pass();
  EXPECT_GT(swept.swept_data.bytes, 0u);
  EXPECT_FALSE(gc.pool->has(orphan));

  // A new generation is rebuilt, and that pass removes nothing.
  const auto later = gc.put_old(2);
  gc.provider.current_generation = 2;
  gc.provider.known = 2;
  gc.bed.wall.advance(2h);
  EXPECT_TRUE(gc.pass().rebuilt_inventory);
  EXPECT_TRUE(gc.pool->has(later));
}

// With nothing to ask, a pass sweeps by the claims alone: what was claimed here and released goes
// once this node has seen it so for the grace, what is claimed or was never claimed stays, and
// the provider is not asked, nothing is published and no other gate is reached.
TEST(LedgerCollector, APassOnTheClaimsAloneFreesWhatWasClaimedHereAndReleased) {
  GcBed gc(true);
  const auto released = gc.put_old(1), claimed = gc.put_old(2), never = gc.put_old(3);
  const auto origin = NodeId::random();
  gc.retention->retain(data, released, {origin, 1});
  gc.retention->retain(data, claimed, {origin, 2});
  ASSERT_EQ(gc.retention->release_observed(data, {released}, {{origin, 1}}), 1u);
  const auto nothing_came = [] { return false; };

  const auto resting = gc.collector->claims_pass(PassDue{}, nothing_came);
  ASSERT_TRUE(resting.data);
  EXPECT_FALSE(resting.data->permitted);
  EXPECT_EQ(resting.data->reason, "quiet window");
  EXPECT_EQ(gc.data_seen->size(), 0u);

  PassDue due;
  due.gc_due = true;
  const auto first = gc.collector->claims_pass(due, nothing_came);
  ASSERT_TRUE(first.data);
  EXPECT_TRUE(first.data->permitted) << first.data->reason;
  EXPECT_TRUE(gc.traced("gate.claims"));
  EXPECT_TRUE(gc.pool->has(released)) << "first seen released now";
  gc.bed.wall.advance(30min);
  (void)gc.collector->claims_pass(due, nothing_came);
  EXPECT_TRUE(gc.pool->has(released)) << "inside the grace";
  gc.bed.wall.advance(31min);
  const auto swept = gc.collector->claims_pass(due, nothing_came);
  EXPECT_GT(swept.swept_data.bytes, 0u);
  EXPECT_FALSE(gc.pool->has(released));
  EXPECT_TRUE(gc.pool->has(claimed));
  EXPECT_TRUE(gc.pool->has(never)) << "its claims say nothing of what was never claimed here";

  EXPECT_EQ(gc.provider.inventories, 0);
  EXPECT_EQ(gc.provider.releases, 0);
  EXPECT_EQ(gc.ledger->inventory(), nullptr);
  EXPECT_FALSE(swept.tombstones);
  EXPECT_FALSE(swept.control);
}

// Something to ask having come as the sweep runs, what it was to free stays: the next pass asks.
// The walk that stopped is owed another, which frees it if nothing is to be asked by then.
TEST(LedgerCollector, APassOnTheClaimsAloneStopsWhenThereIsSomethingToAsk) {
  GcBed gc(true);
  const auto released = gc.put_old(1);
  const auto origin = NodeId::random();
  gc.retention->retain(data, released, {origin, 1});
  ASSERT_EQ(gc.retention->release_observed(data, {released}, {{origin, 1}}), 1u);
  PassDue due;
  due.gc_due = true;
  (void)gc.collector->claims_pass(due, [] { return false; });
  gc.bed.wall.advance(2h);
  int asked = 0;
  const auto stopped = gc.collector->claims_pass(due, [&] { return ++asked > 0; });
  EXPECT_GT(asked, 0);
  EXPECT_TRUE(gc.pool->has(released));
  EXPECT_FALSE(stopped.swept_data.complete);
  EXPECT_TRUE(stopped.swept_data.deferred);
  // The rest of the walk that stopped, past the object, still says something was left.
  const auto rest = gc.collector->claims_pass(due, [] { return false; });
  EXPECT_TRUE(rest.swept_data.complete);
  EXPECT_TRUE(rest.swept_data.deferred);
  const auto again = gc.collector->claims_pass(due, [] { return false; });
  EXPECT_GT(again.swept_data.bytes, 0u);
  EXPECT_FALSE(gc.pool->has(released));
}

// A collector not told which objects its claims can speak for makes no such pass.
TEST(LedgerCollector, APassOnTheClaimsAloneNeedsToKnowWhatTheClaimsCanSayOf) {
  GcBed gc;
  PassDue due;
  due.gc_due = true;
  EXPECT_THROW((void)gc.collector->claims_pass(due, [] { return false; }), std::logic_error);
}

// Building an inventory is background work: each build is charged to the share, whoever's loop asks
// for it, and one that is behind waits while the share is owed. The first never waits: with none,
// repair and the survey know nothing.
TEST(LedgerCollector, AnInventorysBuildIsPaidFromBackgroundWorksShare) {
  GcBed gc;
  gc.provider.answer.complete = true;
  gc.provider.head = head_of(1);
  gc.provider.heads[head_of(1)] = complete_release({});
  gc.provider.walk = [&gc](const std::function<void()>&) { gc.bed.time.advance(400ms); };
  (void)gc.put_old(1);
  gc.share_wait = 3s;
  EXPECT_TRUE(gc.collector->inventory_step({}).rebuilt);
  ASSERT_EQ(gc.spent.size(), 1u);
  EXPECT_EQ(gc.spent.front(), 400ms);

  // Unmoved, it costs nothing and is not held.
  EXPECT_FALSE(gc.collector->inventory_step({}).held_back);
  EXPECT_EQ(gc.spent.size(), 1u);

  ++gc.provider.current_generation;
  const auto held = gc.collector->inventory_step({});
  EXPECT_TRUE(held.held_back);
  EXPECT_FALSE(held.rebuilt);
  EXPECT_TRUE(held.inventory);
  // An owner's loop sleeps until then, not until some other event.
  EXPECT_EQ(held.retry_at, gc.bed.time.now() + 3s);
  EXPECT_FALSE(gc.collector->inventory_step({}, false).retry_at) << "the caller's own refusal is not the share's";
  EXPECT_EQ(gc.provider.inventories, 1);

  // Nothing destructive uses the one that is behind.
  const auto pass = gc.pass();
  for (const auto& verdict : {*pass.tombstones, *pass.control, *pass.data}) EXPECT_FALSE(verdict.permitted);
  EXPECT_EQ(gc.data_seen->size(), 0u);

  gc.share_wait = {};
  EXPECT_TRUE(gc.collector->inventory_step({}).rebuilt);
  EXPECT_EQ(gc.provider.inventories, 2);
  EXPECT_EQ(gc.spent.size(), 2u);
}

// A build that fails is charged for the time it took.
TEST(LedgerCollector, AnInventoryThatCannotBeBuiltIsStillPaidFor) {
  GcBed gc;
  gc.provider.walk = [&gc](const std::function<void()>&) {
    gc.bed.time.advance(400ms);
    throw std::runtime_error("a node of the state is unreadable");
  };
  EXPECT_THROW((void)gc.collector->inventory_step({}), std::runtime_error);
  ASSERT_EQ(gc.spent.size(), 1u);
  EXPECT_EQ(gc.spent.front(), 400ms);
}

// An inventory behind the known generation, or incomplete, opens no sweep.
TEST(LedgerCollector, AnInventoryBehindOrIncompleteSweepsNothing) {
  GcBed gc;
  gc.provider.answer.complete = true;
  gc.provider.head = head_of(1);
  gc.provider.heads[head_of(1)] = complete_release({});
  (void)gc.put_old(1);
  gc.provider.known = 2;
  (void)gc.pass();
  const auto behind = gc.pass();
  EXPECT_EQ(behind.data->reason, "inventory generation 1 behind known 2");
  EXPECT_EQ(gc.data_seen->size(), 0u);

  gc.provider.known = 1;
  gc.provider.answer.complete = false;
  gc.provider.current_generation = 3;
  (void)gc.pass();
  // An incomplete inventory is rebuilt every pass, so no pass may use it.
  const auto incomplete = gc.pass();
  EXPECT_TRUE(incomplete.rebuilt_inventory);
  EXPECT_FALSE(incomplete.data->permitted);
  EXPECT_EQ(gc.data_seen->size(), 0u);
}

// A state that changes before every pass, so every pass builds its own inventory: the maintainer's ruling of 2026-12-26, "Two
// lists agree". The pass that built one may delete only what the inventory before it also found unreferenced.
struct CommitBed : GcBed {
  uint64_t epoch = 0;

  CommitBed() {
    provider.answer.complete = true;
    provider.head = head_of(1);
    provider.heads[head_of(1)] = complete_release({});
  }
  int64_t now_ns() { return static_cast<int64_t>(bed.wall.unix_ms()) * 1'000'000; }
  // One pass, `later` after the last, a commit having landed just before it.
  PassReport pass_after_commit(std::chrono::milliseconds later = 10ms) {
    bed.time.advance(later);
    bed.wall.advance(later);
    provider.known = ++provider.current_generation;
    provider.epoch = contract::ControlEpoch{++epoch, bed.time.now()};
    bed.time.advance(5ms);
    bed.wall.advance(5ms);
    const auto report = pass();
    EXPECT_TRUE(report.rebuilt_inventory);
    return report;
  }
};

class LedgerCollectorUnderCommits : public ::testing::TestWithParam<RetentionClass> {
 protected:
  CommitBed gc;

  ObjectId put() {
    if (GetParam() == data) return gc.put_old(1);
    const auto bytes = pattern(4096 + 47);
    const auto id = store::object_id(bytes);
    EXPECT_TRUE(gc.control_store->put(id, bytes));
    return id;
  }
  bool has(const ObjectId& id) { return GetParam() == data ? gc.pool->has(id) : gc.control_store->has(id); }
  size_t seen() { return (GetParam() == data ? gc.data_seen : gc.control_seen)->size(); }
  std::vector<ObjectId>& named() { return GetParam() == data ? gc.provider.answer.data : gc.provider.answer.control; }
};

// Commits that never stop do not keep an orphan: the first pass has one list and does nothing, the second sees the object in
// neither, and the first past its grace takes it.
TEST_P(LedgerCollectorUnderCommits, AnOrphanGoesOnceTwoListsAgreeAndItsGraceHasRun) {
  const auto orphan = put();
  const auto first = gc.pass_after_commit();
  EXPECT_EQ(first.data->reason, "inventory rebuilt this pass");
  EXPECT_EQ(first.control->reason, "inventory rebuilt this pass");
  EXPECT_EQ(seen(), 0u);
  (void)gc.pass_after_commit();
  EXPECT_EQ(seen(), 1u);
  EXPECT_TRUE(has(orphan));
  (void)gc.pass_after_commit(30min);
  EXPECT_TRUE(has(orphan)) << "inside its grace";
  (void)gc.pass_after_commit(31min);
  EXPECT_FALSE(has(orphan));
}

// A forced race: a reference to an old object appears between the two inventories. It is kept, by the list that names it and by
// the next one, which has that list to agree with, and its wait begins again.
TEST_P(LedgerCollectorUnderCommits, AReferenceThatAppearsBetweenTheTwoListsKeepsTheObject) {
  const auto object = put();
  (void)gc.pass_after_commit();
  (void)gc.pass_after_commit();
  named() = {object};
  (void)gc.pass_after_commit(61min);
  EXPECT_TRUE(has(object)) << "the second list names it";
  EXPECT_EQ(seen(), 0u);
  named().clear();
  (void)gc.pass_after_commit(61min);
  EXPECT_TRUE(has(object)) << "the first list names it";
  EXPECT_EQ(seen(), 0u);
  (void)gc.pass_after_commit(61min);
  EXPECT_TRUE(has(object)) << "seen in neither for the first time";
  EXPECT_EQ(seen(), 1u);
  (void)gc.pass_after_commit(61min);
  EXPECT_FALSE(has(object));
}

// A forced race: a head moves during the pass, after the inventory was built. What it may name is kept until a list has caught up.
TEST_P(LedgerCollectorUnderCommits, AHeadThatMovesDuringThePassKeepsTheObject) {
  const auto object = put();
  (void)gc.pass_after_commit();
  (void)gc.pass_after_commit();
  size_t moved = 0;
  gc.before_held = [&](const ObjectId& id) {
    if (id != object || moved++) return;
    gc.provider.known = gc.provider.current_generation + 1;
  };
  (void)gc.pass_after_commit(61min);
  EXPECT_GT(moved, 0u) << "the sweep reached the object";
  EXPECT_TRUE(has(object));
  // The sweep stopped past it, so it is come to again in the walk after.
  (void)gc.pass_after_commit();
  (void)gc.pass_after_commit();
  EXPECT_FALSE(has(object));
}

// A forced race: a claim arrives after the build, as the sweep first asks about the object. The second question, under the mark,
// finds it.
TEST_P(LedgerCollectorUnderCommits, AClaimThatArrivesAfterTheBuildKeepsTheObject) {
  const auto object = put();
  (void)gc.pass_after_commit();
  (void)gc.pass_after_commit();
  dannan::identity::NodeId writer{};
  writer.bytes[0] = 9;
  size_t asked = 0;
  gc.before_held = [&](const ObjectId& id) {
    if (id != object) return;
    // After the claims were looked at, for the first question.
    if (asked++ == 0) gc.retention->retain(GetParam(), object, {writer, 1});
  };
  (void)gc.pass_after_commit(61min);
  EXPECT_EQ(asked, 1u) << "the second question ends at the claim";
  EXPECT_TRUE(gc.retention->retained(GetParam(), object));
  EXPECT_TRUE(has(object));
  (void)gc.pass_after_commit(61min);
  (void)gc.pass_after_commit(61min);
  EXPECT_TRUE(has(object));
}

INSTANTIATE_TEST_SUITE_P(BothClasses, LedgerCollectorUnderCommits, ::testing::Values(data, control),
                         [](const auto& each) { return std::string(each.param == data ? "Data" : "Control"); });

// An earlier inventory that could not be read whole is nothing to agree with.
TEST(LedgerCollector, AnIncompleteEarlierInventoryAgreesWithNothing) {
  CommitBed gc;
  const auto orphan = gc.put_old(1);
  (void)gc.pass_after_commit();
  (void)gc.pass_after_commit();
  gc.provider.answer.complete = false;
  EXPECT_FALSE(gc.pass_after_commit(61min).data->permitted);
  gc.provider.answer.complete = true;
  EXPECT_FALSE(gc.pass_after_commit().data->permitted);
  EXPECT_TRUE(gc.pool->has(orphan));
  EXPECT_TRUE(gc.pass_after_commit().data->permitted);
  EXPECT_FALSE(gc.pool->has(orphan));
}

// What a retirement in its grace protects, in either list, is not yet seen unreferenced.
TEST(LedgerCollector, ARetirementInItsGraceProtectsThroughEitherList) {
  CommitBed gc;
  const auto object = gc.put_old(1);
  gc.provider.answer.garbage = {Garbage{object, gc.now_ns(), {}}};
  (void)gc.pass_after_commit();
  gc.provider.answer.garbage.clear();
  EXPECT_TRUE(gc.pass_after_commit().data->permitted);
  EXPECT_EQ(gc.data_seen->size(), 0u);
  (void)gc.pass_after_commit();
  EXPECT_EQ(gc.data_seen->size(), 1u);
}

// Commits that never stop do not keep a retirement either: one goes once both lists hold it past its grace, a stale one once both
// call it so, a batch once both hold it matured. Stamping takes nothing away, so it waits for no agreement.
TEST(LedgerCollector, UnderCommitsATombstoneGoesOnceBothListsHoldItPastItsGrace) {
  CommitBed gc;
  const auto stale = gc.put_old(1), retired = gc.put_old(2), unstamped = gc.put_old(3);
  ObjectId batch{};
  batch.bytes[0] = 0xb0;
  gc.provider.answer.data = {stale};
  gc.provider.answer.garbage = {Garbage{stale, gc.now_ns(), {}}, Garbage{retired, gc.now_ns(), {}}, Garbage{unstamped, 0, {}}};
  gc.provider.answer.batches = {GarbageBatch{batch, gc.now_ns(), 1}};

  EXPECT_FALSE(gc.pass_after_commit().tombstones->permitted);
  EXPECT_TRUE(gc.provider.collected.empty());
  EXPECT_TRUE(gc.pass_after_commit().tombstones->permitted);
  ASSERT_EQ(gc.provider.collected.size(), 1u);
  ASSERT_EQ(gc.provider.collected[0].erase.size(), 1u);
  EXPECT_EQ(gc.provider.collected[0].erase[0].id, stale);
  ASSERT_EQ(gc.provider.collected[0].stamp.size(), 1u);
  EXPECT_EQ(gc.provider.collected[0].stamp[0].id, unstamped);
  EXPECT_TRUE(gc.provider.collected[0].matured_batches.empty());
  (void)gc.pass_after_commit(61min);
  ASSERT_EQ(gc.provider.collected.size(), 2u);
  ASSERT_EQ(gc.provider.collected[1].erase.size(), 2u);
  EXPECT_EQ(gc.provider.collected[1].erase[0].id, stale);
  EXPECT_EQ(gc.provider.collected[1].erase[1].id, retired);
  EXPECT_EQ(gc.provider.collected[1].matured_batches, std::vector<ObjectId>{batch});
}

// A forced race: a late write of what was retired arrives between the two lists. Its tombstone, which the owner's merge judges
// the write by, is not taken away in that pass, nor is one retired again since.
TEST(LedgerCollector, ALateWriteBetweenTheTwoListsKeepsTheTombstone) {
  CommitBed gc;
  const auto written = gc.put_old(1), again = gc.put_old(2);
  dannan::identity::NodeId first{}, second{};
  first.bytes[0] = 1;
  second.bytes[0] = 2;
  const auto retired = gc.now_ns();
  gc.provider.answer.garbage = {Garbage{written, retired, first}, Garbage{again, retired, first}};
  (void)gc.pass_after_commit();
  (void)gc.pass_after_commit(59min);
  gc.provider.collected.clear();
  gc.provider.answer.data = {written};
  gc.provider.answer.garbage = {Garbage{written, retired, first}, Garbage{again, retired, second}};
  EXPECT_TRUE(gc.pass_after_commit(2min).tombstones->permitted);
  ASSERT_EQ(gc.provider.collected.size(), 1u);
  EXPECT_TRUE(gc.provider.collected[0].erase.empty());
  EXPECT_TRUE(gc.pool->has(written));
  // Both lists now say the same of each.
  (void)gc.pass_after_commit();
  ASSERT_EQ(gc.provider.collected.size(), 2u);
  EXPECT_EQ(gc.provider.collected[1].erase.size(), 2u);
}

// A forced race: a head moves after the build and before the tombstones are looked at. Nothing is taken until a list has it.
TEST(LedgerCollector, AHeadThatMovesAfterTheBuildKeepsTheTombstones) {
  CommitBed gc;
  const auto retired = gc.put_old(1);
  ObjectId batch{};
  batch.bytes[0] = 0xb0;
  gc.provider.answer.garbage = {Garbage{retired, gc.now_ns(), {}}};
  gc.provider.answer.batches = {GarbageBatch{batch, gc.now_ns(), 1}};
  (void)gc.pass_after_commit();
  (void)gc.pass_after_commit();
  gc.provider.collected.clear();
  gc.provider.walk = [&](const std::function<void()>&) { gc.provider.known = gc.provider.current_generation + 1; };
  (void)gc.pass_after_commit(61min);
  for (const auto& collection : gc.provider.collected) {
    EXPECT_TRUE(collection.erase.empty());
    EXPECT_TRUE(collection.matured_batches.empty());
  }
  gc.provider.walk = {};
  gc.provider.collected.clear();
  (void)gc.pass_after_commit();
  ASSERT_EQ(gc.provider.collected.size(), 1u);
  EXPECT_EQ(gc.provider.collected[0].erase.size(), 1u);
  EXPECT_EQ(gc.provider.collected[0].matured_batches, std::vector<ObjectId>{batch});
}

// An incomplete release is never published: claims are not released
// against it, and a claimed object outlives any grace. A complete one at a
// later head releases them.
TEST(LedgerCollector, AnIncompleteReleaseIsNeverPublished) {
  GcBed gc;
  const auto writer = NodeId::random();
  const auto claimed = gc.put_old(1);
  gc.retention->retain(data, claimed, {writer, 1});
  gc.provider.answer.complete = true;
  gc.provider.head = head_of(1);
  auto partial = complete_release({{writer, 1}});
  partial.complete = false;
  gc.provider.heads[head_of(1)] = partial;
  for (int i = 0; i < 4; ++i) {
    (void)gc.pass();
    gc.bed.wall.advance(2h);
  }
  EXPECT_FALSE(gc.ledger->release());
  EXPECT_TRUE(gc.traced("release-horizon incomplete"));
  EXPECT_TRUE(gc.retention->retained(data, claimed));
  EXPECT_TRUE(gc.pool->has(claimed));

  gc.provider.head = head_of(2);
  gc.provider.heads[head_of(2)] = complete_release({{writer, 1}});
  const auto released = gc.pass();
  ASSERT_TRUE(gc.ledger->release());
  EXPECT_EQ(gc.ledger->release()->head(), head_of(2));
  EXPECT_EQ(released.released_data, 1u);
  EXPECT_FALSE(gc.retention->retained(data, claimed));
  // Seen unreferenced and unclaimed from here, it goes a grace later.
  EXPECT_TRUE(gc.pool->has(claimed));
  gc.bed.wall.advance(2h);
  (void)gc.pass();
  EXPECT_FALSE(gc.pool->has(claimed));
}

// A claim from a branch this node has not seen survives the sweeps: the
// head's clock has seen the other node only up to an earlier write, so its
// claim stays, and a copy with any local claim is untouchable however long
// it is unreferenced. Once a head has seen it, it goes a grace later.
TEST(LedgerCollector, AClaimFromAnUnseenBranchSurvivesTheSweeps) {
  GcBed gc;
  const auto here = NodeId::random();
  const auto away = NodeId::random();
  const auto object = gc.put_old(3);
  gc.retention->retain(data, object, {here, 1});
  gc.retention->retain(data, object, {away, 4});
  gc.provider.answer.complete = true;
  gc.provider.head = head_of(1);
  gc.provider.heads[head_of(1)] = complete_release({{here, 1}, {away, 3}});
  for (int i = 0; i < 6; ++i) {
    (void)gc.pass();
    gc.bed.wall.advance(24h);
  }
  EXPECT_TRUE(gc.retention->retained(data, object));
  EXPECT_TRUE(gc.pool->has(object));
  EXPECT_EQ(gc.data_seen->size(), 0u);

  gc.provider.head = head_of(2);
  gc.provider.heads[head_of(2)] = complete_release({{here, 1}, {away, 4}});
  (void)gc.pass();
  EXPECT_FALSE(gc.retention->retained(data, object));
  gc.bed.wall.advance(2h);
  (void)gc.pass();
  EXPECT_FALSE(gc.pool->has(object));
}

// Tombstone collection: stale retirements and those past their grace are
// erased, unstamped ones stamped, matured batches dropped, all handed to the
// owner; a retirement in its grace protects its object from the sweep.
TEST(LedgerCollector, TombstoneCollectionHandsItsDecisionsToTheOwner) {
  GcBed gc;
  const auto now_ns = static_cast<int64_t>(gc.bed.wall.unix_ms()) * 1'000'000;
  const int64_t hour_ns = 3600LL * 1'000'000'000;
  const auto stale = gc.put_old(1);
  const auto matured = gc.put_old(2);
  const auto fresh = gc.put_old(3);
  const auto unstamped = gc.put_old(4);
  ObjectId batch_old{};
  batch_old.bytes[0] = 0xb0;
  ObjectId batch_new{};
  batch_new.bytes[0] = 0xb1;
  gc.provider.answer.complete = true;
  gc.provider.answer.data = {stale};
  gc.provider.answer.garbage = {Garbage{stale, now_ns - 2 * hour_ns, {}}, Garbage{matured, now_ns - 2 * hour_ns, {}}, Garbage{fresh, now_ns, {}},
                                Garbage{unstamped, 0, {}}};
  gc.provider.answer.batches = {GarbageBatch{batch_old, now_ns - 2 * hour_ns, 3}, GarbageBatch{batch_new, now_ns, 1}};
  gc.provider.head = head_of(1);
  gc.provider.heads[head_of(1)] = complete_release({});

  (void)gc.pass();
  EXPECT_TRUE(gc.provider.collected.empty());
  const auto open = gc.pass();
  EXPECT_TRUE(open.tombstones->permitted);
  ASSERT_EQ(gc.provider.collected.size(), 1u);
  const auto& collection = gc.provider.collected.front();
  ASSERT_EQ(collection.erase.size(), 2u);
  EXPECT_EQ(collection.erase[0].id, stale);
  EXPECT_EQ(collection.erase[1].id, matured);
  ASSERT_EQ(collection.stamp.size(), 1u);
  EXPECT_EQ(collection.stamp[0].id, unstamped);
  EXPECT_EQ(collection.matured_batches, std::vector<ObjectId>{batch_old});
  // Batches are referenced CONTROL.
  EXPECT_TRUE(gc.ledger->inventory()->referenced(control, batch_old));
  EXPECT_TRUE(gc.traced("tombstones erase=["));

  gc.bed.wall.advance(61min);
  (void)gc.pass();
  // The referenced object stays; the matured retirement's goes; the fresh
  // and unstamped retirements protect theirs.
  EXPECT_TRUE(gc.pool->has(stale));
  EXPECT_FALSE(gc.pool->has(matured));
  EXPECT_TRUE(gc.pool->has(fresh));
  EXPECT_TRUE(gc.pool->has(unstamped));
}

// A running operation's hold keeps a DATA object past its grace, and the wait starts again when the
// hold ends.
TEST(LedgerCollector, AHeldDataObjectIsKeptAndWaitsItsWholeGraceOnceLetGo) {
  GcBed gc;
  const auto held = gc.put_old(1);
  const auto loose = gc.put_old(2);
  gc.provider.answer.complete = true;
  gc.provider.head = head_of(1);
  gc.provider.heads[head_of(1)] = complete_release({});
  (void)gc.pass();
  (void)gc.pass();
  std::optional<Hold> hold(std::in_place, *gc.holds);
  EXPECT_TRUE(hold->add(std::vector<ObjectId>{held}).empty());
  gc.bed.wall.advance(61min);
  (void)gc.pass();
  EXPECT_TRUE(gc.pool->has(held));
  EXPECT_FALSE(gc.pool->has(loose));
  hold.reset();
  (void)gc.pass();
  EXPECT_TRUE(gc.pool->has(held));
  gc.bed.wall.advance(61min);
  (void)gc.pass();
  EXPECT_FALSE(gc.pool->has(held));
}

// The same for CONTROL: held, it outlives every epoch, and what was counted of its wait is dropped.
TEST(LedgerCollector, AHeldControlObjectIsKeptThroughEveryEpochUntilItIsLetGo) {
  GcBed gc;
  gc.provider.epoch = contract::ControlEpoch{1, gc.bed.time.now()};
  const auto bytes = pattern(4096 + 41);
  const auto id = store::object_id(bytes);
  ASSERT_TRUE(gc.control_store->put(id, bytes));
  const std::vector<ObjectId> no_live;
  std::optional<Hold> hold(std::in_place, *gc.holds);
  EXPECT_TRUE(hold->add(std::vector<ObjectId>{id}).empty());
  const auto epochs = [&](uint64_t from, uint64_t to) {
    for (uint64_t epoch = from; epoch <= to; ++epoch) {
      gc.provider.epoch = contract::ControlEpoch{epoch, gc.bed.time.now()};
      gc.bed.time.advance(5ms);
      gc.bed.wall.advance(5ms);
      for (int i = 0; i < 4; ++i) (void)gc.collector->control_gc_step(no_live, 0ms, 64, nullptr, gc.bed.wall.unix_ms());
    }
  };
  epochs(2, 5);
  EXPECT_TRUE(gc.control_store->has(id));

  // Seen unreferenced before it was held: the sweep that finds the hold forgets it.
  (void)gc.control_seen->matured(id, gc.bed.wall.unix_ms(), 1h);
  gc.bed.wall.advance(61min);
  for (int i = 0; i < 4; ++i) (void)gc.collector->control_gc_step(no_live, 1h, 64, gc.control_seen.get(), gc.bed.wall.unix_ms());
  EXPECT_FALSE(gc.control_seen->matured(id, gc.bed.wall.unix_ms(), 1h));

  hold.reset();
  epochs(6, 8);
  EXPECT_FALSE(gc.control_store->has(id));
}

// A CONTROL object nothing names, in a bed whose sweeps each run in a later epoch.
struct SoonerBed : GcBed {
  ObjectId id;
  uint64_t epoch = 0;

  SoonerBed() {
    const auto bytes = pattern(4096 + 43);
    id = store::object_id(bytes);
    EXPECT_TRUE(control_store->put(id, bytes));
    sooner = [](const ObjectId&) { return true; };
  }

  // One sweep, `later` after the last, in an epoch begun just before it.
  size_t sweep(std::chrono::milliseconds later) {
    bed.time.advance(later);
    bed.wall.advance(later);
    provider.epoch = contract::ControlEpoch{++epoch, bed.time.now()};
    bed.time.advance(5ms);
    bed.wall.advance(5ms);
    return collector->control_gc_step(std::vector<ObjectId>{}, 1h, 64, control_seen.get(), bed.wall.unix_ms());
  }
};

// Unreferenced for the retry window and kept by nothing in the cluster, a CONTROL object goes then, not at the grace; nobody is
// asked before.
TEST(LedgerCollector, AControlObjectNothingKeepsGoesAfterTheRetryWindow) {
  SoonerBed gc;
  EXPECT_EQ(gc.sweep(10ms), 0u);
  EXPECT_EQ(gc.sweep(500ms), 0u);
  EXPECT_TRUE(gc.asked.empty());
  EXPECT_TRUE(gc.control_store->has(gc.id));
  EXPECT_EQ(gc.sweep(2s), 1u);
  EXPECT_FALSE(gc.control_store->has(gc.id));
  EXPECT_EQ(gc.asked, (std::vector<std::vector<ObjectId>>{{gc.id}}));
  EXPECT_EQ(gc.told_removed, std::vector<ObjectId>{gc.id});
}

// One the members do not all give up is kept, asked about again at the next sweep, and goes at the grace, unasked.
TEST(LedgerCollector, AControlObjectAMemberMayKeepWaitsTheGrace) {
  SoonerBed gc;
  gc.unkept = [](const std::vector<ObjectId>&) { return std::vector<ObjectId>{}; };
  (void)gc.sweep(10ms);
  EXPECT_EQ(gc.sweep(2s), 0u);
  EXPECT_EQ(gc.sweep(2s), 0u);
  EXPECT_EQ(gc.asked.size(), 2u);
  EXPECT_TRUE(gc.control_store->has(gc.id));
  EXPECT_EQ(gc.sweep(61min), 1u);
  EXPECT_EQ(gc.asked.size(), 2u);
  EXPECT_FALSE(gc.control_store->has(gc.id));
}

// A question that fails keeps everything, and the sweep goes on.
TEST(LedgerCollector, AFailedQuestionKeepsWhatItAskedAbout) {
  SoonerBed gc;
  gc.unkept = [](const std::vector<ObjectId>&) -> std::vector<ObjectId> { throw std::runtime_error("no member answers"); };
  (void)gc.sweep(10ms);
  EXPECT_NO_THROW(EXPECT_EQ(gc.sweep(2s), 0u));
  EXPECT_EQ(gc.asked.size(), 1u);
  EXPECT_TRUE(gc.control_store->has(gc.id));
}

// One this node says may not go sooner (never claimed, or put again) is asked of nobody.
TEST(LedgerCollector, AControlObjectNotDueSoonerIsNeverAskedAbout) {
  SoonerBed gc;
  gc.sooner = [](const ObjectId&) { return false; };
  (void)gc.sweep(10ms);
  EXPECT_EQ(gc.sweep(2s), 0u);
  EXPECT_TRUE(gc.asked.empty());
  EXPECT_TRUE(gc.control_store->has(gc.id));
  EXPECT_EQ(gc.sweep(61min), 1u);
}

// What came to be held, claimed or put again while the members were asked is kept, whatever they answered.
TEST(LedgerCollector, WhatIsWantedWhileTheMembersAreAskedIsKept) {
  const std::vector<std::function<void(SoonerBed&, std::optional<Hold>&)>> wants{
      [](SoonerBed& gc, std::optional<Hold>& hold) {
        hold.emplace(*gc.holds);
        EXPECT_TRUE(hold->add(std::vector<ObjectId>{gc.id}).empty());
      },
      [](SoonerBed& gc, std::optional<Hold>&) { gc.retention->retain(control, gc.id, {NodeId::random(), 1}); },
      [](SoonerBed& gc, std::optional<Hold>&) { EXPECT_TRUE(gc.control_store->put(gc.id, pattern(4096 + 43))); },
  };
  for (size_t i = 0; i < wants.size(); ++i) {
    SCOPED_TRACE(i);
    SoonerBed gc;
    std::optional<Hold> hold;
    gc.unkept = [&](const std::vector<ObjectId>& ids) {
      wants[i](gc, hold);
      return ids;
    };
    (void)gc.sweep(10ms);
    EXPECT_EQ(gc.sweep(2s), 0u);
    EXPECT_EQ(gc.asked.size(), 1u);
    EXPECT_TRUE(gc.control_store->has(gc.id));
  }
}

// So is what was held or claimed and let go again meanwhile: the claim may have passed to a member that had answered. The
// round is void, and the object is asked about again.
TEST(LedgerCollector, WhatWasWantedAndLetGoWhileTheMembersWereAskedIsAskedAboutAgain) {
  const std::vector<std::function<void(SoonerBed&)>> came_and_ended{
      [](SoonerBed& gc) {
        Hold hold(*gc.holds);
        EXPECT_TRUE(hold.add(std::vector<ObjectId>{gc.id}).empty());
      },
      [](SoonerBed& gc) {
        const auto author = NodeId::random();
        gc.retention->retain(control, gc.id, {author, 1});
        EXPECT_EQ(gc.retention->release_observed(control, {gc.id}, {{author, 1}}), 1u);
      },
  };
  for (size_t i = 0; i < came_and_ended.size(); ++i) {
    SCOPED_TRACE(i);
    SoonerBed gc;
    gc.unkept = [&](const std::vector<ObjectId>& ids) {
      if (gc.asked.size() == 1) came_and_ended[i](gc);
      return ids;
    };
    (void)gc.sweep(10ms);
    EXPECT_EQ(gc.sweep(2s), 0u) << "freed on answers given before the claim came";
    EXPECT_EQ(gc.asked.size(), 1u);
    EXPECT_TRUE(gc.control_store->has(gc.id));
    // Nothing keeps it, so a round of its own lets it go, well inside the grace.
    for (int pass = 0; pass < 3; ++pass) (void)gc.sweep(2s);
    EXPECT_EQ(gc.asked.size(), 2u);
    EXPECT_FALSE(gc.control_store->has(gc.id));
  }
}

// An answer older than the grace says nothing of now, by the node's steady clock: the wall stands still here.
TEST(LedgerCollector, AnswersOlderThanTheGraceFreeNothingAndAreAskedForAgain) {
  SoonerBed gc;
  gc.unkept = [&](const std::vector<ObjectId>& ids) {
    if (gc.asked.size() == 1) gc.bed.time.advance(61min);
    return ids;
  };
  (void)gc.sweep(10ms);
  EXPECT_EQ(gc.sweep(2s), 0u) << "freed on answers older than the grace";
  EXPECT_EQ(gc.asked.size(), 1u);
  EXPECT_TRUE(gc.control_store->has(gc.id));
  for (int pass = 0; pass < 3; ++pass) (void)gc.sweep(2s);
  EXPECT_EQ(gc.asked.size(), 2u);
  EXPECT_FALSE(gc.control_store->has(gc.id));
}

// A new epoch begun while the members were asked may have staged the object: it is kept.
TEST(LedgerCollector, AnEpochBegunWhileTheMembersAreAskedKeepsWhatWasAskedAbout) {
  SoonerBed gc;
  gc.unkept = [&](const std::vector<ObjectId>& ids) {
    gc.provider.epoch = contract::ControlEpoch{++gc.epoch, gc.bed.time.now()};
    return ids;
  };
  (void)gc.sweep(10ms);
  EXPECT_EQ(gc.sweep(2s), 0u);
  EXPECT_EQ(gc.asked.size(), 1u);
  EXPECT_TRUE(gc.control_store->has(gc.id));
}

// Macha (test_hydration_catalogue.cpp): CONTROL publication is data before
// metadata. An object written after the current CONTROL epoch began is kept
// by GC even with zero grace, and becomes an ordinary orphan once a later
// epoch stands.
TEST(LedgerCollector, AControlObjectStagedInTheCurrentEpochIsKept) {
  GcBed gc;
  gc.provider.epoch = contract::ControlEpoch{1, gc.bed.time.now()};
  Bytes staged = pattern(4096 + 37);
  staged[0] ^= 0x6d;
  const auto staged_id = store::object_id(staged);
  ASSERT_TRUE(gc.control_store->put(staged_id, staged));
  gc.bed.time.advance(5ms);
  gc.bed.wall.advance(5ms);
  const std::vector<ObjectId> no_live;
  for (int i = 0; i < 4; ++i) (void)gc.collector->control_gc_step(no_live, 0ms, 64, nullptr, gc.bed.wall.unix_ms());
  EXPECT_TRUE(gc.control_store->has(staged_id));
  // The owner publishes a successor: a new epoch.
  gc.provider.epoch = contract::ControlEpoch{2, gc.bed.time.now()};
  gc.bed.time.advance(5ms);
  gc.bed.wall.advance(5ms);
  const std::vector<ObjectId> live{store::object_id(pattern(64, 1))};
  for (int i = 0; i < 4 && gc.control_store->has(staged_id); ++i) (void)gc.collector->control_gc_step(live, 0ms, 64, nullptr, gc.bed.wall.unix_ms());
  EXPECT_FALSE(gc.control_store->has(staged_id));
}

// A CONTROL removal is held in the epoch it was judged in: a new epoch begun
// before the hold stops it. Without an epoch, CONTROL GC removes nothing; a
// claimed or referenced CONTROL object stays in any epoch.
TEST(LedgerCollector, AControlRemovalNeverRacesANewEpoch) {
  GcBed gc;
  const std::vector<ObjectId> no_live;
  const auto orphan_bytes = pattern(2048, 7);
  const auto claimed_bytes = pattern(2048, 8);
  const auto live_bytes = pattern(2048, 9);
  const auto orphan = store::object_id(orphan_bytes);
  const auto claimed = store::object_id(claimed_bytes);
  const auto live = store::object_id(live_bytes);
  for (const auto* bytes : {&orphan_bytes, &claimed_bytes, &live_bytes}) ASSERT_TRUE(gc.control_store->put(store::object_id(*bytes), *bytes));
  gc.retention->retain(control, claimed, {NodeId::random(), 1});
  gc.bed.wall.advance(1h);
  EXPECT_EQ(gc.collector->control_gc_step(no_live, 0ms, 64, nullptr, gc.bed.wall.unix_ms()), 0u);

  gc.provider.epoch = contract::ControlEpoch{1, gc.bed.time.now()};
  gc.bed.time.advance(1s);
  // First seen unreferenced in epoch 1.
  const std::vector<ObjectId> referenced{live};
  (void)gc.collector->control_gc_step(referenced, 0ms, 64, gc.control_seen.get(), gc.bed.wall.unix_ms());
  gc.provider.epoch = contract::ControlEpoch{2, gc.bed.time.now()};
  gc.bed.time.advance(1s);
  gc.bed.wall.advance(1s);
  gc.provider.before_hold = [&] { gc.provider.epoch = contract::ControlEpoch{3, gc.bed.time.now()}; };
  EXPECT_EQ(gc.collector->control_gc_step(referenced, 0ms, 64, gc.control_seen.get(), gc.bed.wall.unix_ms()), 0u);
  EXPECT_TRUE(gc.control_store->has(orphan));

  gc.provider.before_hold = {};
  gc.bed.time.advance(1s);
  gc.bed.wall.advance(1s);
  size_t removed = 0;
  for (int i = 0; i < 4; ++i) removed += gc.collector->control_gc_step(referenced, 0ms, 64, gc.control_seen.get(), gc.bed.wall.unix_ms());
  EXPECT_EQ(removed, 1u);
  EXPECT_FALSE(gc.control_store->has(orphan));
  EXPECT_TRUE(gc.control_store->has(claimed));
  EXPECT_TRUE(gc.control_store->has(live));
}

// The CONTROL sweep in a pass: release of CONTROL claims against the
// release head, the step on this node's own clock and its sightings, then
// the prune.
TEST(LedgerCollector, TheControlSweepReleasesRemovesAndPrunes) {
  GcBed gc;
  const auto writer = NodeId::random();
  const auto bytes = pattern(2048, 3);
  const auto object = store::object_id(bytes);
  ASSERT_TRUE(gc.control_store->put(object, bytes));
  gc.retention->retain(control, object, {writer, 2});
  gc.provider.answer.complete = true;
  gc.provider.head = head_of(1);
  gc.provider.heads[head_of(1)] = complete_release({{writer, 2}});
  gc.provider.epoch = contract::ControlEpoch{1, gc.bed.time.now()};
  (void)gc.pass();
  const auto released = gc.pass();
  EXPECT_TRUE(released.control->permitted);
  EXPECT_EQ(released.released_control, 1u);
  EXPECT_FALSE(gc.retention->retained(control, object));
  // First seen unreferenced, in epoch 1, by that pass: it stays through the
  // epoch and the grace.
  EXPECT_TRUE(gc.control_store->has(object));
  gc.bed.wall.advance(2h);
  (void)gc.pass();
  EXPECT_TRUE(gc.control_store->has(object));
  EXPECT_TRUE(gc.told_removed.empty());
  gc.provider.epoch = contract::ControlEpoch{2, gc.bed.time.now()};
  gc.bed.time.advance(1s);
  const auto removed = gc.pass();
  EXPECT_EQ(removed.removed_control, 1u);
  EXPECT_FALSE(gc.control_store->has(object));
  // What was owed of it is void, so whoever keeps that is told.
  EXPECT_EQ(gc.told_removed, (std::vector<ObjectId>{object}));
  // Its causality tombstone goes once the object is gone.
  (void)gc.pass();
  EXPECT_TRUE(gc.retention->claims(control, object).removed.empty());
}

// A head that arrives while the DATA sweep runs may name what the sweep's
// inventory does not: the sweep ends before its next delete, keeps what it had
// seen, and a later pass judges by an inventory that has read the head.
TEST(LedgerCollector, AHeadArrivingDuringTheDataSweepEndsIt) {
  GcBed gc;
  gc.provider.answer.complete = true;
  gc.provider.head = head_of(1);
  gc.provider.heads[head_of(1)] = complete_release({});
  const std::vector<ObjectId> orphans{gc.put_old(1), gc.put_old(2)};
  const auto held = [&] { return std::count_if(orphans.begin(), orphans.end(), [&](const ObjectId& id) { return gc.pool->has(id); }); };
  (void)gc.pass();
  (void)gc.pass();
  ASSERT_EQ(gc.data_seen->size(), 2u);
  gc.bed.wall.advance(2h);

  PassDue due;
  due.garbage_due = true;
  due.gc_due = true;
  due.should_yield = [&] {
    if (held() == 1) gc.provider.current_generation = gc.provider.known = 2;
    return false;
  };
  const auto swept = gc.collector->pass(due);
  EXPECT_TRUE(swept.data->permitted);
  ASSERT_EQ(held(), 1);
  EXPECT_TRUE(swept.swept_data.deferred);
  EXPECT_FALSE(swept.swept_data.complete);
  EXPECT_EQ(gc.data_seen->size(), 1u);

  const auto named = gc.pool->has(orphans[0]) ? orphans[0] : orphans[1];
  gc.provider.answer.data = {named};
  EXPECT_TRUE(gc.pass().rebuilt_inventory);
  for (int i = 0; i < 3; ++i) EXPECT_TRUE(gc.pass().data->permitted);
  EXPECT_TRUE(gc.pool->has(named));
}

// The CONTROL sweep ends in the same way. The head arrives as the first object
// is about to go, so that one is past the check; the second is not.
TEST(LedgerCollector, AHeadArrivingDuringTheControlSweepEndsIt) {
  GcBed gc;
  gc.provider.answer.complete = true;
  gc.provider.head = head_of(1);
  gc.provider.heads[head_of(1)] = complete_release({});
  gc.provider.epoch = contract::ControlEpoch{1, gc.bed.time.now()};
  std::vector<ObjectId> orphans;
  for (const uint8_t salt : {uint8_t{4}, uint8_t{5}}) {
    const auto bytes = pattern(2048, salt);
    orphans.push_back(store::object_id(bytes));
    ASSERT_TRUE(gc.control_store->put(orphans.back(), bytes));
  }
  const auto held = [&] { return std::count_if(orphans.begin(), orphans.end(), [&](const ObjectId& id) { return gc.control_store->has(id); }); };
  gc.bed.time.advance(1s);
  (void)gc.pass();
  (void)gc.pass();
  ASSERT_EQ(held(), 2);
  gc.bed.wall.advance(2h);
  gc.provider.epoch = contract::ControlEpoch{2, gc.bed.time.now()};
  gc.bed.time.advance(1s);
  gc.provider.before_hold = [&] { gc.provider.current_generation = gc.provider.known = 2; };
  EXPECT_EQ(gc.pass().removed_control, 1u);
  ASSERT_EQ(held(), 1);
  EXPECT_EQ(gc.control_seen->size(), 1u);

  const auto named = gc.control_store->has(orphans[0]) ? orphans[0] : orphans[1];
  gc.provider.answer.control = {named};
  EXPECT_TRUE(gc.pass().rebuilt_inventory);
  for (int i = 0; i < 3; ++i) EXPECT_TRUE(gc.pass().control->permitted);
  EXPECT_TRUE(gc.control_store->has(named));
}

// The debt goes in the step that removes the object, under the same view of heads and
// claims (the coordinator's condition, 2026-12-16). A claim that arrives once the sweep has
// found the object unclaimed, and before it is marked to go, keeps the object and its debt.
TEST(LedgerCollector, AClaimArrivingDuringItsRemovalKeepsAControlObjectAndItsDebt) {
  GcBed gc;
  gc.provider.answer.complete = true;
  gc.provider.head = head_of(1);
  gc.provider.heads[head_of(1)] = complete_release({});
  gc.provider.epoch = contract::ControlEpoch{1, gc.bed.time.now()};
  const auto bytes = pattern(2048, 6);
  const auto object = store::object_id(bytes);
  ASSERT_TRUE(gc.control_store->put(object, bytes));
  ASSERT_EQ(gc.owed->owe_control({offer_of(object)}), 1u);
  gc.bed.time.advance(1s);
  (void)gc.pass();
  (void)gc.pass();
  ASSERT_EQ(gc.control_seen->size(), 1u);
  gc.bed.wall.advance(2h);
  gc.provider.epoch = contract::ControlEpoch{2, gc.bed.time.now()};
  gc.bed.time.advance(1s);
  bool claimed = false;
  gc.provider.before_hold = [&] {
    if (std::exchange(claimed, true)) return;
    EXPECT_FALSE(gc.retention->retained(control, object)) << "the sweep found it unclaimed";
    gc.retention->retain(control, object, {NodeId::random(), 1});
  };
  EXPECT_EQ(gc.pass().removed_control, 0u);
  ASSERT_TRUE(claimed);
  EXPECT_TRUE(gc.control_store->has(object));
  EXPECT_TRUE(gc.owed->control_contains(object));
  EXPECT_TRUE(gc.told_removed.empty());
}

// Nothing runs between an object's removal and the end of its debt: as the second object is
// about to go, the first is gone and owes nothing.
TEST(LedgerCollector, ARemovedControlObjectsDebtIsGoneBeforeTheSweepGoesOn) {
  GcBed gc;
  gc.provider.answer.complete = true;
  gc.provider.head = head_of(1);
  gc.provider.heads[head_of(1)] = complete_release({});
  gc.provider.epoch = contract::ControlEpoch{1, gc.bed.time.now()};
  std::vector<ObjectId> orphans;
  for (const uint8_t salt : {uint8_t{7}, uint8_t{8}}) {
    const auto bytes = pattern(2048, salt);
    orphans.push_back(store::object_id(bytes));
    ASSERT_TRUE(gc.control_store->put(orphans.back(), bytes));
    ASSERT_EQ(gc.owed->owe_control({offer_of(orphans.back())}), 1u);
  }
  gc.bed.time.advance(1s);
  (void)gc.pass();
  (void)gc.pass();
  gc.bed.wall.advance(2h);
  gc.provider.epoch = contract::ControlEpoch{2, gc.bed.time.now()};
  gc.bed.time.advance(1s);
  std::vector<size_t> owed_at;
  gc.before_removal = [&](const ObjectId& id) {
    EXPECT_TRUE(gc.owed->control_contains(id)) << "owed until it is gone";
    owed_at.push_back(gc.owed->control_size());
  };
  EXPECT_EQ(gc.pass().removed_control, 2u);
  EXPECT_EQ(owed_at, (std::vector<size_t>{2, 1}));
  EXPECT_EQ(gc.owed->control_size(), 0u);
}

// A delete's record is kept until a listing says the same, and one no listing covers is counted apart once it is
// older than the grace, whether or not there is a state to list.
TEST(LedgerCollector, APassEndsTheDeleteRecordsItsListingCoversAndCountsTheRest) {
  GcBed gc;
  const auto covered = NodeId::random();
  const auto uncovered = NodeId::random();
  const std::vector first{store::object_id(pattern(64, 1))};
  const std::vector second{store::object_id(pattern(64, 2))};
  gc.deletes->note(first, {{covered, 5}}, nullptr, gc.bed.wall.unix_ms());
  gc.deletes->note(second, {{uncovered, 5}}, nullptr, gc.bed.wall.unix_ms());

  auto listed = complete_release({{covered, 5}});
  contract::SpaceId space{};
  space.bytes[0] = 1;
  listed.spaces[space] = contract::SpaceCoverage{{{covered, 5}}, {covered}, true};
  gc.provider.answer.complete = true;
  gc.provider.head = head_of(1);
  gc.provider.heads[head_of(1)] = listed;
  (void)gc.pass();
  EXPECT_FALSE(gc.deletes->covers(first.front(), {covered, 5})) << "the listing says it now";
  EXPECT_TRUE(gc.deletes->covers(second.front(), {uncovered, 5}));
  EXPECT_EQ(gc.deletes->size(), 1u);
  EXPECT_EQ(gc.deletes->figures().past_grace, 0u);

  gc.bed.wall.advance(2h);
  (void)gc.pass();
  EXPECT_EQ(gc.deletes->figures().objects, 1u);
  EXPECT_EQ(gc.deletes->figures().past_grace, 1u);
}

contract::SpaceId space_of(uint8_t n) {
  contract::SpaceId out{};
  out.bytes[0] = n;
  return out;
}

// A copy no listing can release, since nothing says which space its claim speaks for, is counted with its bytes and
// since when; every copy with another reason to stay is not.
TEST(LedgerCollector, ACopyKeptBecauseItsClaimsSpaceCannotBeToldIsCounted) {
  GcBed gc;
  const auto own = NodeId::random();
  const auto listed_unproved = NodeId::random();
  const auto shared = NodeId::random();
  const auto unlisted = NodeId::random();
  const auto claim = [&](uint8_t salt, const NodeId& author) {
    const auto id = gc.put_old(salt);
    gc.retention->retain(data, id, {author, 5});
    return id;
  };
  (void)claim(1, listed_unproved);
  (void)claim(2, shared);
  (void)claim(3, unlisted);
  (void)claim(4, own);
  const auto named = claim(5, unlisted);
  const auto fresh = pattern(32 * 1024, 6);
  ASSERT_TRUE(gc.pool->put(store::object_id(fresh), fresh));
  gc.retention->retain(data, store::object_id(fresh), {unlisted, 5});
  gc.retention->retain(data, store::object_id(pattern(64, 7)), {unlisted, 5});

  auto listed = complete_release({{own, 4}}, {named});
  listed.spaces[space_of(1)] = contract::SpaceCoverage{{{own, 4}, {listed_unproved, 9}, {shared, 9}}, {own, shared}, true};
  listed.spaces[space_of(2)] = contract::SpaceCoverage{{{shared, 9}}, {shared}, true};
  gc.provider.answer.complete = true;
  gc.provider.head = head_of(1);
  gc.provider.heads[head_of(1)] = listed;
  (void)gc.pass();
  const auto figures = gc.unplaced->figures();
  EXPECT_EQ(figures.objects, 3u) << "listed but not proved, two spaces' own, and listed by none";
  EXPECT_EQ(figures.bytes, 3u * 32 * 1024);
  const auto now = gc.bed.wall.unix_ms();
  EXPECT_LE(figures.oldest_unix_ms, now - 47 * 3'600'000u);
  EXPECT_GE(figures.oldest_unix_ms, now - 49 * 3'600'000u);
}

// A pass looks at a bounded number of claims: the figures are those of a whole walk, never of part of one.
TEST(LedgerCollector, TheCountOfUnplacedClaimsIsPublishedOnlyByAWholeWalk) {
  GcBed gc(false, 2);
  for (const uint8_t salt : {uint8_t{1}, uint8_t{2}, uint8_t{3}}) gc.retention->retain(data, gc.put_old(salt), {NodeId::random(), 5});
  gc.provider.answer.complete = true;
  gc.provider.head = head_of(1);
  gc.provider.heads[head_of(1)] = complete_release({});
  (void)gc.pass();
  EXPECT_EQ(gc.unplaced->figures(), UnplacedClaims::Figures{}) << "the walk has not ended";
  for (int passes = 0; passes < 4 && gc.unplaced->figures().objects == 0; ++passes) (void)gc.pass();
  EXPECT_EQ(gc.unplaced->figures().objects, 3u);
}

TEST(LedgerCollector, APassOnTheClaimsAloneEndsNoDeleteRecordAndCountsThem) {
  GcBed gc(true);
  const auto author = NodeId::random();
  const std::vector ids{store::object_id(pattern(64, 1))};
  gc.deletes->note(ids, {{author, 5}}, nullptr, gc.bed.wall.unix_ms());
  gc.bed.wall.advance(2h);
  PassDue due;
  due.gc_due = true;
  (void)gc.collector->claims_pass(due, [] { return false; });
  EXPECT_TRUE(gc.deletes->covers(ids.front(), {author, 5}));
  EXPECT_EQ(gc.deletes->figures().past_grace, 1u);
}

}  // namespace
}  // namespace dagda::ledger
