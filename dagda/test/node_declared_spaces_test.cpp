//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// What a declared space's values stop naming is collected, and what they name is kept. From the
// design (every head space feeds the collector, by declaration): a space whose head records that its
// values say all they reference answers for its claims as a register space does, DATA and CONTROL
// alike; until its head records it, everything it claimed stays.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "dagda/context.h"
#include "dagda/contract/claim_store.h"
#include "dagda/heads/control_node_store.h"
#include "dagda/heads/exchange.h"
#include "dagda/heads/messages.h"
#include "dagda/heads/operation_hold.h"
#include "dagda/heads/put_numbers.h"
#include "dagda/heads/register_reachability.h"
#include "dagda/heads/space.h"
#include "dagda/heads/spaces.h"
#include "dagda/ledger/collector.h"
#include "dagda/ledger/holds.h"
#include "dagda/node.h"
#include "dagda/store/messages.h"
#include "dagda/store/remove.h"
#include "dagda/store/repair.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/heads.h"
#include "dagda/test/fixtures/heads_merge.h"
#include "dagda/test/fixtures/heads_space.h"
#include "dagda/test/fixtures/store.h"
#include "dagda/test/fixtures/tree.h"
#include "dannan/test/fixtures/gate.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace dagda {
namespace {

using namespace std::chrono_literals;
using contract::RetentionClass;
using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;

constexpr auto call_deadline = std::chrono::milliseconds(10000);
const std::string space_name = "test/own-state";

// One node, a tree space opened with the option, and a stepped wall clock.
struct Bed {
  test::TestPorts ports;
  dannan::test::SteppedWall wall{ports.wall().unix_ms()};
  // The passes' own time, for the cases that give it to their nodes.
  dannan::test::SteppedTime steady;
  Cluster cluster;
  // Both clocks, as on a running node.
  void advance(std::chrono::milliseconds by) {
    wall.advance(by);
    steady.advance(by);
  }
  ClusterNodeOptions options(size_t copies = 1) {
    ClusterNodeOptions out;
    out.wall = &wall;
    out.network_wall = &wall;
    out.garbage_grace = 1min;
    out.maintenance.collector.retry_window = 0ms;
    out.store.replication = copies;
    out.store.write_copies = copies;
    return out;
  }
};

heads::SpaceId open_space(ClusterNode& node, heads::SpaceSpec spec = test::founded_spec(space_name)) {
  spec.values_say_references = true;
  const auto opened = node.api().heads().open(std::move(spec), call_deadline);
  EXPECT_TRUE(opened.opened) << opened.why;
  EXPECT_TRUE(node.api().heads().read(opened.space, HeadRead::converged, call_deadline).finished);
  return opened.space;
}

heads::Dot edit(ClusterNode& node, const heads::SpaceId& space, std::function<void(test::NeutralEditing&)> change) {
  const auto evidence = node.api().heads().mutate_delta(space, test::neutral_mutation(std::move(change)), call_deadline);
  EXPECT_TRUE(evidence.finished) << evidence.why;
  return evidence.outcome && evidence.outcome->dot ? *evidence.outcome->dot : heads::Dot{};
}

heads::Dot declare(ClusterNode& node, const heads::SpaceId& space) {
  return edit(node, space, [](test::NeutralEditing& editing) { editing.set_note(test::declared_note, "yes"); });
}

test::NeutralRef ref_to(const store::ObjectId& id, bool control = false) {
  test::NeutralRef ref;
  ref.span = 1;
  ref.id = id;
  ref.control = control;
  return ref;
}

heads::Dot put(ClusterNode& node, const heads::SpaceId& space, const std::string& key, std::vector<test::NeutralRef> refs) {
  return edit(node, space, [&](test::NeutralEditing& editing) {
    auto item = test::make_group(1);
    item.refs = refs;
    editing.delta.upsert_keys[key] = item;
  });
}

store::ObjectId data_object(ClusterNode& node, uint64_t n) {
  const auto bytes = test::numbered(n);
  const auto id = store::object_id(bytes);
  EXPECT_TRUE(node.data().put(id, bytes));
  return id;
}
store::ObjectId control_object(ClusterNode& node, uint64_t n) {
  const auto bytes = test::numbered(n);
  const auto id = store::object_id(bytes);
  EXPECT_TRUE(node.control().put(id, bytes));
  return id;
}

std::vector<store::ObjectId> tree_nodes(ClusterNode& node, const heads::SpaceId& id) {
  std::vector<store::ObjectId> out;
  auto* space = node.dagda_node().spaces()->find(id);
  const auto view = space ? space->current() : std::nullopt;
  if (!view) {
    ADD_FAILURE() << "no view";
    return out;
  }
  space->spec().tree->collect_nodes(*space->fields(*view).root, *space->reader(), out);
  return out;
}

std::string status_text(ClusterNode& node, const std::string& name) {
  node.dagda_node().publish_status();
  const auto snapshot = node.context().status().snapshot();
  const auto found = snapshot.values.find(name);
  if (found == snapshot.values.end()) {
    ADD_FAILURE() << name << " not published";
    return {};
  }
  return std::get<std::string>(found->second);
}

// The passes that build the inventory and first see what is unreferenced.
void sweep(ClusterNode& node, int passes = 2) {
  for (int pass = 0; pass < passes; ++pass) {
    const auto report = node.run_maintenance_once();
    ASSERT_TRUE(report.gc) << report.gc_skipped;
  }
}
// Past every wait, collecting on the way.
void collect(ClusterNode& node, dannan::test::SteppedWall& wall) {
  sweep(node);
  for (int step = 0; step < 4; ++step) {
    wall.advance(24h * 11);
    sweep(node);
  }
}

// The same by the collector alone, for a test that stops a commit half way: a whole pass truncates the
// spaces' histories too, which waits for that commit.
void collect_beside_a_commit(ClusterNode& node, dannan::test::SteppedWall& wall) {
  ledger::PassDue due;
  due.garbage_due = true;
  due.gc_due = true;
  for (int step = 0; step < 5; ++step) {
    if (step) wall.advance(24h * 11);
    for (int pass = 0; pass < 2; ++pass) (void)node.dagda_node().collector()->pass(due);
  }
}

// Forced test 2: what a value stops naming is kept through the grace and goes after it, the tree's
// own replaced nodes with it. What is still named, and what a commit in flight claims, stays.
TEST(NodeDeclaredSpaces, WhatAValueStopsNamingGoesAfterTheGrace) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  const auto dropped = data_object(a, 40);
  const auto kept = data_object(a, 41);
  const auto flying = data_object(a, 42);
  ASSERT_TRUE(put(a, space, "dropped", {ref_to(dropped)}));
  ASSERT_TRUE(put(a, space, "kept", {ref_to(kept)}));
  const auto old_nodes = tree_nodes(a, space);
  ASSERT_TRUE(put(a, space, "dropped", {}));
  const auto nodes = tree_nodes(a, space);

  auto* opened = a.dagda_node().spaces()->find(space);
  const auto in_flight = opened->replica().reserve_mutation_dot(a.id(), opened->fields(*opened->current()).clock);
  a.claims().retain(RetentionClass::data, flying, {in_flight.author, in_flight.sequence});

  sweep(a);
  EXPECT_FALSE(a.claims().retained(RetentionClass::data, dropped));
  EXPECT_TRUE(a.data().has(dropped)) << "freed before the grace";
  collect(a, bed.wall);
  EXPECT_FALSE(a.data().has(dropped));
  EXPECT_TRUE(a.data().has(kept));
  EXPECT_TRUE(a.data().has(flying)) << "a commit in flight claims it";
  size_t gone = 0;
  for (const auto& node : old_nodes) gone += a.control().has(node) ? 0 : 1;
  EXPECT_GT(gone, 0u) << "the tree's replaced nodes were never collected";
  for (const auto& node : nodes) EXPECT_TRUE(a.control().has(node));
  a.stop();
}

// Forced test 1, for a space opened with the option whose head does not record it: the option alone
// frees nothing. What it claimed before goes once the head records it.
TEST(NodeDeclaredSpaces, TheOptionAloneFreesNothingAndTheHeadsWordDoes) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  const auto dropped = data_object(a, 43);
  ASSERT_TRUE(put(a, space, "k", {ref_to(dropped)}));
  ASSERT_TRUE(put(a, space, "k", {}));
  collect(a, bed.wall);
  EXPECT_TRUE(a.data().has(dropped)) << "released by a space that has not said its values say all";
  EXPECT_TRUE(a.claims().retained(RetentionClass::data, dropped));
  ASSERT_TRUE(declare(a, space));
  collect(a, bed.wall);
  EXPECT_FALSE(a.data().has(dropped));
  a.stop();
}

// Forced test 4: two heads stand, and what only one of them names stays.
TEST(NodeDeclaredSpaces, WhatEitherOfTwoStandingHeadsNamesStays) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  const auto mine = data_object(a, 44);
  const auto theirs = data_object(a, 45);
  ASSERT_TRUE(put(a, space, "theirs", {ref_to(theirs)}));
  auto* opened = a.dagda_node().spaces()->find(space);
  const auto shared = opened->replica().committed();
  // One commit, so that both heads stand at the same generation.
  ASSERT_TRUE(edit(a, space, [&](test::NeutralEditing& editing) {
    auto item = test::make_group(1);
    editing.delta.upsert_keys["theirs"] = item;
    item.refs = {ref_to(mine)};
    editing.delta.upsert_keys["mine"] = item;
  }));

  // A sibling made elsewhere over the head both had, which still names what this side let go.
  auto head = test::neutral_head_from(shared.payload);
  head.clock[test::author(9)] = 1;
  const auto sibling = test::record_of(shared.generation + 1, shared.hash, head);
  ASSERT_TRUE(opened->replica().store_commit(sibling));
  ASSERT_TRUE(opened->accept(heads::Acceptance{sibling.generation, sibling.hash, 1, {a.id()}}));
  ASSERT_EQ(opened->usable_heads().size(), 2u) << "one head, so nothing is tested";
  collect(a, bed.wall);
  EXPECT_TRUE(a.data().has(mine));
  EXPECT_TRUE(a.data().has(theirs)) << "deleted under a standing head that names it";
  a.stop();
}

// A head made elsewhere over the one `space` has, listing `author` at `sequence`, stands beside the next commit here.
void stand_beside(ClusterNode& node, const heads::SpaceId& space, const heads::Record& over, const dannan::identity::NodeId& author, uint64_t sequence) {
  auto* opened = node.dagda_node().spaces()->find(space);
  auto head = test::neutral_head_from(over.payload);
  head.clock[author] = sequence;
  const auto sibling = test::record_of(over.generation + 1, over.hash, head);
  ASSERT_TRUE(opened->replica().store_commit(sibling));
  ASSERT_TRUE(opened->accept(heads::Acceptance{sibling.generation, sibling.hash, 1, {node.id()}}));
  ASSERT_EQ(opened->usable_heads().size(), 2u) << "one head, so nothing is tested";
}

contract::Coverage covered_on(ClusterNode& node) {
  EXPECT_NO_FATAL_FAILURE(sweep(node));
  const auto release = node.dagda_node().ledger().release();
  EXPECT_TRUE(release) << "no listing was published";
  return release ? release->spaces() : contract::Coverage{};
}

// Of two standing heads the listing covers each author at the higher of what they list: the lower is in the history of
// the head that is past it.
TEST(NodeDeclaredSpaces, AListingCoversEachAuthorAtTheHighestAnyHeadLists) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  const auto shared = a.dagda_node().spaces()->find(space)->replica().committed();
  const auto last = put(a, space, "k", {});
  ASSERT_TRUE(last);
  ASSERT_NO_FATAL_FAILURE(stand_beside(a, space, shared, test::author(9), 3));
  const auto covered = covered_on(a);
  ASSERT_TRUE(covered.contains(space));
  EXPECT_TRUE(covered.at(space).says);
  EXPECT_EQ(covered.at(space).commits.at(last.author), last.sequence) << "covered no further than the head that is behind";
  EXPECT_EQ(covered.at(space).commits.at(test::author(9)), 3u);
  a.stop();
}

// An author that two spaces list is given by each as its own, so that neither is taken for the only one.
TEST(NodeDeclaredSpaces, AnAuthorTwoSpacesListIsGivenAsItsOwnByEach) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto one = open_space(a);
  const auto two = open_space(a, test::founded_spec("test/another"));
  ASSERT_NE(one, two);
  ASSERT_TRUE(declare(a, one));
  ASSERT_TRUE(declare(a, two));
  const auto by_one = put(a, one, "k", {});
  ASSERT_TRUE(by_one);
  const auto before = covered_on(a);
  ASSERT_TRUE(before.contains(one) && before.contains(two));
  ASSERT_TRUE(before.at(one).own.contains(by_one.author));
  ASSERT_FALSE(before.at(two).own.contains(by_one.author));
  const auto shared = a.dagda_node().spaces()->find(two)->replica().committed();
  ASSERT_TRUE(put(a, two, "k", {}));
  ASSERT_NO_FATAL_FAILURE(stand_beside(a, two, shared, by_one.author, 1));
  const auto after = covered_on(a);
  ASSERT_TRUE(after.contains(one) && after.contains(two));
  EXPECT_TRUE(after.at(one).own.contains(by_one.author));
  EXPECT_TRUE(after.at(two).own.contains(by_one.author)) << "a claim that names no space would be taken for the first space's";
  a.stop();
}

// Forced test 5: a CONTROL object a value names, in its leaf or in a child record, outlives the
// grace while it is named and goes once it is not.
void a_named_control_object(size_t others) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  const auto index = control_object(a, 46);
  std::vector<test::NeutralRef> refs{ref_to(index, true)};
  for (size_t n = 0; n < others; ++n) {
    test::NeutralRef gap;
    gap.start = n + 1;
    gap.gap = true;
    gap.id = test::fake_object(n);
    refs.push_back(gap);
  }
  ASSERT_TRUE(put(a, space, "k", refs));
  collect(a, bed.wall);
  EXPECT_TRUE(a.control().has(index)) << "deleted under the value that names it";
  EXPECT_TRUE(a.claims().retained(RetentionClass::control, index));
  ASSERT_TRUE(put(a, space, "k", {}));
  collect(a, bed.wall);
  EXPECT_FALSE(a.control().has(index));
  a.stop();
}
TEST(NodeDeclaredSpaces, AControlObjectNamedInTheLeafStaysWhileNamed) { a_named_control_object(0); }
TEST(NodeDeclaredSpaces, AControlObjectNamedInAChildRecordStaysWhileNamed) { a_named_control_object(600); }

// What repair lists as missing now. For a node whose repair is on a clock the case steps, so that a list has no rest.
store::ControlMissing control_missing(ClusterNode& node) {
  EXPECT_TRUE(test::wait_until([&] {
    const auto view = node.control().held_view();
    return view.identity.complete && view.trie;
  }));
  node.repair().list_control({});
  return node.repair().control_missing();
}

// For a failure's message: what the inventory names of CONTROL that is not held, and whether each is claimed here.
std::string lacked(ClusterNode& node) {
  const auto inventory = node.ledger().inventory();
  const auto view = node.control().held_view();
  if (!inventory || !view.trie) return "no inventory or no view of what is held";
  std::string out = inventory->complete() ? "a complete inventory lacks" : "an incomplete inventory lacks";
  for (const auto& id : inventory->not_held(RetentionClass::control, view.trie->parts(), {}))
    out += " " + store::to_string(id) + (node.control().has(id) ? " (in the store)" : "") +
           (node.claims().retained(RetentionClass::control, id) ? " (claimed)" : "");
  return out;
}

// A node that lacks CONTROL objects a head names says so, whether or not the space has declared its values. Undeclared,
// the count is never called complete, for a value may name what the codec does not report; and the collector is
// told nothing of the space, so nothing is freed on what repair read. Declared, the count is complete.
TEST(NodeDeclaredSpaces, WhatAnUndeclaredHeadNamesIsCountedMissingAndTheCollectorIsToldNothing) {
  Bed bed;
  auto options = bed.options();
  options.repair.time = &bed.steady;
  auto& a = bed.cluster.add("a", options);
  a.start();
  const auto space = open_space(a);
  const auto valued = control_object(a, 110);
  const auto beside = control_object(a, 111);
  ASSERT_TRUE(put(a, space, "k", {ref_to(valued, true)}));
  ASSERT_TRUE(edit(a, space, [&](test::NeutralEditing& editing) { editing.set_note(test::names_control + store::to_string(beside), "yes"); }));
  ASSERT_TRUE(a.dagda_node().spaces()->exchange(space)->wait_replicated(call_deadline));
  EXPECT_EQ(control_missing(a).objects, 0u);
  ASSERT_TRUE(a.control().remove(valued));
  ASSERT_TRUE(a.control().remove(beside));

  sweep(a);
  const auto inventory = a.ledger().inventory();
  EXPECT_EQ(control_missing(a).objects, 2u);
  EXPECT_EQ(control_missing(a).basis, store::ControlBasis::incomplete);
  EXPECT_EQ(a.ledger().inventory(), inventory) << "repair published an inventory";
  if (inventory) {
    EXPECT_EQ(inventory->size(RetentionClass::control), 0u) << "the collector was told of a space that has not declared";
  }

  ASSERT_EQ(control_object(a, 110), valued);
  ASSERT_EQ(control_object(a, 111), beside);
  EXPECT_EQ(control_missing(a).objects, 0u);
  EXPECT_EQ(control_missing(a).basis, store::ControlBasis::incomplete);
  ASSERT_TRUE(declare(a, space));
  const auto nodes = tree_nodes(a, space);
  sweep(a);
  EXPECT_EQ(control_missing(a).objects, 0u) << lacked(a) << "\n  the value's " << store::to_string(valued) << "\n  beside the tree " << store::to_string(beside)
                                            << "\n  the tree's root " << (nodes.empty() ? "none" : store::to_string(nodes.front()));
  EXPECT_EQ(control_missing(a).basis, store::ControlBasis::complete);
  a.stop();
}

// A tree node that is not here does not hide the rest of the tree: it is named, and so is all that can be read beside
// it. What is under it is named once it has come, with no commit made meanwhile.
TEST(NodeDeclaredSpaces, AMissingTreeNodeOfAnUndeclaredHeadHidesOnlyWhatIsUnderIt) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  const auto under = control_object(a, 112);
  const auto beside = control_object(a, 113);
  std::vector<test::NeutralRef> refs{ref_to(under, true)};
  for (size_t n = 0; n < 600; ++n) {
    test::NeutralRef gap;
    gap.start = n + 1;
    gap.gap = true;
    gap.id = test::fake_object(n);
    refs.push_back(gap);
  }
  ASSERT_TRUE(put(a, space, "k", refs));
  ASSERT_TRUE(put(a, space, "m", {ref_to(beside, true)}));
  ASSERT_TRUE(a.dagda_node().spaces()->exchange(space)->wait_replicated(call_deadline));

  auto& node = a.dagda_node();
  const auto* opened = node.spaces()->find(space);
  const auto view = opened->current();
  ASSERT_TRUE(view);
  const auto root = *opened->fields(*view).root;
  std::vector<std::pair<store::ObjectId, store::Bytes>> gone;
  for (const auto& id : tree_nodes(a, space)) {
    if (id == root) continue;
    auto bytes = a.control().get(id);
    ASSERT_TRUE(bytes);
    gone.emplace_back(id, std::move(*bytes));
  }
  ASSERT_FALSE(gone.empty()) << "the value's list has no node of its own, so nothing is tested";
  for (const auto& [id, bytes] : gone) ASSERT_TRUE(a.control().remove(id));

  heads::HeadsControl undeclared(node.register_spaces(), node.spaces(), a.control());
  const auto names = [](const contract::NamedControl& named, const store::ObjectId& id) {
    return std::binary_search(named.objects.begin(), named.objects.end(), id);
  };
  const auto part = undeclared.named(false, {});
  EXPECT_EQ(part->spaces, 1u);
  EXPECT_TRUE(names(*part, root));
  EXPECT_TRUE(names(*part, beside)) << "hidden by a node missing elsewhere in the tree";
  EXPECT_TRUE(std::any_of(gone.begin(), gone.end(), [&](const auto& node_gone) { return names(*part, node_gone.first); })) << "the missing node is not named";
  EXPECT_FALSE(names(*part, under)) << "read with its node gone, so nothing is tested";

  for (const auto& [id, bytes] : gone) ASSERT_TRUE(a.control().put(id, bytes));
  const auto whole = undeclared.named(false, {});
  EXPECT_TRUE(names(*whole, under)) << "not looked at again once its node came";
  for (const auto& [id, bytes] : gone) EXPECT_TRUE(names(*whole, id));
  EXPECT_EQ(undeclared.named(false, {}), whole) << "the same heads, read whole, are answered with the same handle";
  a.stop();
}

// Two values with lists of their own, and each tree node under the root away in turn: whichever the walk comes to first, the
// list that is whole is read, and what it names is named.
TEST(NodeDeclaredSpaces, AMissingTreeNodeDoesNotStopTheReadOfTheRestOfTheTree) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  const std::vector<store::ObjectId> valued{control_object(a, 114), control_object(a, 115)};
  for (size_t value = 0; value < valued.size(); ++value) {
    std::vector<test::NeutralRef> refs{ref_to(valued[value], true)};
    for (size_t n = 0; n < 600; ++n) {
      test::NeutralRef gap;
      gap.start = n + 1;
      gap.gap = true;
      gap.id = test::fake_object(1000 * (value + 1) + n);
      refs.push_back(gap);
    }
    ASSERT_TRUE(put(a, space, value ? "m" : "k", refs));
  }
  ASSERT_TRUE(a.dagda_node().spaces()->exchange(space)->wait_replicated(call_deadline));

  auto& node = a.dagda_node();
  const auto* opened = node.spaces()->find(space);
  const auto view = opened->current();
  ASSERT_TRUE(view);
  const auto root = *opened->fields(*view).root;
  std::set<store::ObjectId> hidden;
  size_t away = 0;
  for (const auto& id : tree_nodes(a, space)) {
    if (id == root) continue;
    const auto bytes = a.control().get(id);
    ASSERT_TRUE(bytes);
    ASSERT_TRUE(a.control().remove(id));
    ++away;
    // One made afresh: another keeps what it read of the same heads.
    heads::HeadsControl undeclared(node.register_spaces(), node.spaces(), a.control());
    const auto named = undeclared.named(false, {});
    std::vector<store::ObjectId> lost;
    for (const auto& object : valued)
      if (!std::binary_search(named->objects.begin(), named->objects.end(), object)) lost.push_back(object);
    EXPECT_LE(lost.size(), 1u) << "with " << store::to_string(id) << " away neither list was read";
    hidden.insert(lost.begin(), lost.end());
    ASSERT_TRUE(a.control().put(id, *bytes));
  }
  EXPECT_GE(away, 2u) << "the lists have no nodes of their own, so nothing is tested";
  EXPECT_EQ(hidden.size(), valued.size()) << "a list's own node away did not hide what it names, so nothing is tested";
  a.stop();
}

// A head may name objects beside its tree, of either kind. They live as what a value names does: kept
// while the head names them, gone once it does not.
TEST(NodeDeclaredSpaces, WhatTheHeadNamesBesideItsTreeStaysWhileItDoes) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  const auto data = data_object(a, 53);
  const auto control = control_object(a, 54);
  const auto data_note = test::names_data + store::to_string(data);
  const auto control_note = test::names_control + store::to_string(control);
  ASSERT_TRUE(edit(a, space, [&](test::NeutralEditing& editing) {
    editing.set_note(data_note, "yes");
    editing.set_note(control_note, "yes");
  }));
  collect(a, bed.wall);
  EXPECT_TRUE(a.data().has(data)) << "deleted under the head that names it";
  EXPECT_TRUE(a.control().has(control)) << "deleted under the head that names it";
  ASSERT_TRUE(edit(a, space, [&](test::NeutralEditing& editing) {
    editing.erase_note(data_note);
    editing.erase_note(control_note);
  }));
  collect(a, bed.wall);
  EXPECT_FALSE(a.data().has(data));
  EXPECT_FALSE(a.control().has(control));
  a.stop();
}

// Forced test 6: a merge brings a value that cannot say all it references from a side that had not
// heard of the declaration. While it stands nothing the space claims goes, and Status names its key;
// written again, what nothing names goes.
TEST(NodeDeclaredSpaces, NothingGoesWhileAMergedValueCannotSayAll) {
  Bed bed;
  auto options = bed.options();
  options.exchange.write_copies = 1;
  options.exchange.view_ttl = 0ms;
  auto& a = bed.cluster.add("a", std::move(options));
  a.start();
  const auto space = open_space(a, test::reconciling_spec(space_name));
  auto* opened = a.dagda_node().spaces()->find(space);
  // Stamped, as a merge reads who wrote what.
  const auto write = [&](const std::string& key, std::vector<test::NeutralRef> refs) {
    const auto change = test::stamped_mutation([key, refs = std::move(refs)](test::NeutralEditing& editing) {
      auto item = test::make_group(1);
      item.refs = refs;
      editing.delta.upsert_keys[key] = item;
    });
    const auto evidence = a.api().heads().mutate_delta(space, change, call_deadline);
    EXPECT_TRUE(evidence.finished) << evidence.why;
  };
  const auto dropped = data_object(a, 51);
  const auto index = control_object(a, 52);
  auto second = ref_to(index, true);
  second.start = 1;
  write("k", {ref_to(dropped), second});
  write("k", {});
  const auto before = opened->replica().committed();
  ASSERT_TRUE(declare(a, space));

  auto unsaid = test::make_group(2);
  unsaid.refs.clear();
  unsaid.weight |= test::unsaid_bit;
  auto nodes = heads::ControlTreeNodeStore::for_commit(a.control(), a.store());
  const auto branch =
      test::neutral_branch(before, test::neutral_head_from(before.payload), heads::Dot{dannan::identity::NodeId::random(), 1}, {{"m", unsaid}}, {}, nodes);
  ASSERT_TRUE(opened->replica().store_commit(branch.record));
  ASSERT_TRUE(opened->accept(heads::Acceptance{branch.record.generation, branch.record.hash, 1, {a.id()}}));
  ASSERT_EQ(opened->usable_heads().size(), 2u) << "no merge to make, so nothing is tested";
  ASSERT_TRUE(a.api().heads().read(space, HeadRead::converged, call_deadline).finished);
  ASSERT_EQ(opened->usable_heads().size(), 1u) << "not merged: two heads hold everything of themselves";
  ASSERT_TRUE(opened->fields(*opened->current()).values_say_references);

  collect(a, bed.wall);
  EXPECT_TRUE(a.claims().retained(RetentionClass::data, dropped));
  EXPECT_TRUE(a.data().has(dropped)) << "collected while a value may name it unsaid";
  EXPECT_TRUE(a.control().has(index)) << "collected while a value may name it unsaid";
  EXPECT_EQ(status_text(a, "dagda.gc.values_unsaid"), space_name + ":m");

  write("m", {});
  collect(a, bed.wall);
  EXPECT_FALSE(a.data().has(dropped));
  EXPECT_FALSE(a.control().has(index));
  EXPECT_EQ(status_text(a, "dagda.gc.values_unsaid"), "");
  a.stop();
}

// With no owner, nothing says a CONTROL object no claim was ever released for is not an owner's yet to
// come: a host's own put, and what an undeclared space claims, stay whatever a declared space frees.
TEST(NodeDeclaredSpaces, ControlNoClaimWasReleasedForStays) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  const auto undeclared = a.api().heads().open(test::founded_spec("test/undeclared"), call_deadline);
  ASSERT_TRUE(undeclared.opened) << undeclared.why;
  ASSERT_TRUE(a.api().heads().read(undeclared.space, HeadRead::converged, call_deadline).finished);
  ASSERT_TRUE(put(a, undeclared.space, "k", {}));
  const auto replaced = tree_nodes(a, undeclared.space);
  ASSERT_FALSE(replaced.empty());
  ASSERT_TRUE(put(a, undeclared.space, "l", {}));
  const auto own = control_object(a, 49);
  const auto dropped = control_object(a, 50);
  ASSERT_TRUE(put(a, space, "k", {ref_to(dropped, true)}));
  ASSERT_TRUE(put(a, space, "k", {}));
  collect(a, bed.wall);
  EXPECT_FALSE(a.control().has(dropped)) << "nothing was collected, so nothing is tested";
  EXPECT_TRUE(a.control().has(own)) << "a host's own object, never claimed";
  for (const auto& node : replaced) EXPECT_TRUE(a.control().has(node)) << "an undeclared space's";
  a.stop();
}

// Forced test 7, the node's sweeps: what a running operation holds stays though its last value was
// replaced and every wait has run out, both kinds; let go, it goes.
TEST(NodeDeclaredSpaces, WhatARunningOperationHoldsStaysUntilItEnds) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  const auto data = data_object(a, 55);
  const auto control = control_object(a, 56);
  auto second = ref_to(control, true);
  second.start = 1;
  ASSERT_TRUE(put(a, space, "k", {ref_to(data), second}));
  ASSERT_TRUE(put(a, space, "k", {}));
  std::optional<ledger::Hold> hold(std::in_place, a.dagda_node().holds());
  EXPECT_TRUE(hold->add(std::vector<store::ObjectId>{data, control}).empty());
  collect(a, bed.wall);
  EXPECT_TRUE(a.data().has(data)) << "deleted under the operation that holds it";
  EXPECT_TRUE(a.control().has(control)) << "deleted under the operation that holds it";
  hold.reset();
  collect(a, bed.wall);
  EXPECT_FALSE(a.data().has(data));
  EXPECT_FALSE(a.control().has(control));
  a.stop();
}

// Forced test 7, on the reader's own node: what the head a reader holds names stays, both kinds and its
// tree, though the head was replaced; what no head named by then goes meanwhile; and all of it goes once
// the hold ends, with nothing else moving in the space.
TEST(NodeDeclaredSpaces, WhatAHeldHeadNamesStaysThoughItWasReplaced) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  const auto before = data_object(a, 57);
  const auto data = data_object(a, 58);
  const auto control = control_object(a, 59);
  auto second = ref_to(control, true);
  second.start = 1;
  ASSERT_TRUE(put(a, space, "before", {ref_to(before)}));
  ASSERT_TRUE(put(a, space, "before", {}));
  ASSERT_TRUE(put(a, space, "k", {ref_to(data), second}));
  const auto old_nodes = tree_nodes(a, space);
  auto* opened = a.dagda_node().spaces()->find(space);
  auto hold = opened->hold(opened->converged());
  ASSERT_TRUE(hold);
  ASSERT_TRUE(put(a, space, "k", {}));
  collect(a, bed.wall);
  EXPECT_TRUE(a.data().has(data));
  EXPECT_TRUE(a.control().has(control));
  for (const auto& id : old_nodes) EXPECT_TRUE(a.control().has(id)) << "a node of the held head's tree";
  EXPECT_FALSE(a.data().has(before)) << "a reader's hold stopped the rest of the space's collection";
  hold.reset();
  collect(a, bed.wall);
  EXPECT_FALSE(a.data().has(data));
  EXPECT_FALSE(a.control().has(control));
  a.stop();
}

// A head already replaced is not held: what it named may be going, so the reader reads again.
TEST(NodeDeclaredSpaces, AReplacedHeadIsNotHeld) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  auto* opened = a.dagda_node().spaces()->find(space);
  const auto old = opened->converged();
  ASSERT_TRUE(put(a, space, "k", {}));
  EXPECT_FALSE(opened->hold(old));
  EXPECT_TRUE(opened->hold(opened->converged()));
  a.stop();
}

// A put with no hold is kept by the grace alone. Gone before its commit, the commit is refused, saying which object
// is missing, and nothing is published; put again, the same commit stands. No head ever names what no node holds.
void a_commit_over_a_missing_object_is_refused(bool control) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  const auto put_it = [&] { return control ? control_object(a, 101) : data_object(a, 101); };
  const auto id = put_it();
  ASSERT_TRUE(control ? a.control().remove(id) : a.data().remove(id));
  ASSERT_FALSE(control ? a.control().has(id) : a.data().has(id));
  const auto& replica = a.dagda_node().spaces()->find(space)->replica();
  const auto before = replica.committed_identity();
  const auto commit = [&] {
    return a.api().heads().mutate_delta(space, test::neutral_mutation([&](test::NeutralEditing& editing) {
                                          auto item = test::make_group(1);
                                          item.refs = {ref_to(id, control)};
                                          editing.delta.upsert_keys["k"] = item;
                                        }),
                                        call_deadline);
  };
  const auto refused = commit();
  EXPECT_FALSE(refused.finished) << "committed over an object no node holds";
  EXPECT_NE(refused.why.find(store::to_string(id)), std::string::npos) << "does not say which object: " << refused.why;
  EXPECT_EQ(replica.committed_identity(), before) << "a head that names it was published";
  ASSERT_EQ(put_it(), id);
  const auto stands = commit();
  EXPECT_TRUE(stands.finished) << stands.why;
  a.stop();
}
TEST(NodeDeclaredSpaces, ACommitOverAMissingDataObjectIsRefusedAndSaysWhich) { a_commit_over_a_missing_object_is_refused(false); }
TEST(NodeDeclaredSpaces, ACommitOverAMissingControlObjectIsRefusedAndSaysWhich) { a_commit_over_a_missing_object_is_refused(true); }

// Only what a commit brings is asked for. An object the parent already named may be held by a member that is away, so
// a commit that names it still is made, and never fails for it.
void a_commit_that_still_names_what_is_away_is_made(bool control) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  const auto away = control ? control_object(a, 102) : data_object(a, 102);
  ASSERT_TRUE(put(a, space, "k", {ref_to(away, control)}));
  // The commit's repeat puts CONTROL here again; it is done before the copy goes.
  ASSERT_TRUE(a.dagda_node().spaces()->exchange(space)->wait_replicated(call_deadline));
  ASSERT_TRUE(control ? a.control().remove(away) : a.data().remove(away));
  const auto brought = control ? control_object(a, 103) : data_object(a, 103);
  auto second = ref_to(brought, control);
  second.start = 1;
  EXPECT_TRUE(put(a, space, "k", {ref_to(away, control), second})) << "refused for an object the parent already named";
  EXPECT_FALSE(control ? a.control().has(away) : a.data().has(away)) << "held here after all, so nothing is tested";
  a.stop();
}
TEST(NodeDeclaredSpaces, ACommitThatStillNamesDataWhoseHolderIsAwayIsMade) { a_commit_that_still_names_what_is_away_is_made(false); }
TEST(NodeDeclaredSpaces, ACommitThatStillNamesControlWhoseHolderIsAwayIsMade) { a_commit_that_still_names_what_is_away_is_made(true); }

// Forced test 11e: what a merge brings that no commit here put. While the merge is made, a peer's own merge of
// the same two heads arrives with a change that lets the object go, and every wait runs out. The merge is published
// all the same, beside the peer's, and what it names is here until a later merge drops it.
//
// Whichever of the two heads is the merge's primary, the lower hash: with the peer's the merge changes nothing the
// object is named by, and what the peer's head brought is claimed here all the same.
// Nor may it matter that this node had let the object go before: only then may a node with no owner sweep it, so only
// then does nothing but the merge's hold on its two heads keep it through the sweeps.
void what_a_merge_brings_stays(bool ours_is_primary, bool let_go_here_before = false) {
  Bed bed;
  auto options = bed.options();
  options.exchange.write_copies = 1;
  options.exchange.view_ttl = 0ms;
  auto& a = bed.cluster.add("a", std::move(options));
  a.start();
  const auto merge = std::make_shared<test::NeutralMerge>();
  const auto space = open_space(a, test::reconciling_spec(space_name, merge));
  auto* opened = a.dagda_node().spaces()->find(space);
  ASSERT_TRUE(declare(a, space));
  const auto write = [&](const std::string& key, std::vector<test::NeutralRef> refs = {}) {
    const auto change = test::stamped_mutation([key, refs](test::NeutralEditing& editing) {
      auto item = test::make_group(1);
      item.refs = refs;
      editing.delta.upsert_keys[key] = item;
    });
    const auto evidence = a.api().heads().mutate_delta(space, change, call_deadline);
    EXPECT_TRUE(evidence.finished) << evidence.why;
  };
  const auto accept = [&](const heads::Record& record) {
    EXPECT_TRUE(opened->replica().store_commit(record));
    EXPECT_TRUE(opened->accept(heads::Acceptance{record.generation, record.hash, 1, {a.id()}}));
  };
  const auto brought = data_object(a, 60);
  if (let_go_here_before) {
    write("before", {ref_to(brought)});
    ASSERT_TRUE(a.claims().retained(RetentionClass::data, brought));
    write("before");
    // Let go now, while nothing holds it: under the merge its hold would keep the claim itself. Within the grace,
    // so the object stays, and with it the record that it was claimed here: that goes when the object does.
    ASSERT_NO_FATAL_FAILURE(sweep(a));
    ASSERT_TRUE(a.data().has(brought));
    ASSERT_TRUE(a.claims().released(RetentionClass::data, brought)) << "not this node's to sweep, so nothing is tested";
  }
  const auto base = opened->replica().committed();
  write("mine");
  const auto mine = opened->replica().committed();

  // The peer's head, the only one to name the object, which nothing on this node claims.
  auto nodes = heads::ControlTreeNodeStore::for_commit(a.control(), a.store());
  auto named = test::make_group(2);
  named.refs = {ref_to(brought)};
  auto peer = dannan::identity::NodeId::random();
  const auto of_the_peer = [&] { return test::neutral_branch(base, test::neutral_head_from(base.payload), heads::Dot{peer, 1}, {{"k", named}}, {}, nodes); };
  auto theirs = of_the_peer();
  for (int n = 0; n < 200 && (mine.hash < theirs.record.hash) != ours_is_primary; ++n) {
    peer = dannan::identity::NodeId::random();
    theirs = of_the_peer();
  }
  ASSERT_EQ(mine.hash < theirs.record.hash, ours_is_primary);
  accept(theirs.record);
  ASSERT_EQ(opened->usable_heads().size(), 2u) << "no merge to make, so nothing is tested";

  int merges = 0;
  std::optional<bool> here_once_published;
  bool claimed_once_published = false;
  merge->before = [&] {
    if (++merges == 2) {
      here_once_published = a.data().has(brought);
      claimed_once_published = a.claims().retained(RetentionClass::data, brought);
    }
    if (merges != 1) return;
    auto let_go = test::make_group(2);
    let_go.refs.clear();
    auto later = test::neutral_branch(mine, test::neutral_head_from(mine.payload), heads::Dot{peer, 2}, {{"k", let_go}}, {}, nodes);
    later.head.merge_parents = {theirs.record.hash};
    accept(test::record_after(mine, test::neutral_payload(later.head)));
    // One head, so that the sweep has no merge of its own to wait for.
    EXPECT_EQ(opened->usable_heads().size(), 1u);
    collect(a, bed.wall);
    if (let_go_here_before) {
      EXPECT_TRUE(a.claims().released(RetentionClass::data, brought)) << "not this node's to sweep, so nothing is tested";
    }
    EXPECT_TRUE(a.data().has(brought)) << "swept while the merge that brings it is made";
  };
  ASSERT_TRUE(a.api().heads().read(space, HeadRead::converged, call_deadline).finished);
  EXPECT_EQ(merges, 2) << "the merge in hand was not published beside the peer's";
  EXPECT_TRUE(here_once_published.value_or(false)) << "collected under the merge that brings it";
  EXPECT_TRUE(claimed_once_published) << "named by a head that stands here, held here, and not claimed";
  ASSERT_EQ(opened->usable_heads().size(), 1u);

  // Nothing is held past the merge: a commit covers its claim, and the object goes.
  write("after");
  collect(a, bed.wall);
  EXPECT_FALSE(a.data().has(brought)) << "claimed here once: " << a.claims().released(RetentionClass::data, brought)
                                      << ", claims standing: " << a.claims().claims(RetentionClass::data, brought).adds.size()
                                      << ", heads: " << opened->usable_heads().size();
  a.stop();
}
TEST(NodeDeclaredSpaces, WhatAMergeBringsStaysThoughItsHeadIsReplacedMeanwhile) { what_a_merge_brings_stays(true); }
TEST(NodeDeclaredSpaces, WhatAMergeBringsStaysWithThePeersHeadThePrimary) { what_a_merge_brings_stays(false); }
TEST(NodeDeclaredSpaces, WhatAMergeBringsBackStaysThoughThisNodeHadLetItGo) { what_a_merge_brings_stays(true, true); }

// A DATA and a CONTROL object a value named and names no longer, put again since.
struct PutAgain {
  store::ObjectId data{};
  store::ObjectId control{};
  std::vector<store::ObjectId> ids() const { return {data, control}; }
  std::vector<test::NeutralRef> refs() const { return {ref_to(data), ref_to(control, true)}; }
  bool here(ClusterNode& node) const { return node.data().has(data) && node.control().has(control); }
  bool gone(ClusterNode& node) const { return !node.data().has(data) && !node.control().has(control); }
};

PutAgain put_again(ClusterNode& node, const heads::SpaceId& space, const std::string& key, uint64_t n) {
  PutAgain out{data_object(node, n), control_object(node, n + 1)};
  EXPECT_TRUE(put(node, space, key, out.refs()));
  EXPECT_TRUE(put(node, space, key, {}));
  EXPECT_EQ(data_object(node, n), out.data);
  EXPECT_EQ(control_object(node, n + 1), out.control);
  return out;
}

std::shared_ptr<heads::OperationHold> hold_on(ClusterNode& node, const heads::SpaceId& space) {
  const auto view = node.api().heads().current(space).view;
  if (!view) return nullptr;
  auto opened = node.api().heads().hold(space, *view);
  EXPECT_TRUE(opened.hold) << opened.why;
  return opened.hold;
}

// Forced test 8: a writer puts bytes stored already, whose value was replaced, and every wait passes
// before it commits. Under a hold they are there for the commit; the same without one are not.
TEST(NodeDeclaredSpaces, WhatAWriterHoldsIsThereForItsCommit) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  const auto held = put_again(a, space, "held", 70);
  const auto loose = put_again(a, space, "loose", 72);
  auto hold = hold_on(a, space);
  ASSERT_TRUE(hold);
  EXPECT_TRUE(hold->add(held.ids()).empty());
  collect(a, bed.wall);
  EXPECT_TRUE(held.here(a)) << "collected under a writer's hold";
  EXPECT_TRUE(loose.gone(a)) << "no wait passed, so nothing is tested";

  const auto change = test::neutral_mutation([&](test::NeutralEditing& editing) {
    auto item = test::make_group(1);
    item.refs = held.refs();
    editing.delta.upsert_keys["again"] = item;
  });
  EXPECT_TRUE(a.api().heads().mutate_delta(space, change, call_deadline, {}, heads::Space::default_retries, dannan::sched::WorkContext{}, hold).finished);
  hold.reset();
  collect(a, bed.wall);
  EXPECT_TRUE(held.here(a)) << "a value names both";
  ASSERT_TRUE(put(a, space, "again", {}));
  collect(a, bed.wall);
  EXPECT_TRUE(held.gone(a)) << "held after the operation ended";
  a.stop();
}

// Whether the node keeps `id` in a file of its own, and not in a pack.
bool in_a_file(const std::filesystem::path& backend, const store::ObjectId& id) {
  const auto tail = store::to_string(id).substr(8);
  for (const auto& entry : std::filesystem::recursive_directory_iterator(backend))
    if (entry.is_regular_file() && entry.path().filename().string().find(tail) != std::string::npos) return true;
  return false;
}

// Forced test 8, with no hold: bytes put again after their last value was replaced wait the whole grace
// from that put, in a file of their own or in a pack, and then go.
TEST(NodeDeclaredSpaces, WhatIsPutAgainWaitsTheWholeGraceFromThen) {
  for (const bool packed : {false, true}) {
    SCOPED_TRACE(packed ? "packed" : "loose");
    Bed bed;
    auto options = bed.options();
    options.garbage_grace = 10min;
    options.packed = packed;
    if (packed) options.pack_target_size = 64 * 1024;
    auto& a = bed.cluster.add("a", options);
    a.start();
    const auto space = open_space(a);
    ASSERT_TRUE(declare(a, space));
    const auto renewed = put_again(a, space, "renewed", 76);
    const auto left = put_again(a, space, "left", 78);
    ASSERT_EQ(in_a_file(a.backend(), renewed.data), !packed);
    sweep(a);
    bed.wall.advance(9min);
    EXPECT_EQ(data_object(a, 76), renewed.data);
    EXPECT_EQ(control_object(a, 77), renewed.control);
    sweep(a);

    bed.wall.advance(9min);
    sweep(a);
    EXPECT_TRUE(left.gone(a)) << "the grace never passed, so nothing is tested";
    EXPECT_TRUE(renewed.here(a)) << "collected inside the grace of its last put";
    bed.wall.advance(2min);
    sweep(a);
    EXPECT_TRUE(renewed.gone(a));
    a.stop();
  }
}

// The puts known closed beside the head `node` stands on.
heads::HeadClock closed_puts(ClusterNode& node, const heads::SpaceId& space) {
  const auto& replica = node.dagda_node().spaces()->find(space)->replica();
  return replica.closed_facts(replica.committed().hash).value_or(heads::HeadClock{});
}

heads::HeadIdentity head_now(ClusterNode& node, const heads::SpaceId& space) {
  const auto view = node.dagda_node().spaces()->find(space)->current();
  return view ? heads::HeadIdentity{view->generation, view->hash} : heads::HeadIdentity{};
}

// The head `node` has accepted, whether or not anything has read the space there since.
heads::HeadIdentity accepted_head(ClusterNode& node, const heads::SpaceId& space) {
  return node.dagda_node().spaces()->find(space)->replica().committed_identity();
}

// The change that has `key` name `refs`, committed with `hold` as the caller hands it over.
bool commit_under(ClusterNode& node, const heads::SpaceId& space, const std::string& key, std::vector<test::NeutralRef> refs,
                  std::shared_ptr<const heads::OperationHold> hold) {
  const auto change = test::neutral_mutation([&](test::NeutralEditing& editing) {
    auto item = test::make_group(1);
    item.refs = refs;
    editing.delta.upsert_keys[key] = item;
  });
  return node.api()
      .heads()
      .mutate_delta(space, change, call_deadline, {}, heads::Space::default_retries, dannan::sched::WorkContext{}, std::move(hold))
      .finished;
}

// A caller that moves its only share into the commit puts no more under it: the commit's own head says so.
TEST(NodeDeclaredSpaces, AHoldMovedIntoItsCommitClosesInThatCommitsHead) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  auto hold = hold_on(a, space);
  ASSERT_TRUE(hold);
  EXPECT_FALSE(hold->given());
  const auto number = hold->number();
  EXPECT_EQ(hold->number(), number) << "one hold, one number";
  ASSERT_TRUE(commit_under(a, space, "k", {}, std::move(hold)));
  EXPECT_EQ(closed_puts(a, space), (heads::HeadClock{{number.author, number.number}}));
  a.stop();
}

// A caller that keeps a share may put more under it: its commit closes nothing, nor does another's meanwhile,
// and the first commit after the last share goes says it closed.
TEST(NodeDeclaredSpaces, AHoldStillSharedStaysOpenPastItsCommit) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  auto hold = hold_on(a, space);
  ASSERT_TRUE(hold);
  EXPECT_TRUE(hold->add(std::vector{data_object(a, 80)}).empty());
  const auto number = hold->number();
  ASSERT_TRUE(commit_under(a, space, "k", {}, hold));
  EXPECT_FALSE(closed_puts(a, space).contains(number.author));
  ASSERT_TRUE(commit_under(a, space, "other", {}, {}));
  EXPECT_FALSE(closed_puts(a, space).contains(number.author));
  EXPECT_NE(a.dagda_node().holds().size(), 0u);
  hold.reset();
  // The commit's own share goes as its job ends, which may be after its answer.
  ASSERT_TRUE(test::wait_until([&] { return a.dagda_node().holds().size() == 0; }));
  ASSERT_TRUE(commit_under(a, space, "after", {}, {}));
  EXPECT_EQ(closed_puts(a, space), (heads::HeadClock{{number.author, number.number}}));
  a.stop();
}

// A reader's hold, or a writer's that brought no object, takes no number and no head speaks of one.
TEST(NodeDeclaredSpaces, AHoldNothingWasPutUnderTakesNoNumber) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  auto hold = hold_on(a, space);
  ASSERT_TRUE(hold);
  EXPECT_FALSE(hold->given());
  ASSERT_TRUE(commit_under(a, space, "k", {}, std::move(hold)));
  EXPECT_TRUE(closed_puts(a, space).empty());
  a.stop();
}

// Forced test 8, the late commit: its caller is answered at the deadline and drops its hold, every wait
// passes, and only then the commit lands. All it names is there, and nothing is held after it.
TEST(NodeDeclaredSpaces, ACommitPastItsDeadlineKeepsItsCallersHold) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  const auto held = put_again(a, space, "k", 74);
  const auto before = a.api().heads().current(space).view;
  ASSERT_TRUE(before);

  std::promise<void> begun;
  std::promise<void> open;
  // However the test ends, the commit is let go before the node stops.
  struct Opener {
    std::promise<void>& gate;
    bool opened = false;
    void now() {
      if (!std::exchange(opened, true)) gate.set_value();
    }
    ~Opener() { now(); }
  } opener{open};
  std::promise<MutationEvidence> answered;
  {
    auto hold = hold_on(a, space);
    ASSERT_TRUE(hold);
    EXPECT_TRUE(hold->add(held.ids()).empty());
    const auto change = test::neutral_mutation(
        [refs = held.refs(), &begun, gate = open.get_future().share(), first = std::make_shared<std::atomic_bool>(true)](test::NeutralEditing& editing) {
          if (first->exchange(false)) begun.set_value();
          gate.wait();
          auto item = test::make_group(1);
          item.refs = refs;
          editing.delta.upsert_keys["late"] = item;
        });
    a.api().heads().mutate_delta(
        space, change, 2000ms, a.context().time().executor(), [&answered](MutationEvidence evidence) { answered.set_value(std::move(evidence)); }, {},
        heads::Space::default_retries, dannan::sched::WorkContext{}, hold);
  }
  ASSERT_EQ(begun.get_future().wait_for(call_deadline), std::future_status::ready);
  auto answer = answered.get_future();
  ASSERT_EQ(answer.wait_for(call_deadline), std::future_status::ready);
  EXPECT_EQ(answer.get().settled, MutationSettled::may_land);
  collect_beside_a_commit(a, bed.wall);
  EXPECT_TRUE(held.here(a)) << "collected under a commit that may yet land";

  opener.now();
  ASSERT_TRUE(test::wait_until([&] {
    const auto view = a.api().heads().current(space).view;
    return view && view->generation > before->generation;
  })) << "the late commit never landed";
  EXPECT_TRUE(held.here(a)) << "a head names an object that is gone";
  EXPECT_TRUE(test::wait_until([&] { return a.dagda_node().holds().size() == 0; })) << "held after the commit ended";
  a.stop();
}

// Notes which of the CONTROL objects it is asked to claim no operation holds.
class HeldAtClaim final : public heads::ClaimBarrier {
 public:
  std::vector<store::ObjectId> retain_data_here(const std::vector<store::ObjectId>&, const heads::Dot&) override { return {}; }
  std::vector<store::ObjectId> retain_data(const std::vector<store::ObjectId>&, const heads::Dot&) override { return {}; }
  heads::ControlClaimed retain_control_here(const std::vector<store::ObjectId>& ids, const heads::Dot&) override {
    for (const auto& id : ids) {
      claimed_ids.fetch_add(1);
      if (!holds || !holds.load()->held(id)) unheld.fetch_add(1);
    }
    return {true, {}};
  }
  std::atomic<ledger::Holds*> holds{nullptr};
  std::atomic_uint64_t claimed_ids{0};
  std::atomic_uint64_t unheld{0};
};

// Forced test 11f: a commit holds every node of its tree from its build to its claim, a node it found
// here already as one it wrote, and nothing after it has ended.
TEST(NodeDeclaredSpaces, ACommitHoldsItsTreeUntilItHasClaimedIt) {
  HeldAtClaim barrier;
  Bed bed;
  auto options = bed.options();
  options.exchange.claims = &barrier;
  auto& a = bed.cluster.add("a", std::move(options));
  a.start();
  const auto space = open_space(a);
  barrier.holds = &a.dagda_node().holds();
  ASSERT_TRUE(put(a, space, "k", {}));
  const auto first = tree_nodes(a, space);
  ASSERT_TRUE(put(a, space, "l", {}));
  ASSERT_TRUE(edit(a, space, [](test::NeutralEditing& editing) { editing.delta.erase_keys.push_back("l"); }));
  ASSERT_EQ(tree_nodes(a, space), first) << "no node was used again, so that half is not tested";
  EXPECT_GT(barrier.claimed_ids.load(), 0u);
  EXPECT_EQ(barrier.unheld.load(), 0u);
  EXPECT_EQ(a.dagda_node().holds().size(), 0u) << "kept after the commit ended";
  barrier.holds = nullptr;
  a.stop();
}

// Two nodes with a declared space open on both; `a` writes it and `b` collects.
struct Pair {
  Bed bed;
  ClusterNode& a = bed.cluster.add("a", bed.options(2));
  ClusterNode& b = bed.cluster.add("b", bed.options(2));
  heads::SpaceId space{};
  heads::NodeId author{};

  void open() {
    bed.cluster.start_all();
    ASSERT_TRUE(bed.cluster.converged());
    space = open_space(a);
    ASSERT_EQ(open_space(b), space);
    const auto declared = declare(a, space);
    ASSERT_TRUE(declared);
    author = declared.author;
  }
  // An object `a` names under `key`, held and claimed on both.
  store::ObjectId named(const std::string& key, uint64_t n) {
    const auto id = data_object(a, n);
    EXPECT_EQ(data_object(b, n), id);
    EXPECT_TRUE(put(a, space, key, {ref_to(id)}));
    EXPECT_TRUE(test::wait_until([&] { return b.claims().claims(RetentionClass::data, id).adds.contains(author); }))
        << "the peer's claim never reached this node";
    return id;
  }
  // `a` writes `key` again with no reference, and `b` reads it.
  void replace(const std::string& key) {
    ASSERT_TRUE(put(a, space, key, {}));
    ASSERT_TRUE(b.api().heads().read(space, HeadRead::converged, call_deadline).finished);
  }
  // What `a` answers when asked its authors; none, as itself.
  void answer(std::function<dannan::net::Handled()> with) {
    if (!with) return a.interpose({});
    a.interpose([with = std::move(with)](dannan::net::MessageType type, const dannan::membership::NodeRecord&,
                                         const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
      if (type != heads::message::Types{}.get_authors) return std::nullopt;
      return with();
    });
  }
};

dannan::net::Handled refused() { return dannan::net::Handled::failed(503, "refused", "refused by the test"); }

// What stands on a holder that claimed an object for `hold`'s put and nothing else.
std::vector<contract::NamedClaimState> claimed_for(heads::OperationHold& hold) {
  const auto claim = hold.claim();
  return {{claim.space, contract::ClaimKind::put, claim.author, claim.number, 0}};
}

// A hold of the space's head whose number is `opening`'s to give.
std::unique_ptr<heads::OperationHold> hold_opening(ClusterNode& node, const heads::SpaceId& id, heads::OperationHold::Opening opening) {
  auto* space = node.dagda_node().spaces()->find(id);
  const auto view = space->current();
  if (!view) return nullptr;
  auto head = space->hold(*view);
  if (!head) return nullptr;
  return std::make_unique<heads::OperationHold>(id, std::move(*head), node.dagda_node().shared_holds(), std::move(opening));
}

WriteOptions durable_within(std::chrono::milliseconds deadline) {
  WriteOptions out;
  out.ack_level = store::Durability::durable;
  out.deadline = deadline;
  return out;
}

// The collection rule, stage 2: each form that writes under a hold has every holder it counts, this node
// included, claim the object for the hold's space and number.
TEST(NodeHeldPuts, AWriteIsClaimedOnEveryHolderItCounts) {
  Pair pair;
  ASSERT_NO_FATAL_FAILURE(pair.open());
  auto hold = hold_on(pair.a, pair.space);
  ASSERT_TRUE(hold);
  auto& objects = pair.a.api().objects();
  using Write = std::function<WriteEvidence(const store::Bytes&)>;
  const std::vector<std::pair<std::string, Write>> forms{
      {"blocking",
       [&](const store::Bytes& data) { return objects.write(*hold, std::span<const uint8_t>(data), durable_within(call_deadline), call_deadline); }},
      {"blocking, by id",
       [&](const store::Bytes& data) { return objects.write(*hold, store::object_id(data), std::span<const uint8_t>(data), durable_within(call_deadline)); }},
      {"asynchronous, by id",
       [&](const store::Bytes& data) {
         auto answered = std::make_shared<std::promise<WriteEvidence>>();
         auto answer = answered->get_future();
         objects.write(*hold, store::object_id(data), data, durable_within(call_deadline), pair.a.context().time().executor(),
                       [answered](WriteEvidence evidence) { answered->set_value(std::move(evidence)); });
         return answer.get();
       }},
  };
  uint64_t n = 200;
  for (const auto& [name, write] : forms) {
    SCOPED_TRACE(name);
    const auto data = test::numbered(n++);
    const auto id = store::object_id(data);
    EXPECT_EQ(write(data).holders(), 2u);
    EXPECT_TRUE(pair.a.dagda_node().holds().held(id));
    for (auto* node : {&pair.a, &pair.b}) EXPECT_EQ(node->claims().named_claims(RetentionClass::data, id), claimed_for(*hold)) << node->name();
  }
  EXPECT_EQ(hold->claim().space, pair.space);
  hold.reset();
  pair.b.stop();
  pair.a.stop();
}

// One number for all the puts of a hold, and another for the next hold's.
TEST(NodeHeldPuts, TheNumberIsTheHoldsOwn) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  const auto write = [&](heads::OperationHold& hold, uint64_t n) {
    const auto data = test::numbered(n);
    EXPECT_TRUE(a.api().objects().write(hold, store::object_id(data), std::span<const uint8_t>(data), durable_within(call_deadline)).met);
    return a.claims().named_claims(RetentionClass::data, store::object_id(data));
  };
  auto first = hold_on(a, space);
  auto second = hold_on(a, space);
  ASSERT_TRUE(first && second);
  const auto one = write(*first, 210);
  EXPECT_EQ(write(*first, 211), one);
  const auto other = write(*second, 212);
  ASSERT_EQ(one.size(), 1u);
  ASSERT_EQ(other.size(), 1u);
  EXPECT_EQ(other.front().author, one.front().author);
  EXPECT_NE(other.front().claimed, one.front().claimed);
  first.reset();
  second.reset();
  a.stop();
}

// CONTROL objects put here under a hold and offered to a peer under it are claimed on both.
TEST(NodeHeldPuts, AControlPutAndItsOfferAreClaimed) {
  Pair pair;
  ASSERT_NO_FATAL_FAILURE(pair.open());
  auto hold = hold_on(pair.a, pair.space);
  ASSERT_TRUE(hold);
  auto& control = pair.a.api().control();
  const auto data = test::numbered(220);
  const auto id = store::object_id(data);
  const auto put = control.put(*hold, id, data, call_deadline);
  EXPECT_TRUE(put.held) << put.why;
  EXPECT_TRUE(pair.a.dagda_node().holds().held(id));
  EXPECT_EQ(pair.a.claims().named_claims(RetentionClass::control, id), claimed_for(*hold));
  const auto offered = control.offer(*hold, {id}, call_deadline);
  EXPECT_EQ(offered.held_by, 2u);
  EXPECT_TRUE(offered.why.empty()) << offered.why;
  EXPECT_EQ(pair.b.claims().named_claims(RetentionClass::control, id), claimed_for(*hold));
  hold.reset();
  pair.b.stop();
  pair.a.stop();
}

// This node has seen the number closed: the CONTROL put says so by name and stores nothing.
TEST(NodeHeldPuts, AControlPutUnderAClosedNumberSaysSo) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  auto hold = hold_on(a, space);
  ASSERT_TRUE(hold);
  const auto data = test::numbered(230);
  const auto id = store::object_id(data);
  const auto claim = hold->claim();
  ASSERT_TRUE(a.claims().retain_named(RetentionClass::control, {{claim.claim(), {id}}}).empty());
  contract::SpaceMark mark;
  mark.space = claim.space;
  mark.closed_puts[claim.author] = claim.number;
  ASSERT_EQ(a.claims().release_named(RetentionClass::control, {id}, mark), 1u);
  const auto put = a.api().control().put(*hold, id, data, call_deadline);
  EXPECT_FALSE(put.held);
  EXPECT_TRUE(put.put_closed);
  EXPECT_FALSE(put.why.empty());
  EXPECT_FALSE(a.control().has(id));
  hold.reset();
  a.stop();
}

// Where no number can be given nothing leaves this node or is stored on it, and the answer says why.
TEST(NodeHeldPuts, WithNoNumberNothingIsSent) {
  Pair pair;
  ASSERT_NO_FATAL_FAILURE(pair.open());
  auto hold = hold_opening(pair.a, pair.space, []() -> std::unique_ptr<heads::OpenPut> { throw std::runtime_error("the state device is gone"); });
  ASSERT_TRUE(hold);
  const auto data = test::numbered(240);
  const auto id = store::object_id(data);
  const auto wrote = pair.a.api().objects().write(*hold, std::span<const uint8_t>(data), durable_within(call_deadline), call_deadline);
  EXPECT_TRUE(wrote.lost);
  EXPECT_FALSE(wrote.met);
  EXPECT_EQ(wrote.id, id);
  EXPECT_EQ(wrote.replicas.size(), 1u);
  if (!wrote.replicas.empty()) {
    EXPECT_EQ(wrote.replicas.front().node, pair.a.id());
    EXPECT_EQ(wrote.replicas.front().state, store::ReplicaState::refused);
    EXPECT_NE(wrote.replicas.front().why.find("the state device is gone"), std::string::npos) << wrote.replicas.front().why;
  }
  const auto put = pair.a.api().control().put(*hold, id, data, call_deadline);
  EXPECT_FALSE(put.held);
  EXPECT_FALSE(put.put_closed);
  EXPECT_NE(put.why.find("the state device is gone"), std::string::npos) << put.why;
  for (auto* node : {&pair.a, &pair.b}) {
    EXPECT_FALSE(node->data().has(id)) << node->name();
    EXPECT_FALSE(node->control().has(id)) << node->name();
  }

  const auto known = control_object(pair.a, 241);
  const auto offered = pair.a.api().control().offer(*hold, {known}, call_deadline);
  EXPECT_EQ(offered.held_by, 0u);
  EXPECT_NE(offered.why.find("the state device is gone"), std::string::npos) << offered.why;
  EXPECT_FALSE(pair.b.control().has(known));
  hold.reset();
  pair.b.stop();
  pair.a.stop();
}

// Taking the number is inside the caller's deadline: with none of it left, nothing is sent.
TEST(NodeHeldPuts, ANumberThatTookTheWholeDeadlineSendsNothing) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  auto numbers = std::make_shared<heads::PutNumbers>();
  auto hold = hold_opening(a, space, [&a, numbers] {
    const auto& time = a.context().time();
    const auto began = time.now();
    while (time.now() - began < 20ms) std::this_thread::yield();
    const heads::PutNumber put{a.id(), 1};
    numbers->open(put);
    return std::make_unique<heads::OpenPut>(numbers, put);
  });
  ASSERT_TRUE(hold);
  const auto data = test::numbered(250);
  const auto id = store::object_id(data);
  const auto wrote = a.api().objects().write(*hold, id, std::span<const uint8_t>(data), durable_within(10ms));
  EXPECT_TRUE(wrote.lost);
  EXPECT_EQ(wrote.replicas.size(), 1u);
  if (!wrote.replicas.empty()) {
    EXPECT_NE(wrote.replicas.front().why.find("deadline"), std::string::npos) << wrote.replicas.front().why;
  }
  EXPECT_FALSE(a.data().has(id));
  hold.reset();
  a.stop();
}

// The hold is the claim: a caller that names one of its own as well has made a mistake.
TEST(NodeHeldPuts, AClaimBesideAHoldIsRefused) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  auto hold = hold_on(a, space);
  ASSERT_TRUE(hold);
  const auto data = test::numbered(260);
  auto options = durable_within(call_deadline);
  options.claim.emplace();
  options.claim->number = 1;
  EXPECT_THROW((void)a.api().objects().write(*hold, store::object_id(data), std::span<const uint8_t>(data), options), std::invalid_argument);
  EXPECT_THROW((void)a.api().objects().write(*hold, std::span<const uint8_t>(data), options, call_deadline), std::invalid_argument);
  EXPECT_FALSE(a.data().has(store::object_id(data)));
  hold.reset();
  a.stop();
}

// A host puts several objects of one commit at once, under one hold: all are held, and all go with it.
TEST(NodeHeldPuts, SeveralThreadsAddToOneHold) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  auto hold = hold_on(a, space);
  ASSERT_TRUE(hold);
  const auto before = a.dagda_node().holds().size();
  constexpr uint64_t threads = 4;
  constexpr uint64_t each = 2000;
  std::vector<std::vector<store::ObjectId>> ids(threads);
  for (uint64_t t = 0; t < threads; ++t)
    for (uint64_t n = 0; n < each; ++n) ids[t].push_back(store::object_id(test::numbered(10000 + t * each + n)));
  {
    std::vector<std::jthread> adding;
    for (const auto& mine : ids)
      adding.emplace_back([&hold, &mine] {
        for (const auto& id : mine) EXPECT_TRUE(hold->add({&id, 1}).empty());
      });
  }
  EXPECT_EQ(a.dagda_node().holds().size(), before + threads * each);
  hold.reset();
  EXPECT_EQ(a.dagda_node().holds().size(), 0u);
  a.stop();
}

// The holder's question (the collection rule, stage 2): up to which put number a holder may take an author's puts
// as closed. `a` puts and `b` holds.
struct ClosedPair : Pair {
  // `a`'s one commit after the declaration, read by `b` and accepted there, so that both know the same heads. The read
  // may end on the commit's history alone, before the message that has `b` accept it.
  void open() {
    ASSERT_NO_FATAL_FAILURE(Pair::open());
    ASSERT_TRUE(b.api().heads().read(space, HeadRead::converged, call_deadline).finished);
    ASSERT_TRUE(test::wait_until([&] { return accepted_head(b, space) == accepted_head(a, space); })) << "the peer never accepted the head";
  }
  heads::Exchange& exchange(ClusterNode& node) { return *node.dagda_node().spaces()->exchange(space); }
  heads::HeadClock closed_at(ClusterNode& node, const heads::HeadClock& wanted) {
    return exchange(node).closed_puts(wanted, dannan::sched::FrameType::speculative);
  }
  // `a` answers `reply`, whatever is true of it.
  void say(heads::message::AuthorsReply reply) {
    answer([reply = std::move(reply)] {
      return dannan::net::Handled::processed(dannan::net::Message{heads::message::Types{}.authors_reply, heads::message::encode_authors(reply), {}});
    });
  }
  // The claim of a hold on `a` that is then dropped with no commit.
  contract::PutClaim dropped_hold() {
    auto hold = hold_on(a, space);
    if (!hold) return {};
    return hold->claim();
  }
  // A second head on `b`, beside the one `a`'s next commit makes from `before`.
  heads::Record sibling_of(const heads::Record& before) {
    auto head = test::neutral_head_from(before.payload);
    head.clock[test::author(9)] = 1;
    return test::record_of(before.generation + 1, before.hash, head);
  }
  void accept_at_b(const heads::Record& record) {
    auto* opened = b.dagda_node().spaces()->find(space);
    ASSERT_TRUE(opened->replica().store_commit(record));
    ASSERT_TRUE(opened->accept(heads::Acceptance{record.generation, record.hash, 1, {b.id()}}));
  }
};

// No head ever says it, so the author's own answer does, to itself and to a peer; and by it the claim ends.
TEST(NodeClosedPuts, AHoldDroppedWithNoCommitIsClosedByTheAuthorsAnswer) {
  ClosedPair pair;
  ASSERT_NO_FATAL_FAILURE(pair.open());
  const auto data = test::numbered(300);
  const auto id = store::object_id(data);
  auto hold = hold_on(pair.a, pair.space);
  ASSERT_TRUE(hold);
  ASSERT_EQ(pair.a.api().objects().write(*hold, id, std::span<const uint8_t>(data), durable_within(call_deadline)).holders(), 2u);
  const auto claim = hold->claim();
  const heads::HeadClock wanted{{claim.author, claim.number}};
  hold.reset();
  ASSERT_FALSE(closed_puts(pair.a, pair.space).contains(claim.author)) << "a head says it, so the answer is not tested";
  for (auto* node : {&pair.a, &pair.b}) {
    SCOPED_TRACE(node->name());
    contract::SpaceMark mark;
    mark.space = pair.space;
    mark.closed_puts = pair.closed_at(*node, wanted);
    EXPECT_EQ(mark.closed_puts, wanted);
    EXPECT_EQ(node->claims().release_named(RetentionClass::data, {id}, mark), 1u);
  }
  pair.b.stop();
  pair.a.stop();
}

// A put still open keeps its number, and every later one's, from being called closed.
TEST(NodeClosedPuts, AnOpenPutIsNeverClosed) {
  ClosedPair pair;
  ASSERT_NO_FATAL_FAILURE(pair.open());
  auto open = hold_on(pair.a, pair.space);
  ASSERT_TRUE(open);
  const auto first = open->claim();
  const auto later = pair.dropped_hold();
  ASSERT_GT(later.number, first.number);
  const heads::HeadClock wanted{{later.author, later.number}};
  for (auto* node : {&pair.a, &pair.b}) {
    const auto said = pair.closed_at(*node, wanted);
    const auto found = said.find(first.author);
    EXPECT_TRUE(found == said.end() || found->second < first.number) << node->name();
  }
  open.reset();
  for (auto* node : {&pair.a, &pair.b}) EXPECT_EQ(pair.closed_at(*node, wanted), wanted) << node->name();
  pair.b.stop();
  pair.a.stop();
}

// The heads say it: a holder asks nobody.
// Of the authors' question only. This says nothing of the claims owed to a member: `a` walks those to `b` once, when it
// first knows it, and asks `b` nothing if that comes before the space's first CONTROL claims; the case does not wait for it.
TEST(NodeClosedPuts, NothingIsAskedWhileTheHeadsCoverTheClaims) {
  ClosedPair pair;
  ASSERT_NO_FATAL_FAILURE(pair.open());
  auto hold = hold_on(pair.a, pair.space);
  ASSERT_TRUE(hold);
  const auto claim = hold->claim();
  ASSERT_TRUE(commit_under(pair.a, pair.space, "k", {}, std::move(hold)));
  ASSERT_TRUE(pair.b.api().heads().read(pair.space, HeadRead::converged, call_deadline).finished);
  const heads::HeadClock wanted{{claim.author, claim.number}};
  // The commit's own message brings them, and may come after the read that had its history.
  ASSERT_TRUE(test::wait_until([&] { return closed_puts(pair.b, pair.space).contains(claim.author); }));
  const auto asked = pair.a.calls_of(heads::message::Types{}.get_authors);
  EXPECT_EQ(pair.closed_at(pair.b, wanted), wanted);
  EXPECT_EQ(pair.a.calls_of(heads::message::Types{}.get_authors), asked);
  pair.b.stop();
  pair.a.stop();
}

// An answer is of use only once every head it was given beside is known here: one not known may name what was put.
TEST(NodeClosedPuts, AnAnswerWaitsForTheHeadsItNames) {
  ClosedPair pair;
  ASSERT_NO_FATAL_FAILURE(pair.open());
  const auto claim = pair.dropped_hold();
  const heads::HeadClock wanted{{claim.author, claim.number}};
  const auto unknown = pair.sibling_of(pair.b.dagda_node().spaces()->find(pair.space)->replica().committed());
  auto reply = pair.exchange(pair.a).authors_answer();
  ASSERT_FALSE(reply.heads.empty());
  reply.closed_puts = wanted;
  const auto known = reply.heads;
  reply.heads.push_back({unknown.generation, unknown.hash});
  pair.say(reply);
  EXPECT_TRUE(pair.closed_at(pair.b, wanted).empty()) << "taken beside a head this node has not seen";
  reply.heads.clear();
  pair.say(reply);
  EXPECT_TRUE(pair.closed_at(pair.b, wanted).empty()) << "taken with no head named";

  reply.heads = known;
  reply.heads.push_back({unknown.generation, unknown.hash});
  pair.say(reply);
  ASSERT_NO_FATAL_FAILURE(pair.accept_at_b(unknown));
  EXPECT_EQ(pair.closed_at(pair.b, wanted), wanted) << "every head it names is known here now";
  pair.b.stop();
  pair.a.stop();
}

// What a peer answered of an author no head's clock has is kept while a claim here is of it, and no longer: such authors
// come and go with the claims held. One a head's clock has is kept with the head.
TEST(NodeClosedPuts, AnAnswerIsKeptOnlyWhileItsAuthorIsWanted) {
  ClosedPair pair;
  ASSERT_NO_FATAL_FAILURE(pair.open());
  const heads::HeadClock in_a_clock{{pair.author, 7}};
  const heads::HeadClock in_none{{test::author(8), 3}};
  auto both = in_a_clock;
  both.insert(in_none.begin(), in_none.end());
  auto reply = pair.exchange(pair.a).authors_answer();
  reply.closed_puts = both;
  pair.say(reply);
  EXPECT_EQ(pair.closed_at(pair.b, both), both);
  pair.answer(refused);
  EXPECT_EQ(pair.closed_at(pair.b, both), both) << "asked again for what it was told";
  EXPECT_TRUE(pair.closed_at(pair.b, {}).empty());
  EXPECT_TRUE(pair.closed_at(pair.b, in_none).empty()) << "kept for an author no claim here is of";
  EXPECT_EQ(pair.closed_at(pair.b, in_a_clock), in_a_clock) << "an author of a standing head was let go of";
  pair.b.stop();
  pair.a.stop();
}

// A head that came by its history brings no closed numbers with it, and its author, who would have said them, has left.
// A member that learnt them from the commit says them in its answer.
TEST(NodeClosedPuts, AMemberSaysWhatAnAuthorThatLeftHadClosed) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options(3));
  auto& b = bed.cluster.add("b", bed.options(3));
  auto& c = bed.cluster.add("c", bed.options(3));
  bed.cluster.start_all();
  ASSERT_TRUE(bed.cluster.converged());
  const auto space = open_space(a);
  ASSERT_EQ(open_space(b), space);
  ASSERT_EQ(open_space(c), space);
  ASSERT_TRUE(declare(a, space));
  ASSERT_TRUE(c.api().heads().read(space, HeadRead::converged, call_deadline).finished);

  const auto refusing = [](dannan::net::MessageType refused_type) {
    return [refused_type](dannan::net::MessageType type, const dannan::membership::NodeRecord&,
                          const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
      if (type != refused_type) return std::nullopt;
      return refused();
    };
  };
  const heads::message::Types types;
  c.interpose(refusing(types.accept_commit));
  b.interpose(refusing(types.get_authors));
  auto hold = hold_on(a, space);
  ASSERT_TRUE(hold);
  const auto claim = hold->claim();
  ASSERT_TRUE(commit_under(a, space, "k", {}, std::move(hold)));
  const auto head = head_now(a, space);
  ASSERT_TRUE(test::wait_until([&] { return closed_puts(b, space).contains(claim.author); })) << "no member knows it, so nothing is tested";
  a.stop();

  ASSERT_TRUE(test::wait_until([&] { return c.api().heads().read(space, HeadRead::converged, call_deadline).finished && head_now(c, space) == head; }));
  const heads::HeadClock wanted{{claim.author, claim.number}};
  auto* exchange = c.dagda_node().spaces()->exchange(space);
  ASSERT_TRUE(exchange->closed_puts(wanted, dannan::sched::FrameType::speculative).empty()) << "known here already, so the member's answer is not tested";
  b.interpose({});
  EXPECT_EQ(exchange->closed_puts(wanted, dannan::sched::FrameType::speculative), wanted);
  c.stop();
  b.stop();
}

// A commit its author sent to nobody reaches the others by the ordinary delivery, and what it closes comes with it.
TEST(NodeClosedPuts, AHeadDeliveredLaterBringsWhatItCloses) {
  Bed bed;
  auto options = bed.options(2);
  options.store.write_copies = 1;
  options.exchange.write_copies = 1;
  auto& a = bed.cluster.add("a", options);
  auto& b = bed.cluster.add("b", options);
  bed.cluster.start_all();
  ASSERT_TRUE(bed.cluster.converged());
  const auto space = open_space(a);
  ASSERT_EQ(open_space(b), space);
  ASSERT_TRUE(declare(a, space));
  a.interpose([](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
    if (type != heads::message::Types{}.get_authors) return std::nullopt;
    return refused();
  });
  auto hold = hold_on(a, space);
  ASSERT_TRUE(hold);
  const auto claim = hold->claim();
  ASSERT_TRUE(commit_under(a, space, "k", {}, std::move(hold)));
  const auto head = head_now(a, space);
  EXPECT_TRUE(test::wait_until([&] { return accepted_head(b, space) == head && closed_puts(b, space).contains(claim.author); }));
  EXPECT_EQ(closed_puts(b, space), (heads::HeadClock{{claim.author, claim.number}}));
  b.stop();
  a.stop();
}

// An author its node has left puts no more, and its node says that of every number.
TEST(NodeClosedPuts, AnAuthorLeftHasEveryNumberClosed) {
  ClosedPair pair;
  ASSERT_NO_FATAL_FAILURE(pair.open());
  auto reply = pair.exchange(pair.a).authors_answer();
  reply.closed_puts = {{pair.author, heads::PutNumbers::every}};
  pair.say(reply);
  const auto said = pair.closed_at(pair.b, {{pair.author, 7}});
  ASSERT_TRUE(said.contains(pair.author));
  EXPECT_GE(said.at(pair.author), 7u);
  pair.b.stop();
  pair.a.stop();
}

// Two heads stand and one says the number is closed: that is enough, for no later head can be the put's. While a
// head accepted here is set aside, what it names is not looked at, so nothing is called closed.
TEST(NodeClosedPuts, OneHeadIsEnoughAndAHeadSetAsideHoldsAllBack) {
  ClosedPair pair;
  ASSERT_NO_FATAL_FAILURE(pair.open());
  auto* opened = pair.b.dagda_node().spaces()->find(pair.space);
  const auto sibling = pair.sibling_of(opened->replica().committed());
  auto hold = hold_on(pair.a, pair.space);
  ASSERT_TRUE(hold);
  const auto claim = hold->claim();
  ASSERT_TRUE(commit_under(pair.a, pair.space, "k", {}, std::move(hold)));
  ASSERT_TRUE(pair.b.api().heads().read(pair.space, HeadRead::converged, call_deadline).finished);
  ASSERT_TRUE(test::wait_until([&] { return closed_puts(pair.b, pair.space).contains(claim.author); }));
  pair.answer(refused);
  const heads::HeadClock wanted{{claim.author, claim.number}};
  ASSERT_NO_FATAL_FAILURE(pair.accept_at_b(sibling));
  ASSERT_EQ(opened->usable_heads().size(), 2u) << "one head, so nothing is tested";
  EXPECT_EQ(pair.closed_at(pair.b, wanted), wanted);
  ASSERT_TRUE(opened->set_aside(sibling, "for the test"));
  ASSERT_EQ(opened->usable_heads().size(), 1u) << "no head is set aside, so nothing is tested";
  EXPECT_TRUE(pair.closed_at(pair.b, wanted).empty()) << "said closed beside a head nobody here can read";
  pair.b.stop();
  pair.a.stop();
}

// Forced race: a commit closes the number between the answer's two reads. The answer may miss the number; it never
// says it without the head that closed it, which may name what was put.
TEST(NodeClosedPuts, AnAnswersNumbersAreNeverAheadOfItsHeads) {
  Bed bed;
  auto options = bed.options();
  std::function<void()> between;
  options.exchange.stage = [&between](std::string_view stage) {
    if (stage != "authors-closed-read" || !between) return;
    std::exchange(between, nullptr)();
  };
  auto& a = bed.cluster.add("a", std::move(options));
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  auto hold = hold_on(a, space);
  ASSERT_TRUE(hold);
  const auto claim = hold->claim();
  bool committed = false;
  between = [&] { committed = commit_under(a, space, "k", {}, std::move(hold)); };
  const auto said = a.dagda_node().spaces()->exchange(space)->authors_answer();
  ASSERT_TRUE(committed) << "no commit came between, so nothing is tested";
  const auto now = head_now(a, space);
  const auto found = said.closed_puts.find(claim.author);
  const bool covered = found != said.closed_puts.end() && found->second >= claim.number;
  EXPECT_TRUE(!covered || std::find(said.heads.begin(), said.heads.end(), now) != said.heads.end())
      << "the number is said closed and the head that closed it is not named";
  const auto after = a.dagda_node().spaces()->exchange(space)->authors_answer();
  ASSERT_TRUE(after.closed_puts.contains(claim.author));
  EXPECT_GE(after.closed_puts.at(claim.author), claim.number);
  a.stop();
}

// A node that knows it lost its heads: its author's file still says the number is closed, and the commit that named
// what was put is not among its heads. Until it has recovered it says nothing is closed, to a peer or to itself.
TEST(NodeClosedPuts, ANodeThatLostItsHeadsSaysNothingIsClosed) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  const auto file = heads::space_directory(a.state(), space) / "heads.meta";
  a.stop();
  ASSERT_TRUE(std::filesystem::exists(file));
  dannan::test::TempDir saved;
  std::filesystem::copy_file(file, saved.path() / "heads.meta");

  a.start();
  ASSERT_EQ(open_space(a), space);
  auto hold = hold_on(a, space);
  ASSERT_TRUE(hold);
  const auto claim = hold->claim();
  ASSERT_TRUE(commit_under(a, space, "k", {}, std::move(hold)));
  a.stop();
  std::filesystem::copy_file(saved.path() / "heads.meta", file, std::filesystem::copy_options::overwrite_existing);

  // Opened and not read: a whole read would recover it.
  a.start();
  auto spec = test::founded_spec(space_name);
  spec.values_say_references = true;
  const auto opened = a.api().heads().open(std::move(spec), call_deadline);
  ASSERT_TRUE(opened.opened) << opened.why;
  auto& replica = a.dagda_node().spaces()->find(space)->replica();
  const auto own = replica.own_closed_puts();
  ASSERT_TRUE(own.contains(claim.author) && own.at(claim.author) >= claim.number) << "its file says nothing, so nothing is tested";
  auto* exchange = a.dagda_node().spaces()->exchange(space);
  const auto answer = exchange->authors_answer();
  const auto closed = exchange->closed_puts({{claim.author, claim.number}}, dannan::sched::FrameType::speculative);
  ASSERT_TRUE(replica.recovery_required()) << "recovered already, so nothing is tested";
  EXPECT_TRUE(answer.closed_puts.empty());
  EXPECT_TRUE(closed.empty());
  a.stop();
}

// The collection rule, the facts file: what a head says of puts is kept beside the head in a file of the space's
// own, bound to that head, and the head's record stays as the released builds write and read it.

std::filesystem::path facts_of(ClusterNode& node, const heads::SpaceId& space) { return heads::space_directory(node.state(), space) / "facts.meta"; }

// An object `node` puts under a hold and names under `key` by the commit the hold is moved into.
store::ObjectId held_and_named(ClusterNode& node, const heads::SpaceId& space, const std::string& key, uint64_t n) {
  const auto data = test::numbered(n);
  const auto id = store::object_id(data);
  auto hold = hold_on(node, space);
  if (!hold) return id;
  EXPECT_GE(node.api().objects().write(*hold, id, std::span<const uint8_t>(data), durable_within(call_deadline)).holders(), 1u);
  EXPECT_TRUE(commit_under(node, space, key, {ref_to(id)}, std::move(hold)));
  return id;
}

// Test 3, the head's half: a build that knows nothing of puts opens the state at its true head.
TEST(NodeSpaceFacts, AHeadThatClosesAPutIsWrittenInTheReleasedForm) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  auto& replica = a.dagda_node().spaces()->find(space)->replica();
  const auto beside_the_payload = [&] {
    const auto entry = replica.history_entry(replica.committed().hash);
    return entry ? heads::encode_history_entry(*entry).size() - entry->payload.size() : size_t{0};
  };
  const auto closing_none = beside_the_payload();
  ASSERT_NE(closing_none, 0u);
  (void)held_and_named(a, space, "k", 310);

  const auto head = replica.committed();
  EXPECT_EQ(head.hash, heads::record_hash(head.generation, head.previous, head.payload)) << "a released build refuses this hash";
  EXPECT_EQ(heads::encode_record(head).size(), 8 + 32 + 32 + 4 + head.payload.size()) << "something follows the payload";
  EXPECT_EQ(beside_the_payload(), closing_none) << "something follows the payload in the history";
  a.stop();
}

// What the head closes is known beside it, and still is after a restart.
TEST(NodeSpaceFacts, WhatAHeadClosesIsKeptBesideIt) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  auto hold = hold_on(a, space);
  ASSERT_TRUE(hold);
  const auto claim = hold->claim();
  ASSERT_TRUE(commit_under(a, space, "k", {}, std::move(hold)));
  const heads::HeadClock closed{{claim.author, claim.number}};
  const auto head = head_now(a, space);
  EXPECT_EQ(a.dagda_node().spaces()->find(space)->replica().closed_facts(head.hash), closed);
  a.stop();
  EXPECT_TRUE(std::filesystem::exists(facts_of(a, space)));
  a.start();
  ASSERT_EQ(open_space(a), space);
  ASSERT_EQ(head_now(a, space), head);
  EXPECT_EQ(a.dagda_node().spaces()->find(space)->replica().closed_facts(head.hash), closed);
  a.stop();
}

// Test 21: a released build committed here and wrote no facts, so on coming forward they speak of an earlier head,
// or are gone. The node rebuilds them by itself: what the space replaced goes, with nobody doing anything, and
// what it names stays.
TEST(NodeSpaceFacts, FactsMissingOrOfAnEarlierHeadAreRebuiltByTheNodeItself) {
  for (const bool missing : {false, true}) {
    SCOPED_TRACE(missing ? "missing" : "of an earlier head");
    Bed bed;
    auto& a = bed.cluster.add("a", bed.options());
    constexpr auto half_grace = 30s;  // Bed::options gives a grace of a minute.
    a.start();
    const auto space = open_space(a);
    ASSERT_TRUE(declare(a, space));
    const auto kept = held_and_named(a, space, "kept", 320);
    const auto replaced = held_and_named(a, space, "k", 321);
    a.stop();
    const auto facts = facts_of(a, space);
    ASSERT_TRUE(std::filesystem::exists(facts)) << "no facts are kept, so nothing is tested";
    dannan::test::TempDir saved;
    std::filesystem::copy_file(facts, saved.path() / "facts.meta");

    a.start();
    ASSERT_EQ(open_space(a), space);
    ASSERT_TRUE(put(a, space, "k", {}));
    const auto later = held_and_named(a, space, "later", 322);
    ASSERT_TRUE(put(a, space, "later", {}));
    const auto head = head_now(a, space);
    a.stop();
    std::filesystem::remove(facts);
    if (!missing) std::filesystem::copy_file(saved.path() / "facts.meta", facts);

    a.start();
    ASSERT_EQ(open_space(a), space);
    ASSERT_EQ(head_now(a, space), head) << "the head is not the one that build left";
    ASSERT_TRUE(a.data().has(replaced));
    ASSERT_TRUE(a.data().has(later));
    // One grace from the first pass here and no more, with half of it seen to hold them.
    sweep(a);
    bed.advance(half_grace);
    sweep(a);
    EXPECT_TRUE(a.data().has(replaced) && a.data().has(later)) << "gone inside the grace";
    bed.advance(half_grace + 1s);
    sweep(a);
    EXPECT_FALSE(a.data().has(replaced)) << "held past the grace by facts nobody rebuilt";
    EXPECT_FALSE(a.data().has(later)) << "held past the grace by facts nobody rebuilt";
    EXPECT_TRUE(a.data().has(kept));
    EXPECT_TRUE(a.dagda_node().spaces()->find(space)->replica().closed_facts(head_now(a, space).hash)) << "not rebuilt";
    a.stop();
  }
}

// The dangerous way round: the facts are newer than the head this node stands on. Taken for that head's, they would
// call closed a put whose commit is not here, and its object would go. The state is put back file by file, which the node sees and drops the facts for; and
// with its birth times, as a whole file system is, where only what the facts say of themselves is left to tell.
TEST(NodeSpaceFacts, FactsOfALaterHeadAreNotTakenForAnEarlierOne) {
  for (const bool births_too : {false, true}) {
    SCOPED_TRACE(births_too ? "with its birth times" : "file by file");
    Bed bed;
    auto options = bed.options();
    if (births_too) options.file_identity = [](const std::filesystem::path&) { return std::optional(heads::FileIdentity{1, 1}); };
    auto& a = bed.cluster.add("a", options);
    a.start();
    const auto space = open_space(a);
    ASSERT_TRUE(declare(a, space));
    const auto before = head_now(a, space);
    a.stop();
    const auto directory = heads::space_directory(a.state(), space);
    dannan::test::TempDir saved;
    std::filesystem::copy(directory, saved.path() / "space", std::filesystem::copy_options::recursive);

    a.start();
    ASSERT_EQ(open_space(a), space);
    auto hold = hold_on(a, space);
    ASSERT_TRUE(hold);
    const auto claim = hold->claim();
    ASSERT_TRUE(commit_under(a, space, "k", {}, std::move(hold)));
    a.stop();
    const auto facts = facts_of(a, space);
    ASSERT_TRUE(std::filesystem::exists(facts)) << "no facts are kept, so nothing is tested";
    std::filesystem::copy_file(facts, saved.path() / "facts.meta");
    std::filesystem::remove_all(directory);
    std::filesystem::copy(saved.path() / "space", directory, std::filesystem::copy_options::recursive);
    std::filesystem::copy_file(saved.path() / "facts.meta", facts, std::filesystem::copy_options::overwrite_existing);

    // Opened and not read, as a read would bring the head up to date.
    a.start();
    auto spec = test::founded_spec(space_name);
    spec.values_say_references = true;
    const auto opened = a.api().heads().open(std::move(spec), call_deadline);
    ASSERT_TRUE(opened.opened) << opened.why;
    ASSERT_EQ(accepted_head(a, space), before) << "not the earlier head, so nothing is tested";
    if (births_too) {
      ASSERT_TRUE(std::filesystem::exists(facts)) << "dropped as a copy's, so nothing is tested";
    }
    const auto known = a.dagda_node().spaces()->find(space)->replica().closed_facts(before.hash);
    EXPECT_TRUE(!known || !known->contains(claim.author) || known->at(claim.author) < claim.number) << "a later head's facts were taken for this one's";
    a.stop();
  }
}

// The collection rule, one space at a time: what one space cannot say holds back its own objects and no other's, and
// what a standing head names, held here, is claimed here before anything goes.

// A value with a list too long for its leaf, so that it has tree nodes of its own.
std::vector<test::NeutralRef> with_a_list(std::vector<test::NeutralRef> refs) {
  for (size_t n = 0; n < 600; ++n) {
    test::NeutralRef gap;
    gap.start = refs.size() + 1;
    gap.gap = true;
    gap.id = test::fake_object(n);
    refs.push_back(gap);
  }
  return refs;
}

// Takes from this node the tree nodes in `ids` that `kept` does not list; what they held.
std::vector<std::pair<store::ObjectId, store::Bytes>> take_nodes(ClusterNode& node, const std::vector<store::ObjectId>& ids,
                                                                 const std::set<store::ObjectId>& kept) {
  std::vector<std::pair<store::ObjectId, store::Bytes>> out;
  for (const auto& id : ids) {
    if (kept.contains(id)) continue;
    auto bytes = node.control().get(id);
    if (!bytes) continue;
    EXPECT_TRUE(node.control().remove(id));
    out.emplace_back(id, std::move(*bytes));
  }
  return out;
}

bool claimed_by_a_commit(ClusterNode& node, const heads::SpaceId& space, const store::ObjectId& id) {
  const auto claims = node.claims().named_claims(RetentionClass::data, id);
  return std::any_of(claims.begin(), claims.end(),
                     [&](const auto& claim) { return claim.space == space && claim.kind == contract::ClaimKind::commit && claim.claimed != 0; });
}

// Test 5: one space cannot be read here. Nothing of its own goes, what it let go before included, and another space's
// garbage goes all the same. Read again, its own goes too.
TEST(NodeSpaceCollection, ASpaceThatCannotBeReadHoldsBackItsOwnObjectsAndNoOthers) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto one = open_space(a);
  const auto two = open_space(a, test::founded_spec("test/another"));
  ASSERT_TRUE(declare(a, one));
  ASSERT_TRUE(declare(a, two));
  const auto kept = data_object(a, 330);
  const auto let_go = data_object(a, 331);
  const auto others = data_object(a, 332);
  ASSERT_TRUE(put(a, one, "k", with_a_list({ref_to(kept)})));
  ASSERT_TRUE(put(a, one, "gone", {ref_to(let_go)}));
  ASSERT_TRUE(put(a, one, "gone", {}));
  ASSERT_TRUE(put(a, two, "gone", {ref_to(others)}));
  ASSERT_TRUE(put(a, two, "gone", {}));
  auto* opened = a.dagda_node().spaces()->find(one);
  const auto away = take_nodes(a, tree_nodes(a, one), {*opened->fields(*opened->current()).root});
  ASSERT_FALSE(away.empty()) << "the space can be read, so nothing is tested";

  collect_beside_a_commit(a, bed.wall);
  EXPECT_TRUE(a.data().has(kept)) << "deleted under a head that names it and cannot be read";
  EXPECT_TRUE(a.data().has(let_go)) << "released by a space that cannot be read";
  EXPECT_FALSE(a.data().has(others)) << "held back by another space that cannot be read";

  for (const auto& [id, bytes] : away) ASSERT_TRUE(a.control().put(id, bytes));
  collect_beside_a_commit(a, bed.wall);
  EXPECT_FALSE(a.data().has(let_go));
  EXPECT_TRUE(a.data().has(kept));
  a.stop();
}

// Test 6: two spaces of one node name the same object. Each has its own claim on it, one's release takes its own
// alone, and the object goes with the last.
TEST(NodeSpaceCollection, WhatTwoSpacesNameIsClaimedForEachAndGoesWithTheLast) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto one = open_space(a);
  const auto two = open_space(a, test::founded_spec("test/another"));
  ASSERT_TRUE(declare(a, one));
  ASSERT_TRUE(declare(a, two));
  const auto shared = data_object(a, 333);
  ASSERT_TRUE(put(a, one, "k", {ref_to(shared)}));
  ASSERT_TRUE(put(a, two, "k", {ref_to(shared)}));
  EXPECT_TRUE(claimed_by_a_commit(a, one, shared)) << "the commit's claim does not name its space";
  EXPECT_TRUE(claimed_by_a_commit(a, two, shared)) << "the commit's claim does not name its space";

  ASSERT_TRUE(put(a, one, "k", {}));
  collect(a, bed.wall);
  EXPECT_FALSE(claimed_by_a_commit(a, one, shared));
  EXPECT_TRUE(claimed_by_a_commit(a, two, shared)) << "one space's release took the other's claim";
  EXPECT_TRUE(a.data().has(shared));

  ASSERT_TRUE(put(a, two, "k", {}));
  collect(a, bed.wall);
  EXPECT_FALSE(a.data().has(shared));
  a.stop();
}

// Test 8: a peer's head comes that names again what this node had let go and still holds, and part of its tree is not
// here, so that nobody here can say what it names. What the space once claimed here stays; another space's garbage
// goes. Once the tree is whole the head's objects are claimed here, and stay.
TEST(NodeSpaceCollection, AHeadWhoseTreeIsNotAllHereHoldsBackWhatItsSpaceOnceClaimed) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto one = open_space(a);
  const auto two = open_space(a, test::founded_spec("test/another"));
  ASSERT_TRUE(declare(a, one));
  ASSERT_TRUE(declare(a, two));
  const auto named_again = data_object(a, 334);
  ASSERT_TRUE(put(a, one, "k", {ref_to(named_again)}));
  ASSERT_TRUE(put(a, one, "k", {}));
  ASSERT_NO_FATAL_FAILURE(sweep(a));
  ASSERT_TRUE(a.claims().released(RetentionClass::data, named_again)) << "not let go here, so nothing is tested";
  ASSERT_TRUE(a.data().has(named_again));
  const auto others = data_object(a, 335);
  ASSERT_TRUE(put(a, two, "gone", {ref_to(others)}));
  ASSERT_TRUE(put(a, two, "gone", {}));

  auto* opened = a.dagda_node().spaces()->find(one);
  const auto before = opened->replica().committed();
  const auto here = tree_nodes(a, one);
  auto nodes = heads::ControlTreeNodeStore::for_commit(a.control(), a.store());
  auto item = test::make_group(1);
  item.refs = with_a_list({ref_to(named_again)});
  const auto theirs =
      test::neutral_branch(before, test::neutral_head_from(before.payload), heads::Dot{dannan::identity::NodeId::random(), 1}, {{"k", item}}, {}, nodes);
  std::vector<store::ObjectId> brought;
  opened->spec().tree->collect_nodes(*theirs.head.root, *opened->reader(), brought);
  std::set<store::ObjectId> kept(here.begin(), here.end());
  kept.insert(*theirs.head.root);
  const auto away = take_nodes(a, brought, kept);
  ASSERT_FALSE(away.empty()) << "the head's tree is all here, so nothing is tested";
  ASSERT_TRUE(opened->replica().store_commit(theirs.record));
  ASSERT_TRUE(opened->accept(heads::Acceptance{theirs.record.generation, theirs.record.hash, 1, {a.id()}}));

  collect_beside_a_commit(a, bed.wall);
  EXPECT_TRUE(a.data().has(named_again)) << "deleted under a head that names it and is not all here";
  EXPECT_FALSE(a.data().has(others)) << "held back by another space's head";

  for (const auto& [id, bytes] : away) ASSERT_TRUE(a.control().put(id, bytes));
  collect_beside_a_commit(a, bed.wall);
  EXPECT_TRUE(a.data().has(named_again));
  EXPECT_TRUE(a.claims().retained(RetentionClass::data, named_again)) << "named by a head that stands here, held here, and not claimed";
  a.stop();
}

// An object `key` of `space` names, held here with its claim gone. The commit after it gives the head a claim to make
// that no release has seen.
store::ObjectId named_and_not_claimed(ClusterNode& node, const heads::SpaceId& space, const std::string& key, uint64_t n) {
  const auto id = data_object(node, n);
  const auto dot = put(node, space, key, {ref_to(id)});
  EXPECT_TRUE(dot);
  (void)node.claims().release_observed(RetentionClass::data, {id}, {{dot.author, dot.sequence}});
  (void)node.claims().release_named(RetentionClass::data, {id}, {space, {{dot.author, dot.sequence}}, {}});
  EXPECT_TRUE(put(node, space, key + "/after", {}));
  EXPECT_FALSE(node.claims().retained(RetentionClass::data, id)) << "still claimed, so nothing is tested";
  EXPECT_TRUE(node.data().has(id));
  return id;
}

uint64_t gc_figure(ClusterNode& node, const std::string& name) {
  node.dagda_node().publish_status();
  const auto snapshot = node.context().status().snapshot();
  const auto found = snapshot.values.find("dagda.gc." + name);
  if (found == snapshot.values.end()) {
    ADD_FAILURE() << name << " not published";
    return 0;
  }
  return std::get<uint64_t>(found->second);
}

// Test 12, the audit: what a standing head names, held here and claimed by nothing, is claimed by the pass that finds
// it, kept, and counted where the operator sees it. It is counted once.
TEST(NodeSpaceCollection, WhatIsNamedAndNotClaimedIsClaimedByThePassAndCounted) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  ASSERT_NO_FATAL_FAILURE(sweep(a));
  EXPECT_EQ(gc_figure(a, "named_unclaimed"), 0u);
  const auto lost = named_and_not_claimed(a, space, "k", 336);
  collect(a, bed.wall);
  EXPECT_TRUE(a.data().has(lost)) << "deleted under a head that names it";
  EXPECT_TRUE(a.claims().retained(RetentionClass::data, lost)) << "the pass left it unclaimed";
  EXPECT_EQ(gc_figure(a, "named_unclaimed"), 1u);
  a.stop();
}

// Tests 14 and 15: 0.9.0 opens a state whose last head a released build wrote, with no act. The space has no fact that
// it is caught up, or one of an earlier head. An object that head names has no claim here, and every wait runs out
// before the space is opened: it stays, and the space's first complete list claims it.
//
// Another space's garbage waits meanwhile: the space not opened yet may name the same object, its claim never made here.
// It goes once every space here has done its list, with no operator act.
void a_released_builds_head(bool with_an_earlier_fact) {
  Bed bed;
  auto& a = bed.cluster.add("a", bed.options());
  a.start();
  const auto one = open_space(a);
  const auto two = open_space(a, test::founded_spec("test/another"));
  ASSERT_TRUE(declare(a, one));
  ASSERT_TRUE(declare(a, two));
  ASSERT_NO_FATAL_FAILURE(sweep(a));
  a.stop();
  dannan::test::TempDir saved;
  for (const auto& [space, name] : {std::pair{one, "one"}, std::pair{two, "two"}}) {
    const auto facts = facts_of(a, space);
    if (with_an_earlier_fact) {
      ASSERT_TRUE(std::filesystem::exists(facts)) << "no facts are kept, so nothing is tested";
      std::filesystem::copy_file(facts, saved.path() / name);
    }
  }

  a.start();
  ASSERT_EQ(open_space(a), one);
  ASSERT_EQ(open_space(a, test::founded_spec("test/another")), two);
  const auto lost = named_and_not_claimed(a, one, "k", 337);
  const auto others = data_object(a, 338);
  ASSERT_TRUE(put(a, two, "gone", {ref_to(others)}));
  ASSERT_TRUE(put(a, two, "gone", {}));
  a.stop();
  for (const auto& [space, name] : {std::pair{one, "one"}, std::pair{two, "two"}}) {
    std::filesystem::remove(facts_of(a, space));
    if (with_an_earlier_fact) std::filesystem::copy_file(saved.path() / name, facts_of(a, space));
  }

  a.start();
  ASSERT_EQ(open_space(a, test::founded_spec("test/another")), two);
  ASSERT_EQ(a.dagda_node().spaces()->find(one), nullptr) << "open already, so the sweep does not come before its list";
  collect_beside_a_commit(a, bed.wall);
  EXPECT_TRUE(a.data().has(lost)) << "deleted before its space was opened";
  EXPECT_TRUE(a.data().has(others)) << "gone while a space not opened yet may name it";

  ASSERT_EQ(open_space(a), one);
  collect(a, bed.wall);
  EXPECT_TRUE(a.data().has(lost));
  EXPECT_TRUE(a.claims().retained(RetentionClass::data, lost)) << "the first complete list did not claim it";
  EXPECT_FALSE(a.data().has(others)) << "held once every space has done its list";
  a.stop();
}
TEST(NodeSpaceCollection, WhatAReleasedBuildsHeadNamesStaysUntilItsSpaceHasBeenListed) { a_released_builds_head(false); }
TEST(NodeSpaceCollection, AFactOfAnEarlierHeadDoesNotCallASpaceListed) { a_released_builds_head(true); }

// A copy here that only a space on another node names, its claim never made here. From this node alone it looks like one
// that nobody names, so no wait frees it: the members are asked.
struct Stranded {
  Bed bed;
  ClusterNode& a = bed.cluster.add("a", bed.options());
  ClusterNode& b = bed.cluster.add("b", bed.options());
  heads::SpaceId theirs{};
  heads::SpaceId ours{};

  void open() {
    bed.cluster.start_all();
    ASSERT_TRUE(bed.cluster.converged());
    theirs = open_space(a);
    ASSERT_TRUE(declare(a, theirs));
    ours = open_space(b, test::founded_spec("test/another"));
    ASSERT_TRUE(declare(b, ours));
    ASSERT_EQ(b.dagda_node().spaces()->find(theirs), nullptr);
  }
  // Named by the space `b` does not have. The copy comes to `b` after the commit, and no claim with it.
  store::ObjectId named_there(const std::string& key, uint64_t n) {
    const auto id = data_object(a, n);
    EXPECT_TRUE(put(a, theirs, key, {ref_to(id)}));
    EXPECT_EQ(data_object(b, n), id);
    EXPECT_FALSE(b.claims().retained(RetentionClass::data, id)) << "claimed, so nothing is tested";
    return id;
  }
};

TEST(NodeSpaceCollection, ACopyOnlyASpaceElsewhereNamesOutlivesTheGrace) {
  Stranded at;
  ASSERT_NO_FATAL_FAILURE(at.open());
  const auto named = at.named_there("k", 340);
  collect(at.b, at.bed.wall);
  EXPECT_TRUE(at.b.data().has(named)) << "deleted while a space on another member names it";
  at.b.stop();
  at.a.stop();
}

// What nobody names waits for the same answer, and goes once the member is back and has listed its space.
TEST(NodeSpaceCollection, WithTheMemberThatHasTheSpaceAwayNothingUnclaimedGoes) {
  Stranded at;
  ASSERT_NO_FATAL_FAILURE(at.open());
  const auto named = at.named_there("k", 341);
  const auto unnamed = data_object(at.b, 342);
  at.a.stop();
  collect(at.b, at.bed.wall);
  EXPECT_TRUE(at.b.data().has(named)) << "deleted while the member whose space names it is away";
  EXPECT_TRUE(at.b.data().has(unnamed)) << "deleted while a member that may name it is away";

  at.a.start();
  ASSERT_TRUE(at.bed.cluster.converged());
  ASSERT_EQ(open_space(at.a), at.theirs);
  ASSERT_NO_FATAL_FAILURE(sweep(at.a));
  collect(at.b, at.bed.wall);
  EXPECT_TRUE(at.b.data().has(named));
  EXPECT_FALSE(at.b.data().has(unnamed)) << "kept though every member has answered";
  at.b.stop();
  at.a.stop();
}

TEST(NodeSpaceCollection, WithTheSpaceNotOpenOnItsMemberNothingUnclaimedGoes) {
  Stranded at;
  ASSERT_NO_FATAL_FAILURE(at.open());
  const auto named = at.named_there("k", 343);
  const auto unnamed = data_object(at.b, 344);
  at.a.stop();
  at.a.start();
  ASSERT_TRUE(at.bed.cluster.converged());
  ASSERT_EQ(at.a.dagda_node().spaces()->find(at.theirs), nullptr) << "open already, so nothing is tested";
  collect(at.b, at.bed.wall);
  EXPECT_TRUE(at.b.data().has(named)) << "deleted while the space that names it is not open on its member";
  EXPECT_TRUE(at.b.data().has(unnamed)) << "deleted while a space not open may name it";

  ASSERT_EQ(open_space(at.a), at.theirs);
  ASSERT_NO_FATAL_FAILURE(sweep(at.a));
  collect(at.b, at.bed.wall);
  EXPECT_TRUE(at.b.data().has(named));
  EXPECT_FALSE(at.b.data().has(unnamed)) << "kept though every member has answered";
  at.b.stop();
  at.a.stop();
}

// A member with no space and no owner has claims, holds and puts to answer from: it stops nothing.
TEST(NodeSpaceCollection, WhatNobodyNamesGoesWithAMemberThatHasNoSpace) {
  Stranded at;
  auto& c = at.bed.cluster.add("c", at.bed.options());
  ASSERT_NO_FATAL_FAILURE(at.open());
  const auto named = at.named_there("k", 345);
  const auto unnamed = data_object(at.b, 346);
  collect(at.b, at.bed.wall);
  EXPECT_TRUE(at.b.data().has(named)) << "deleted while a space on another member names it";
  EXPECT_FALSE(at.b.data().has(unnamed)) << "kept though no member names it";
  c.stop();
  at.b.stop();
  at.a.stop();
}

// Old data: a space here claimed the copy and let it go, and the claim of the one elsewhere never got here.
TEST(NodeSpaceCollection, ACopyLetGoHereAndNamedByASpaceElsewhereStays) {
  Stranded at;
  ASSERT_NO_FATAL_FAILURE(at.open());
  at.b.interpose([from = at.a.id()](dannan::net::MessageType type, const dannan::membership::NodeRecord& peer,
                                    const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
    if (peer.id != from || (type != store::message::repeat_claims && type != store::message::retain_objects)) return std::nullopt;
    return dannan::net::Handled::failed(503, "held_back", "no claim reaches this node");
  });
  const auto named = at.named_there("k", 347);
  ASSERT_TRUE(put(at.b, at.ours, "k", {ref_to(named)}));
  ASSERT_TRUE(put(at.b, at.ours, "k", {}));
  ASSERT_NO_FATAL_FAILURE(sweep(at.b));
  ASSERT_TRUE(at.b.claims().released(RetentionClass::data, named)) << "not let go here, so nothing is tested";
  collect(at.b, at.bed.wall);
  EXPECT_TRUE(at.b.data().has(named)) << "deleted while a space on another member names it";
  at.b.stop();
  at.a.stop();
}

// A value names no writer, so a peer's author is proven by that peer's own answer: what the peer
// replaced goes here too, and what it still names stays.
TEST(NodeDeclaredSpaces, WhatAPeerReplacedGoesHereToo) {
  Pair pair;
  ASSERT_NO_FATAL_FAILURE(pair.open());
  const auto dropped = pair.named("k", 47);
  const auto kept = pair.named("kept", 48);
  ASSERT_NO_FATAL_FAILURE(pair.replace("k"));
  collect(pair.b, pair.bed.wall);
  EXPECT_FALSE(pair.b.data().has(dropped));
  EXPECT_TRUE(pair.b.data().has(kept));
}

// A peer that does not answer, as one of an older build does not, proves nothing and what it replaced
// stays; the space is quiet from then on, and it goes once the peer has answered.
TEST(NodeDeclaredSpaces, WhatAPeerReplacedStaysUntilItAnswersForItsAuthor) {
  Pair pair;
  ASSERT_NO_FATAL_FAILURE(pair.open());
  pair.answer(refused);
  const auto dropped = pair.named("k", 51);
  ASSERT_NO_FATAL_FAILURE(pair.replace("k"));
  collect(pair.b, pair.bed.wall);
  EXPECT_TRUE(pair.b.data().has(dropped)) << "released under an author nobody answered for";
  pair.answer({});
  collect(pair.b, pair.bed.wall);
  EXPECT_FALSE(pair.b.data().has(dropped));
}

// An id a peer calls a node's is no space's own, whatever else is said of it.
TEST(NodeDeclaredSpaces, AnAuthorAnsweredForAsANodesIdFreesNothing) {
  Pair pair;
  ASSERT_NO_FATAL_FAILURE(pair.open());
  pair.answer([author = pair.author] {
    return dannan::net::Handled::processed(
        dannan::net::Message{heads::message::Types{}.authors_reply, heads::message::encode_authors({{{author}, author}, {}, {}}), {}});
  });
  const auto dropped = pair.named("k", 52);
  ASSERT_NO_FATAL_FAILURE(pair.replace("k"));
  collect(pair.b, pair.bed.wall);
  EXPECT_TRUE(pair.b.data().has(dropped));
}

// What a peer answered is kept over a restart, so its garbage goes though it answers no more.
TEST(NodeDeclaredSpaces, WhatAPeerAnsweredOfItsAuthorIsKept) {
  Pair pair;
  ASSERT_NO_FATAL_FAILURE(pair.open());
  sweep(pair.b);
  pair.answer(refused);
  pair.b.restart();
  ASSERT_TRUE(pair.bed.cluster.converged());
  ASSERT_EQ(open_space(pair.b), pair.space);
  const auto dropped = pair.named("k", 53);
  ASSERT_NO_FATAL_FAILURE(pair.replace("k"));
  collect(pair.b, pair.bed.wall);
  EXPECT_FALSE(pair.b.data().has(dropped));
}

// Asked, a node answers with the authors it made for the space, and only those, from its own record.
TEST(NodeDeclaredSpaces, ANodeAnswersForTheAuthorsItMade) {
  Pair pair;
  ASSERT_NO_FATAL_FAILURE(pair.open());
  std::optional<dannan::membership::NodeRecord> peer;
  for (const auto& record : pair.b.context().nodes().active())
    if (record.id == pair.a.id()) peer = record;
  ASSERT_TRUE(peer);
  const heads::message::Types types;
  const auto reply = pair.b.context().routes().call_and_wait(*peer, types.get_authors, heads::message::with_space({}, pair.space),
                                                             dannan::sched::FrameType::speculative, call_deadline);
  ASSERT_TRUE(reply.reply.has_value()) << reply.failure;
  ASSERT_EQ(reply.reply->type, types.authors_reply);
  const auto answered = heads::message::decode_authors(reply.reply->payload);
  const auto held = pair.a.dagda_node().spaces()->find(pair.space)->replica().own_authors();
  EXPECT_EQ(answered.authors.own, held.own);
  EXPECT_EQ(answered.authors.node, held.node);
  EXPECT_EQ(answered.authors.own.front(), pair.author);
}

// A CONTROL object repair brought to a node that was away goes there as it goes elsewhere, once no head
// names it. The value alone names it, so no read fetches it and the copy is repair's own.
TEST(NodeDeclaredSpaces, AControlObjectRepairBroughtGoesOnceNothingNamesIt) {
  Bed bed;
  auto options = bed.options(2);
  options.store.write_copies = 1;
  options.store.owed_copies = false;
  options.maintenance.time = &bed.steady;
  auto& a = bed.cluster.add("a", options);
  auto& b = bed.cluster.add("b", options);
  bed.cluster.start_all();
  ASSERT_TRUE(bed.cluster.converged());
  const auto space = open_space(a);
  ASSERT_EQ(open_space(b), space);
  ASSERT_TRUE(declare(a, space));
  b.stop();
  ASSERT_TRUE(bed.cluster.dead_to(a, b.id()));
  const auto index = control_object(a, 90);
  ASSERT_TRUE(put(a, space, "k", {ref_to(index, true)}));

  b.start();
  ASSERT_TRUE(bed.cluster.converged());
  ASSERT_EQ(open_space(b), space);
  ASSERT_FALSE(b.control().has(index)) << "there before any pass, so nothing is tested";
  ASSERT_TRUE(test::wait_until(
      [&] {
        bed.advance(1s);
        (void)b.run_maintenance_once();
        return b.control().has(index);
      },
      30s))
      << "repair never brought it";

  ASSERT_TRUE(put(a, space, "k", {}));
  ASSERT_TRUE(b.api().heads().read(space, HeadRead::converged, call_deadline).finished);
  for (int step = 0; step < 5; ++step) {
    if (step) bed.advance(24h * 11);
    for (int round = 0; round < 2; ++round)
      for (auto* node : {&a, &b}) ASSERT_NO_FATAL_FAILURE(sweep(*node, 1));
  }
  EXPECT_FALSE(a.control().has(index));
  EXPECT_FALSE(b.control().has(index)) << "the copy repair brought is kept for good";
}

// The same for a copy a peer's repair sent: only the holder runs its passes until the copy is there, so
// it is that node's push and not the receiver's own fetch that brought it.
TEST(NodeDeclaredSpaces, AControlObjectAPeersRepairSentGoesOnceNothingNamesIt) {
  Bed bed;
  auto options = bed.options(2);
  options.store.write_copies = 1;
  options.store.owed_copies = false;
  options.maintenance.time = &bed.steady;
  auto& a = bed.cluster.add("a", options);
  auto& b = bed.cluster.add("b", options);
  bed.cluster.start_all();
  ASSERT_TRUE(bed.cluster.converged());
  const auto space = open_space(a);
  ASSERT_EQ(open_space(b), space);
  ASSERT_TRUE(declare(a, space));
  b.stop();
  ASSERT_TRUE(bed.cluster.dead_to(a, b.id()));
  const auto index = control_object(a, 91);
  ASSERT_TRUE(put(a, space, "k", {ref_to(index, true)}));

  b.start();
  ASSERT_TRUE(bed.cluster.converged());
  ASSERT_EQ(open_space(b), space);
  ASSERT_FALSE(b.control().has(index)) << "there before any pass, so nothing is tested";
  ASSERT_TRUE(test::wait_until(
      [&] {
        bed.advance(1s);
        (void)a.run_maintenance_once();
        return b.control().has(index);
      },
      30s))
      << "the holder never sent it";

  ASSERT_TRUE(put(a, space, "k", {}));
  ASSERT_TRUE(b.api().heads().read(space, HeadRead::converged, call_deadline).finished);
  for (int step = 0; step < 5; ++step) {
    if (step) bed.advance(24h * 11);
    for (int round = 0; round < 2; ++round)
      for (auto* node : {&a, &b}) ASSERT_NO_FATAL_FAILURE(sweep(*node, 1));
  }
  EXPECT_FALSE(a.control().has(index));
  EXPECT_FALSE(b.control().has(index)) << "the copy the holder sent is kept for good";
}

// The sooner removal: CONTROL alone, after the retry window and well inside the grace, and only once
// every member has said that nothing there keeps the object.
constexpr auto sooner_window = std::chrono::minutes(5);
ClusterNodeOptions sooner_options(Bed& bed, size_t copies) {
  auto out = bed.options(copies);
  out.garbage_grace = 24h * 30;
  out.maintenance.collector.retry_window = sooner_window;
  // The spaces' CONTROL epoch stands a window of this time, and a removal needs a later one than the first sighting.
  out.maintenance.time = &bed.steady;
  return out;
}

// Past the window several times over on every node in turn, and nowhere near the grace.
void past_the_window(const std::vector<ClusterNode*>& nodes, Bed& bed) {
  for (int step = 0; step < 4; ++step) {
    if (step) bed.advance(sooner_window + 1min);
    for (int round = 0; round < 2; ++round)
      for (auto* node : nodes) ASSERT_NO_FATAL_FAILURE(sweep(*node, 1));
  }
}

// One node, alone: nobody else is there to ask.
struct SoonerAlone {
  Bed bed;
  ClusterNode& a = bed.cluster.add("a", sooner_options(bed, 1));
  heads::SpaceId space{};
  heads::NodeId author{};

  void open(bool declared = true) {
    a.start();
    space = open_space(a);
    const auto dot = declared ? declare(a, space) : put(a, space, "first", {});
    ASSERT_TRUE(dot);
    author = dot.author;
  }
  store::ObjectId replaced(const std::string& key, uint64_t n) {
    const auto id = control_object(a, n);
    EXPECT_TRUE(put(a, space, key, {ref_to(id, true)}));
    EXPECT_TRUE(put(a, space, key, {}));
    return id;
  }
  void pass() { past_the_window({&a}, bed); }
};

// Two nodes that each hold what `a` named and names no longer.
struct SoonerPair {
  Bed bed;
  ClusterNode& a = bed.cluster.add("a", sooner_options(bed, 2));
  ClusterNode& b = bed.cluster.add("b", sooner_options(bed, 2));
  heads::SpaceId space{};
  heads::NodeId author{};

  void open() {
    bed.cluster.start_all();
    ASSERT_TRUE(bed.cluster.converged());
    space = open_space(a);
    ASSERT_EQ(open_space(b), space);
    const auto declared = declare(a, space);
    ASSERT_TRUE(declared);
    author = declared.author;
  }
  store::ObjectId replaced(const std::string& key, uint64_t n) {
    const auto id = control_object(a, n);
    EXPECT_EQ(control_object(b, n), id);
    EXPECT_TRUE(put(a, space, key, {ref_to(id, true)}));
    EXPECT_TRUE(test::wait_until([&] { return b.claims().claims(RetentionClass::control, id).adds.contains(author); }))
        << "the peer's claim never reached this node";
    EXPECT_TRUE(put(a, space, key, {}));
    EXPECT_TRUE(b.api().heads().read(space, HeadRead::converged, call_deadline).finished);
    return id;
  }
  void pass() { past_the_window({&a, &b}, bed); }
};

TEST(NodeDeclaredSpaces, SoonerOnANodeAloneOnlyWhatWasNamedGoesAndOnlyPastTheWindow) {
  SoonerAlone at;
  ASSERT_NO_FATAL_FAILURE(at.open());
  const auto dropped = at.replaced("k", 80);
  const auto never_named = control_object(at.a, 81);
  const auto data = data_object(at.a, 82);
  ASSERT_TRUE(put(at.a, at.space, "d", {ref_to(data)}));
  ASSERT_TRUE(put(at.a, at.space, "d", {}));
  sweep(at.a);
  at.bed.advance(sooner_window - 1min);
  sweep(at.a);
  EXPECT_TRUE(at.a.control().has(dropped)) << "gone inside the window";
  ASSERT_NO_FATAL_FAILURE(at.pass());
  EXPECT_FALSE(at.a.control().has(dropped)) << "waited for the grace";
  EXPECT_TRUE(at.a.control().has(never_named)) << "no claim ever named it";
  EXPECT_TRUE(at.a.data().has(data)) << "the shorter wait is CONTROL's alone";
  at.a.stop();
}

TEST(NodeDeclaredSpaces, SoonerWhatNoMemberKeepsGoesOnEach) {
  SoonerPair at;
  ASSERT_NO_FATAL_FAILURE(at.open());
  const auto dropped = at.replaced("k", 83);
  ASSERT_NO_FATAL_FAILURE(at.pass());
  EXPECT_FALSE(at.a.control().has(dropped));
  EXPECT_FALSE(at.b.control().has(dropped));
}

// Silent as a member of an older build is; once it answers, the object goes.
TEST(NodeDeclaredSpaces, SoonerNothingGoesWhileAMemberDoesNotAnswer) {
  SoonerPair at;
  ASSERT_NO_FATAL_FAILURE(at.open());
  at.b.interpose([](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
    if (type != store::message::unkept_objects) return std::nullopt;
    return refused();
  });
  const auto dropped = at.replaced("k", 84);
  ASSERT_NO_FATAL_FAILURE(at.pass());
  EXPECT_TRUE(at.a.control().has(dropped)) << "gone with a member's answer owed";
  EXPECT_FALSE(at.b.control().has(dropped)) << "the other had every answer, so the window passed";
  at.b.interpose({});
  ASSERT_NO_FATAL_FAILURE(at.pass());
  EXPECT_FALSE(at.a.control().has(dropped));
}

// Forced test 7: the reader is on another member.
TEST(NodeDeclaredSpaces, SoonerAReadersHoldOnAnotherMemberKeepsItHere) {
  SoonerPair at;
  ASSERT_NO_FATAL_FAILURE(at.open());
  const auto read = control_object(at.a, 85);
  ASSERT_EQ(control_object(at.b, 85), read);
  ASSERT_TRUE(put(at.a, at.space, "k", {ref_to(read, true)}));
  ASSERT_TRUE(at.b.api().heads().read(at.space, HeadRead::converged, call_deadline).finished);
  auto* opened = at.b.dagda_node().spaces()->find(at.space);
  auto hold = opened->hold(opened->converged());
  ASSERT_TRUE(hold);
  ASSERT_TRUE(put(at.a, at.space, "k", {}));
  ASSERT_TRUE(at.b.api().heads().read(at.space, HeadRead::converged, call_deadline).finished);
  const auto unread = at.replaced("l", 86);
  ASSERT_NO_FATAL_FAILURE(at.pass());
  EXPECT_FALSE(at.a.control().has(unread)) << "the window never passed, so nothing is tested";
  EXPECT_TRUE(at.a.control().has(read)) << "gone under another member's reader";
  EXPECT_TRUE(at.b.control().has(read));
  hold.reset();
  ASSERT_NO_FATAL_FAILURE(at.pass());
  EXPECT_FALSE(at.a.control().has(read));
  EXPECT_FALSE(at.b.control().has(read));
}

// Forced test 8's last case: the put reached one node, and the other's copy waits for it too.
TEST(NodeDeclaredSpaces, SoonerWhatWasPutAgainOnOneMemberStaysOnBoth) {
  SoonerPair at;
  ASSERT_NO_FATAL_FAILURE(at.open());
  const auto again = at.replaced("k", 87);
  const auto left = at.replaced("l", 88);
  // By the host's own call: only that is on record as a put again.
  ASSERT_TRUE(at.a.api().control().put(again, test::numbered(87)));
  ASSERT_NO_FATAL_FAILURE(at.pass());
  EXPECT_FALSE(at.b.control().has(left)) << "the window never passed, so nothing is tested";
  EXPECT_TRUE(at.a.control().has(again)) << "gone inside the grace of its last put";
  EXPECT_TRUE(at.b.control().has(again)) << "the put was made on the other member";
}

// A put under an open hold on one member: its claim names the space, and the other's copy waits for it too.
TEST(NodeDeclaredSpaces, SoonerAClaimThatNamesItsSpaceOnOneMemberKeepsItOnBoth) {
  SoonerPair at;
  ASSERT_NO_FATAL_FAILURE(at.open());
  const auto claimed = at.replaced("k", 98);
  const auto left = at.replaced("l", 99);
  const contract::PutClaim put_claim{at.space, test::author(9), 1};
  ASSERT_TRUE(at.b.claims().retain_named(RetentionClass::control, {{put_claim.claim(), {claimed}}}).empty());
  ASSERT_NO_FATAL_FAILURE(at.pass());
  EXPECT_FALSE(at.a.control().has(left)) << "the window never passed, so nothing is tested";
  EXPECT_TRUE(at.a.control().has(claimed)) << "gone under another member's open put";
  EXPECT_TRUE(at.b.control().has(claimed));
  const contract::SpaceMark closed{at.space, {}, {{put_claim.author, put_claim.number}}};
  ASSERT_EQ(at.b.claims().release_named(RetentionClass::control, {claimed}, closed), 1u);
  ASSERT_NO_FATAL_FAILURE(at.pass());
  EXPECT_FALSE(at.a.control().has(claimed));
  EXPECT_FALSE(at.b.control().has(claimed));
}

// Forced test 11: replaced before the declaration, it waits the window from the declaring commit.
TEST(NodeDeclaredSpaces, SoonerWhatWasReplacedBeforeTheDeclarationWaitsTheWindowFromIt) {
  SoonerAlone at;
  ASSERT_NO_FATAL_FAILURE(at.open(false));
  const auto dropped = at.replaced("k", 89);
  ASSERT_NO_FATAL_FAILURE(at.pass());
  EXPECT_TRUE(at.a.control().has(dropped)) << "the space has not said that its values say all";
  ASSERT_TRUE(declare(at.a, at.space));
  sweep(at.a);
  at.bed.advance(sooner_window - 1min);
  sweep(at.a);
  EXPECT_TRUE(at.a.control().has(dropped)) << "the window was counted from before the declaration";
  ASSERT_NO_FATAL_FAILURE(at.pass());
  EXPECT_FALSE(at.a.control().has(dropped));
  at.a.stop();
}

// Forced tests 11a and 11b: a commit that failed leaves its claim, which the clock covers only once a later one
// has landed; and a claim under the node's own id may be of any of its spaces.
TEST(NodeDeclaredSpaces, SoonerOnlyAClaimTheHeadsCoverUnderTheSpacesAuthorIsSettled) {
  SoonerAlone at;
  ASSERT_NO_FATAL_FAILURE(at.open());
  const auto failed = control_object(at.a, 90);
  const auto the_nodes = control_object(at.a, 91);
  auto* opened = at.a.dagda_node().spaces()->find(at.space);
  const auto covered = opened->fields(*opened->current()).clock.at(at.author);
  at.a.claims().retain(RetentionClass::control, failed, {at.author, covered + 1});
  at.a.claims().retain(RetentionClass::control, the_nodes, {at.a.id(), 1});
  ASSERT_NO_FATAL_FAILURE(at.pass());
  EXPECT_TRUE(at.a.control().has(failed)) << "its commit may yet land";
  ASSERT_EQ(put(at.a, at.space, "next", {}), (heads::Dot{at.author, covered + 1}));
  ASSERT_NO_FATAL_FAILURE(at.pass());
  EXPECT_FALSE(at.a.control().has(failed));
  EXPECT_TRUE(at.a.control().has(the_nodes)) << "under the node's id, which is no space's own";
  at.a.stop();
}

// Forced test 11c: two heads stand, and one has not covered the claim. A space with several heads ends no commit's
// claim, so what both heads replaced stays as well. What goes while the two stand is only an object whose claim ended
// while a single head stood, before there was a second.
TEST(NodeDeclaredSpaces, SoonerAHeadThatHasNotCoveredTheClaimKeepsIt) {
  SoonerAlone at;
  ASSERT_NO_FATAL_FAILURE(at.open());
  auto* opened = at.a.dagda_node().spaces()->find(at.space);
  auto* exchange = at.a.dagda_node().spaces()->exchange(at.space);
  const auto claimed = [&](const store::ObjectId& id) { return !at.a.claims().claims(RetentionClass::control, id).adds.empty(); };
  const auto before_the_second = at.replaced("j", 94);
  ASSERT_TRUE(exchange->wait_replicated(call_deadline));
  ASSERT_EQ(opened->usable_heads().size(), 1u);
  ASSERT_NO_FATAL_FAILURE(sweep(at.a));
  ASSERT_FALSE(claimed(before_the_second)) << "its claim did not end under the single head";
  ASSERT_TRUE(at.a.control().has(before_the_second)) << "gone before the second head, so the passes are not tested";
  const auto by_both = at.replaced("k", 92);
  const auto by_one = control_object(at.a, 93);
  const auto shared = opened->replica().committed();
  const auto covered = opened->fields(*opened->current()).clock.at(at.author);
  at.a.claims().retain(RetentionClass::control, by_one, {at.author, covered + 1});
  ASSERT_EQ(put(at.a, at.space, "next", {}), (heads::Dot{at.author, covered + 1}));
  auto head = test::neutral_head_from(shared.payload);
  head.clock[test::author(9)] = 1;
  const auto sibling = test::record_of(shared.generation + 1, shared.hash, head);
  ASSERT_TRUE(opened->replica().store_commit(sibling));
  ASSERT_TRUE(opened->accept(heads::Acceptance{sibling.generation, sibling.hash, 1, {at.a.id()}}));
  ASSERT_TRUE(exchange->wait_replicated(call_deadline));
  ASSERT_EQ(opened->usable_heads().size(), 2u) << "one head, so nothing is tested";
  ASSERT_TRUE(claimed(by_both) && claimed(by_one)) << "a claim ended before the second head, so nothing is tested";
  ASSERT_NO_FATAL_FAILURE(at.pass());
  ASSERT_EQ(opened->usable_heads().size(), 2u) << "the heads were merged, so nothing is tested";
  EXPECT_FALSE(at.a.control().has(before_the_second)) << "nothing was collected, so nothing is tested";
  EXPECT_TRUE(claimed(by_both) && claimed(by_one)) << "a claim ended while two heads stood";
  EXPECT_TRUE(at.a.control().has(by_both)) << "gone while two heads stood";
  EXPECT_TRUE(at.a.control().has(by_one)) << "gone under a head that has not covered its claim";
  at.a.stop();
}

// One key read at `head`, or at the space as it is now.
HeadLookup<test::NeutralItem> looked_up(ClusterNode& node, const heads::SpaceId& space, std::optional<heads::HeadIdentity> head, const std::string& key) {
  static const auto tree = test::neutral_tree();
  auto answer = std::make_shared<std::promise<HeadLookup<test::NeutralItem>>>();
  auto ready = answer->get_future();
  node.api().heads().lookup(tree, space, head, key, call_deadline, node.context().time().executor(),
                            [answer](HeadLookup<test::NeutralItem> read) { answer->set_value(std::move(read)); });
  return ready.get();
}
// Takes the root of the tree the space reads now from this node's disk, once no commit's claims are still being made:
// making them writes the root again.
void lose_the_root(ClusterNode& node, const heads::SpaceId& space) {
  ASSERT_TRUE(node.dagda_node().spaces()->exchange(space)->wait_replicated(call_deadline));
  const auto* opened = node.dagda_node().spaces()->find(space);
  ASSERT_TRUE(node.control().remove(*opened->fields(*opened->current()).root));
}

// LDC's condition on the sooner removal: a reader at an older value past the window is told that it is gone and to
// read again, never that a key is absent; and reading again answers.
TEST(NodeDeclaredSpaces, SoonerAReaderAtAHeadLetGoIsToldToReadAgain) {
  SoonerAlone at;
  ASSERT_NO_FATAL_FAILURE(at.open());
  ASSERT_TRUE(put(at.a, at.space, "k", {}));
  const auto before = head_now(at.a, at.space);
  ASSERT_TRUE(looked_up(at.a, at.space, before, "k").finished);
  ASSERT_TRUE(put(at.a, at.space, "l", {}));
  ASSERT_NO_FATAL_FAILURE(at.pass());
  const auto gone = looked_up(at.a, at.space, before, "k");
  EXPECT_FALSE(gone.finished);
  EXPECT_TRUE(gone.read_again) << gone.why;
  EXPECT_NE(gone.why.find("read again"), std::string::npos) << gone.why;
  const auto again = looked_up(at.a, at.space, std::nullopt, "k");
  EXPECT_TRUE(again.finished) << again.why;
  EXPECT_TRUE(again.value);
  EXPECT_FALSE(again.read_again);
  at.a.stop();
}

// Stops the repeat of a commit's claims as it is about to write one object on one node.
class RepeatGate {
 public:
  // Declared after the nodes: however the test ends, the repeat is let go before they stop.
  struct Opener {
    RepeatGate& gate;
    ~Opener() { gate.open(); }
  };
  std::function<void(const dannan::identity::NodeId&, const store::ObjectId&)> hook() {
    return [this](const dannan::identity::NodeId& target, const store::ObjectId& id) {
      std::unique_lock lock(_mutex);
      if (!_at || *_at != std::pair{target, id}) return;
      _reached = true;
      _changed.wait(lock, [&] { return !_at; });
    };
  }
  void shut(const dannan::identity::NodeId& target, const store::ObjectId& id) {
    std::lock_guard lock(_mutex);
    _at = {target, id};
    _reached = false;
  }
  bool reached() {
    std::lock_guard lock(_mutex);
    return _reached;
  }
  void open() {
    {
      std::lock_guard lock(_mutex);
      _at.reset();
    }
    _changed.notify_all();
  }

 private:
  std::mutex _mutex;
  std::condition_variable _changed;
  std::optional<std::pair<dannan::identity::NodeId, store::ObjectId>> _at;
  bool _reached = false;
};

// A commit is answered before its claims are repeated on every member. A repeat that lands after the object's claim
// ended and the object was removed never brings it back: here first. A repeat that leaves this node out never
// reaches the gate, and is done.
TEST(NodeDeclaredSpaces, ALateRepeatOfAClaimDoesNotBringBackWhatWasRemovedHere) {
  RepeatGate gate;
  Bed bed;
  auto options = bed.options();
  options.store.claim_repeat_trace = gate.hook();
  auto& a = bed.cluster.add("a", std::move(options));
  const RepeatGate::Opener opener{gate};
  a.start();
  const auto space = open_space(a);
  ASSERT_TRUE(declare(a, space));
  auto* exchange = a.dagda_node().spaces()->exchange(space);
  const auto id = control_object(a, 95);
  gate.shut(a.id(), id);
  ASSERT_TRUE(put(a, space, "k", {ref_to(id, true)}));
  ASSERT_TRUE(test::wait_until([&] { return gate.reached() || exchange->wait_replicated(0ms); }));
  ASSERT_TRUE(put(a, space, "k", {}));
  ASSERT_NO_FATAL_FAILURE(collect(a, bed.wall));
  ASSERT_FALSE(a.control().has(id)) << "not collected, so nothing is tested";
  gate.open();
  ASSERT_TRUE(exchange->wait_replicated(call_deadline));
  EXPECT_FALSE(a.control().has(id)) << "brought back by the repeat of a claim that is over";
  a.stop();
}

// The same on another member, which removed its copy while the node that repeats the claim still holds one.
TEST(NodeDeclaredSpaces, ALateRepeatOfAClaimDoesNotBringBackWhatAMemberRemoved) {
  RepeatGate gate;
  Bed bed;
  auto options = bed.options(2);
  options.store.claim_repeat_trace = gate.hook();
  auto& a = bed.cluster.add("a", std::move(options));
  auto& b = bed.cluster.add("b", bed.options(2));
  const RepeatGate::Opener opener{gate};
  bed.cluster.start_all();
  ASSERT_TRUE(bed.cluster.converged());
  const auto space = open_space(a);
  ASSERT_EQ(open_space(b), space);
  ASSERT_TRUE(declare(a, space));
  auto* exchange = a.dagda_node().spaces()->exchange(space);
  const auto id = control_object(a, 96);
  ASSERT_TRUE(put(a, space, "first", {ref_to(id, true)}));
  ASSERT_TRUE(exchange->wait_replicated(call_deadline));
  ASSERT_TRUE(b.control().has(id) && b.claims().retained(RetentionClass::control, id)) << "never claimed there, so nothing is tested";

  gate.shut(b.id(), id);
  ASSERT_TRUE(put(a, space, "second", {ref_to(id, true)}));
  ASSERT_TRUE(test::wait_until([&] { return gate.reached(); })) << "the repeat never went to the member";
  ASSERT_TRUE(put(a, space, "first", {}));
  ASSERT_TRUE(put(a, space, "second", {}));
  const auto last = accepted_head(a, space);
  ASSERT_TRUE(test::wait_until([&] { return accepted_head(b, space) == last; }));
  ASSERT_NO_FATAL_FAILURE(collect(b, bed.wall));
  ASSERT_FALSE(b.control().has(id)) << "not collected there, so nothing is tested";
  ASSERT_TRUE(a.control().has(id)) << "nothing left to send, so nothing is tested";
  gate.open();
  ASSERT_TRUE(exchange->wait_replicated(call_deadline));
  EXPECT_FALSE(b.control().has(id)) << "brought back by the repeat of a claim that is over";
  a.stop();
  b.stop();
}

// Two nodes with one declared space on both, `a` repeating its commits' claims through the gate.
struct RepeatPair {
  RepeatGate gate;
  Bed bed;
  ClusterNode& a = bed.cluster.add("a", gated());
  ClusterNode& b = bed.cluster.add("b", bed.options(2));
  const RepeatGate::Opener opener{gate};
  heads::SpaceId space;

  ClusterNodeOptions gated() {
    auto out = bed.options(2);
    out.store.claim_repeat_trace = gate.hook();
    return out;
  }
  // Whether `b` learns of `a`'s generation by notice alone: an advert travels with the roster, which no hook refuses.
  bool by_notice_alone = false;
  heads::SpaceId open(const std::string& name) {
    auto at_a = test::founded_spec(name);
    if (by_notice_alone) at_a.generation_advert = "test/heard-by-nobody";
    // `b` first: `a` then never finds it without the space, which only an advert would undo.
    const auto id = open_space(b, test::founded_spec(name));
    EXPECT_EQ(open_space(a, std::move(at_a)), id);
    EXPECT_TRUE(declare(a, id));
    return id;
  }
  void start() {
    bed.cluster.start_all();
    ASSERT_TRUE(bed.cluster.converged());
    space = open(space_name);
  }
  // Names the object in a commit whose claim lands on `b`: a node with no owner collects only what was once claimed there.
  void claim_on_b(const store::ObjectId& id) {
    ASSERT_TRUE(put(a, space, "first", {ref_to(id)}));
    ASSERT_TRUE(repeated(space));
    ASSERT_TRUE(b_follows(space));
    ASSERT_TRUE(b.data().has(id) && b.claims().retained(RetentionClass::data, id)) << "never claimed there, so nothing is tested";
  }
  // The first pass of the owed lanes walks every member it founds the record with, naming every claim. Until then
  // nobody is on record as behind, so that alone does not say the walk is over.
  bool founding_walk_ended() {
    return test::wait_until(
        [&] {
          const auto lines = a.log().lines();
          return std::any_of(lines.begin(), lines.end(), [](const auto& line) { return line.find("every claim made here is made on") != std::string::npos; });
        },
        60s);
  }
  bool repeated(const heads::SpaceId& id) { return a.dagda_node().spaces()->exchange(id)->wait_replicated(call_deadline); }
  // Repair finds a member short over as many passes as its survey takes.
  bool repairs_until(const std::function<bool()>& done) {
    return test::wait_until(
        [&] {
          (void)a.run_maintenance_once();
          return done();
        },
        90s);
  }
  bool b_follows(const heads::SpaceId& id) {
    const auto last = accepted_head(a, id);
    return test::wait_until([&] { return accepted_head(b, id) == last; });
  }
};

// The same for DATA: found on fewer nodes than a write must reach, the object is placed again, and that placing
// asks nothing of the member that let it go.
TEST(NodeDeclaredSpaces, ALateRepeatOfAClaimDoesNotPlaceAgainTheDataAMemberRemoved) {
  RepeatPair at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  const auto id = data_object(at.a, 97);
  ASSERT_EQ(data_object(at.b, 97), id);
  ASSERT_NO_FATAL_FAILURE(at.claim_on_b(id));
  at.gate.shut(at.b.id(), id);
  ASSERT_TRUE(put(at.a, at.space, "k", {ref_to(id)}));
  ASSERT_TRUE(test::wait_until([&] { return at.gate.reached(); })) << "the repeat never went to the member";
  ASSERT_TRUE(put(at.a, at.space, "first", {}));
  ASSERT_TRUE(put(at.a, at.space, "k", {}));
  ASSERT_TRUE(at.b_follows(at.space));
  ASSERT_NO_FATAL_FAILURE(collect(at.b, at.bed.wall));
  ASSERT_FALSE(at.b.data().has(id)) << "not collected there, so nothing is tested";
  ASSERT_TRUE(at.a.data().has(id)) << "nothing left to send, so nothing is tested";
  at.gate.open();
  ASSERT_TRUE(at.repeated(at.space));
  EXPECT_FALSE(at.b.data().has(id)) << "placed again by the repeat of a claim that is over";
  at.a.stop();
  at.b.stop();
}

// No head reaches `node` from `source`: neither offered to it, nor answered when it asks. What `also` picks is
// refused at `node` besides, and what `also_at_source` picks at `source`.
void keep_heads_from(ClusterNode& node, ClusterNode& source, std::function<bool(const dannan::net::Message&)> also = {},
                     std::function<bool(const dannan::net::Message&)> also_at_source = {}) {
  const auto& numbers = source.options().exchange.types;
  const std::set<dannan::net::MessageType> offers{numbers.put_history_entry, numbers.put_commit, numbers.accept_commit, numbers.notice};
  const std::set<dannan::net::MessageType> reads{numbers.get_heads,    numbers.get_committed,     numbers.get_current,
                                                 numbers.get_identity, numbers.get_history_entry, numbers.get_history_record};
  const auto refused = [] { return dannan::net::Handled::failed(503, "held_back", "no head reaches this node"); };
  node.interpose(
      [=](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message& message) -> std::optional<dannan::net::Handled> {
        return offers.contains(type) || (also && also(message)) ? std::optional(refused()) : std::nullopt;
      });
  source.interpose([=, id = node.id()](dannan::net::MessageType type, const dannan::membership::NodeRecord& peer,
                                       const dannan::net::Message& message) -> std::optional<dannan::net::Handled> {
    const bool kept = (peer.id == id && reads.contains(type)) || (also_at_source && also_at_source(message));
    return kept ? std::optional(refused()) : std::nullopt;
  });
}

// A claim on `id`, or a copy of it, from whatever path: a commit's repeat, a copy placed earlier, the walk, repair.
bool brings(const dannan::net::Message& message, const store::ObjectId& id) {
  if (message.type == store::message::repeat_claims || message.type == store::message::repeat_object) {
    const auto repeat = store::message::decode_repeat(message.payload);
    return std::any_of(repeat.claims.begin(), repeat.claims.end(),
                       [&](const auto& claim) { return std::find(claim.ids.begin(), claim.ids.end(), id) != claim.ids.end(); });
  }
  if (message.type == store::message::retain_objects) {
    const auto ids = store::message::decode_retain(message.payload).ids;
    return std::find(ids.begin(), ids.end(), id) != ids.end();
  }
  if (message.type != store::message::put_object && message.type != store::message::put_object_deferred) return false;
  return store::message::decode_object(message.payload).id == id;
}

// A caller's delete that reaches `node` alone, as when the deleting node stops before the rest.
std::optional<store::RemoveState> delete_on(ClusterNode& asker, ClusterNode& node, const store::ObjectId& id, const contract::RetentionClock& observed,
                                            std::string* why = nullptr) {
  const store::message::WritePrincipal writer{{dannan::contract::Principal::Kind::node, dannan::identity::to_string(asker.id())}, "test"};
  for (const auto& record : asker.context().nodes().active()) {
    if (record.id != node.id()) continue;
    const auto outcome =
        asker.context().routes().call_and_wait(record, store::message::remove_objects, store::message::encode_remove({observed, {id}, writer, call_deadline}),
                                               dannan::sched::FrameType::loader, call_deadline);
    if (!outcome.reply || outcome.reply->type != store::message::remove_objects_reply) return std::nullopt;
    const auto removal = store::message::decode_removal(outcome.reply->payload);
    if (removal.refused || removal.objects.size() != 1) return std::nullopt;
    if (why) *why = removal.why;
    return removal.objects.front().state;
  }
  return std::nullopt;
}

// A caller's delete that arrives before the heads: the member has accepted neither the commit that named the
// object nor the one that dropped it, and holds no claim on it yet, so its heads cannot say that the claim is
// over. Only what the delete itself leaves there can.
struct DeleteBeforeItsHead : RepeatPair {
  store::ObjectId id;
  heads::Dot named;
  heads::HeadIdentity before;
  // Until the delete is made there, the member takes no claim and no copy of the object: the repeat is not the
  // only path that brings one, and the others do not pass the gate.
  std::shared_ptr<std::atomic<bool>> held_back = std::make_shared<std::atomic<bool>>(true);

  DeleteBeforeItsHead() { by_notice_alone = true; }
  void stop_the_repeat(int n) {
    ASSERT_NO_FATAL_FAILURE(start());
    id = data_object(a, n);
    ASSERT_EQ(data_object(b, n), id);
    ASSERT_TRUE(repeated(space));
    ASSERT_TRUE(b_follows(space));
    ASSERT_NO_FATAL_FAILURE(sweep(b));
    before = accepted_head(b, space);
    keep_heads_from(b, a, [held = held_back, what = id](const dannan::net::Message& message) { return held->load() && brings(message, what); });
    gate.shut(b.id(), id);
    named = put(a, space, "k", {ref_to(id)});
    ASSERT_TRUE(named);
    ASSERT_TRUE(test::wait_until([&] { return gate.reached(); })) << "the repeat never went to the member";
    ASSERT_TRUE(put(a, space, "k", {}));
    ASSERT_FALSE(b.claims().retained(RetentionClass::data, id)) << "claimed there already, which is another case";
  }
  // The delete, then two collection steps, which forget a record that nothing keeps.
  void delete_there(store::RemoveState expected) {
    std::string why;
    ASSERT_EQ(delete_on(a, b, id, {{named.author, named.sequence}}, &why), expected) << why;
    ledger::PassDue due;
    due.garbage_due = true;
    due.gc_due = true;
    for (int pass = 0; pass < 2; ++pass) (void)b.dagda_node().collector()->pass(due);
    ASSERT_EQ(accepted_head(b, space), before) << "a head reached the member, so nothing is tested";
    ASSERT_FALSE(b.data().has(id));
    ASSERT_TRUE(a.data().has(id)) << "nothing left to send, so nothing is tested";
    held_back->store(false);
  }
  void expect_it_stays_away() {
    gate.open();
    ASSERT_TRUE(repeated(space));
    EXPECT_FALSE(b.data().has(id)) << "placed there by the repeat of a claim that a delete ended";
    EXPECT_FALSE(b.claims().retained(RetentionClass::data, id)) << "claimed under a number that a delete ended";
    a.stop();
    b.stop();
  }
};

TEST(NodeDeclaredSpaces, ALateRepeatOfAClaimDoesNotBringBackWhatADeleteRemovedBeforeItsHeadCame) {
  DeleteBeforeItsHead at;
  ASSERT_NO_FATAL_FAILURE(at.stop_the_repeat(100));
  ASSERT_NO_FATAL_FAILURE(at.delete_there(store::RemoveState::removed));
  at.expect_it_stays_away();
}

// The delete comes before the object itself, so it removes nothing there: it ends the claim all the same.
TEST(NodeDeclaredSpaces, ALateRepeatOfAClaimDoesNotBringWhatADeleteNamedBeforeTheObjectCame) {
  DeleteBeforeItsHead at;
  ASSERT_NO_FATAL_FAILURE(at.stop_the_repeat(101));
  ASSERT_TRUE(at.b.data().remove(at.id));
  ASSERT_NO_FATAL_FAILURE(at.delete_there(store::RemoveState::absent));
  at.expect_it_stays_away();
}

// A member whose heads are past a claim that another node still stands by: `b` followed the commit that named the
// object, dropped it in its own and collected it, and `a` has not heard of that. The claim `a` owes `b` is over
// there, and reaches it by none of the paths that repeat it later: neither the walk of a member behind, nor the
// claim that follows a copy placed on it.
struct MemberPastTheClaim : RepeatPair {
  store::ObjectId id;
  std::shared_ptr<std::atomic<bool>> held_back = std::make_shared<std::atomic<bool>>(true);
  std::shared_ptr<std::atomic<int>> brought = std::make_shared<std::atomic<int>>(0);

  MemberPastTheClaim() { a.options().store.owed_retry = 1s; }
  bool b_is_behind() { return !a.store().claims_owed().behind.empty(); }
  bool nobody_behind() {
    return test::wait_until([&] { return !b_is_behind(); });
  }
  void collected_there(int n) {
    ASSERT_NO_FATAL_FAILURE(start());
    id = data_object(a, n);
    ASSERT_EQ(data_object(b, n), id);
    ASSERT_NO_FATAL_FAILURE(claim_on_b(id));
    ASSERT_TRUE(founding_walk_ended());
    ASSERT_TRUE(nobody_behind());
    keep_heads_from(a, b, {}, [held = held_back, count = brought, what = id](const dannan::net::Message& message) {
      if (!brings(message, what)) return false;
      if (!held->load()) count->fetch_add(1);
      return held->load();
    });
    ASSERT_TRUE(put(a, space, "k", {ref_to(id)}));
    ASSERT_TRUE(b_follows(space));
    ASSERT_TRUE(test::wait_until([&] { return b_is_behind(); })) << "the claim is not owed, so nothing is tested";
    ASSERT_TRUE(put(b, space, "first", {}));
    ASSERT_TRUE(put(b, space, "k", {}));
    ASSERT_NO_FATAL_FAILURE(collect_beside_a_commit(b, bed.wall));
    ASSERT_FALSE(b.data().has(id)) << "not collected there, so nothing is tested";
    ASSERT_TRUE(a.claims().retained(RetentionClass::data, id)) << "a has heard of the release, so nothing is tested";
  }
  void stop() {
    a.stop();
    b.stop();
  }
};

// The bytes are put there again by somebody else, under no claim: the walk finds the object, and must not claim it
// under a number the member's heads are past, which no later head there would release.
TEST(NodeDeclaredSpaces, TheWalkOfAMemberBehindMakesNoClaimItsHeadsArePast) {
  MemberPastTheClaim at;
  ASSERT_NO_FATAL_FAILURE(at.collected_there(103));
  ASSERT_EQ(data_object(at.b, 103), at.id);
  at.held_back->store(false);
  ASSERT_TRUE(at.nobody_behind()) << "never walked to the end";
  EXPECT_FALSE(at.b.claims().retained(RetentionClass::data, at.id)) << "claimed by the walk under a claim that is over there";
  at.stop();
}

// Repair finds the member short of the object and sends it: neither the copy nor its claim is due there.
TEST(NodeDeclaredSpaces, ACopyRepairPlacesIsNotClaimedWhereTheHeadsArePastItsClaim) {
  MemberPastTheClaim at;
  ASSERT_NO_FATAL_FAILURE(at.collected_there(104));
  at.held_back->store(false);
  ASSERT_TRUE(at.nobody_behind()) << "never walked to the end, so the walk may claim the copy and not its placing";
  at.brought->store(0);
  ASSERT_TRUE(at.repairs_until([&] { return at.brought->load() > 0; })) << "repair sent the member nothing, so nothing is tested";
  ASSERT_TRUE(at.nobody_behind()) << "the claim of the placed copy was never settled";
  EXPECT_FALSE(at.b.claims().retained(RetentionClass::data, at.id)) << "claimed under a claim that is over there";
  EXPECT_FALSE(at.b.data().has(at.id)) << "brought back where its heads let it go";
  at.stop();
}

// A copy recorded as owed goes with its claims, and the member calls each of them over: it is owed no copy, so the
// debt ends there instead of being tried for ever. The writer starts again first, since a write's own ticket brings its
// copy whatever became of older claims.
TEST(NodeDeclaredSpaces, AnOwedCopyWhoseClaimsAreOverThereClosesItsDebtAndBringsNothing) {
  MemberPastTheClaim at;
  ASSERT_NO_FATAL_FAILURE(at.collected_there(136));
  store::WriteOptions durable;
  durable.ack_level = store::Durability::durable;
  (void)at.a.store().write(at.id, test::numbered(136), durable);
  at.a.restart();
  ASSERT_TRUE(at.bed.cluster.converged());
  ASSERT_EQ(at.a.store().owed_count(), 1u) << "no copy is owed, so nothing is tested";
  ASSERT_FALSE(at.b.data().has(at.id));
  const auto sent = at.b.calls_of(store::message::repeat_object);
  at.held_back->store(false);
  EXPECT_TRUE(test::wait_until([&] { return at.a.store().owed_count() == 0; })) << "a copy nobody is owed is tried for ever";
  EXPECT_GT(at.b.calls_of(store::message::repeat_object), sent) << "the debt ended and the member was never asked";
  EXPECT_FALSE(at.b.data().has(at.id)) << "brought back where its heads let it go";
  EXPECT_FALSE(at.b.claims().retained(RetentionClass::data, at.id)) << "claimed under a claim that is over there";
  at.stop();
}

// The prompt copy of a local write, of an object whose claims are all over at the one member that lacks it, is no
// failure and is not tried again. The copies go one at a time, so once a second object's has landed the first is settled.
TEST(NodeDeclaredSpaces, APromptCopyWhoseClaimsAreOverThereIsNotTriedAgain) {
  MemberPastTheClaim at;
  ASSERT_NO_FATAL_FAILURE(at.collected_there(138));
  at.held_back->store(false);
  ASSERT_TRUE(at.nobody_behind());
  at.brought->store(0);
  const auto before = at.a.store().prompt_replication_stats();
  ASSERT_TRUE(at.a.store().put_here(at.id, test::numbered(138), dannan::sched::FrameType::foreground));
  const auto other = test::numbered(139);
  ASSERT_TRUE(at.a.store().put_here(store::object_id(other), other, dannan::sched::FrameType::foreground));
  ASSERT_TRUE(test::wait_until([&] { return at.a.store().prompt_replication_stats().copies == before.copies + 1; }));
  EXPECT_TRUE(at.b.data().has(store::object_id(other)));
  EXPECT_EQ(at.brought->load(), 1) << "the prompt copy was not sent once";
  EXPECT_EQ(at.a.store().prompt_replication_stats().failures, before.failures) << "a copy nobody is owed is tried again";
  EXPECT_FALSE(at.b.data().has(at.id)) << "brought back where its heads let it go";
  at.stop();
}

// Repair's push of a CONTROL object whose claims are all over at the member: neither taken there nor refused.
TEST(NodeDeclaredSpaces, AControlCopyWhoseClaimsAreOverThereIsNotCountedRefused) {
  RepeatPair at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  const auto id = control_object(at.a, 140);
  ASSERT_TRUE(put(at.a, at.space, "k", {ref_to(id, true)}));
  ASSERT_TRUE(at.repeated(at.space));
  ASSERT_TRUE(at.b_follows(at.space));
  ASSERT_TRUE(at.b.control().has(id) && at.b.claims().retained(RetentionClass::control, id)) << "never claimed there, so nothing is tested";
  keep_heads_from(at.a, at.b);
  ASSERT_TRUE(put(at.b, at.space, "k", {}));
  ASSERT_NO_FATAL_FAILURE(collect_beside_a_commit(at.b, at.bed.wall));
  ASSERT_FALSE(at.b.control().has(id)) << "not collected there, so nothing is tested";
  ASSERT_TRUE(at.a.control().has(id) && at.a.claims().retained(RetentionClass::control, id)) << "a has heard of the release, so nothing is tested";
  const auto sent = at.b.calls_of(store::message::repeat_claims);
  std::optional<store::ControlPush> pushed;
  for (const auto& member : at.a.context().nodes().active())
    if (member.id == at.b.id()) pushed = at.a.store().push_control_to(member, std::vector{id}, 1 << 20, call_deadline);
  ASSERT_TRUE(pushed);
  EXPECT_TRUE(pushed->answered);
  EXPECT_GT(at.b.calls_of(store::message::repeat_claims), sent) << "nothing was sent, so nothing is tested";
  EXPECT_EQ(pushed->objects_sent, 0u);
  EXPECT_TRUE(pushed->refused.empty()) << "a copy nobody is owed is counted as refused";
  EXPECT_FALSE(at.b.control().has(id)) << "brought back where its heads let it go";
  EXPECT_FALSE(at.b.claims().retained(RetentionClass::control, id)) << "claimed under a claim that is over there";
  at.a.stop();
  at.b.stop();
}

// The claims that went with a copy are made: the member is not sent them again once it has landed. One made here while
// the copy was on its way is sent, and it alone: it shows that the copy was settled, which no figure of what is owed does.
TEST(NodeDeclaredSpaces, TheClaimsMadeWithAPlacedCopyAreNotSentAgain) {
  RepeatPair at;
  at.a.options().store.owed_retry = 1s;
  ASSERT_NO_FATAL_FAILURE(at.start());
  const auto id = data_object(at.a, 137);
  ASSERT_EQ(data_object(at.b, 137), id);
  const auto named = put(at.a, at.space, "k", {ref_to(id)});
  ASSERT_TRUE(named);
  ASSERT_TRUE(at.repeated(at.space));
  ASSERT_TRUE(at.b_follows(at.space));
  const auto nobody_behind = [&] { return test::wait_until([&] { return at.a.store().claims_owed().behind.empty(); }); };
  ASSERT_TRUE(at.founding_walk_ended());
  ASSERT_TRUE(nobody_behind());
  ASSERT_TRUE(at.b.data().remove(id));
  const auto copies = at.b.calls_of(store::message::repeat_object);
  contract::RetentionDot meanwhile{{}, 1};
  meanwhile.origin.bytes[0] = 0x89;
  // Only claims on this object: repair sends CONTROL copies by the same message.
  struct After {
    std::atomic<bool> claimed{false}, sent{false}, again{false};
  };
  const auto after = std::make_shared<After>();
  at.b.interpose([after, id, meanwhile, &a = at.a](dannan::net::MessageType type, const dannan::membership::NodeRecord&,
                                                   const dannan::net::Message& message) -> std::optional<dannan::net::Handled> {
    if (!brings(message, id)) return std::nullopt;
    if (type == store::message::repeat_object) {
      if (!after->claimed.exchange(true)) a.claims().retain(RetentionClass::data, id, meanwhile);
    } else if (type == store::message::repeat_claims) {
      bool sent = false;
      for (const auto& claim : store::message::decode_repeat(message.payload).claims) {
        if (std::find(claim.ids.begin(), claim.ids.end(), id) == claim.ids.end()) continue;
        if (claim.dot == meanwhile)
          sent = true;
        else
          after->again = true;
      }
      if (sent) after->sent = true;
    }
    return std::nullopt;
  });
  ASSERT_TRUE(at.repairs_until([&] { return at.b.data().has(id); })) << "repair sent the member nothing, so nothing is tested";
  ASSERT_TRUE(test::wait_until([&] { return after->sent.load(); })) << "the claim made meanwhile never followed the copy";
  EXPECT_EQ(at.b.calls_of(store::message::repeat_object), copies + 1);
  EXPECT_FALSE(after->again.load()) << "claims the copy brought were sent a second time";
  EXPECT_TRUE(at.b.claims().claims(RetentionClass::data, id).adds.contains(named.author));
  at.a.stop();
  at.b.stop();
}

// The operator sees the deletes recorded on a member: how many, how many past the grace, and since when. One that names
// a commit the member's heads have not come to stays until they have and a listing there has read them.
TEST(NodeDeclaredSpaces, TheDeletesAMemberKeepsOnRecordShowInItsStatusUntilAListingCoversThem) {
  RepeatPair at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  const auto figure = [&](const std::string& name) {
    at.b.dagda_node().publish_status();
    const auto snapshot = at.b.context().status().snapshot();
    const auto found = snapshot.values.find("dagda.store." + name);
    if (found == snapshot.values.end()) {
      ADD_FAILURE() << name << " not published";
      return uint64_t{0};
    }
    return std::get<uint64_t>(found->second);
  };
  const auto last = put(at.a, at.space, "k", {});
  ASSERT_TRUE(last);
  ASSERT_TRUE(at.b_follows(at.space));
  ASSERT_NO_FATAL_FAILURE(sweep(at.b));
  EXPECT_EQ(figure("delete_records"), 0u);
  EXPECT_EQ(figure("delete_records_past_grace"), 0u);
  EXPECT_EQ(figure("delete_records_oldest_ms"), 0u);

  const auto noted = at.bed.wall.unix_ms();
  ASSERT_TRUE(delete_on(at.a, at.b, store::object_id(test::numbered(141)), {{last.author, last.sequence + 1}}));
  ASSERT_NO_FATAL_FAILURE(sweep(at.b));
  EXPECT_EQ(figure("delete_records"), 1u);
  EXPECT_EQ(figure("delete_records_past_grace"), 0u);
  EXPECT_EQ(figure("delete_records_oldest_ms"), static_cast<uint64_t>(noted));
  at.bed.wall.advance(2min);
  ASSERT_NO_FATAL_FAILURE(sweep(at.b));
  EXPECT_EQ(figure("delete_records"), 1u) << "ended by time alone";
  EXPECT_EQ(figure("delete_records_past_grace"), 1u);

  const auto next = put(at.a, at.space, "k", {});
  ASSERT_TRUE(next);
  ASSERT_EQ(next.author, last.author);
  ASSERT_GT(next.sequence, last.sequence);
  ASSERT_TRUE(at.b_follows(at.space));
  ASSERT_NO_FATAL_FAILURE(sweep(at.b));
  EXPECT_EQ(figure("delete_records"), 0u) << "a listing covers it";
  EXPECT_EQ(figure("delete_records_past_grace"), 0u);
  EXPECT_EQ(figure("delete_records_oldest_ms"), 0u);
  at.a.stop();
  at.b.stop();
}

// A delete ends only the claims its clock covers. A later commit names the object again while no listing there
// covers what the delete left: it is owed under its own number, and paid.
TEST(NodeDeclaredSpaces, ALaterCommitIsStillPaidWhereADeleteCameBeforeItsHead) {
  DeleteBeforeItsHead at;
  ASSERT_NO_FATAL_FAILURE(at.stop_the_repeat(102));
  ASSERT_NO_FATAL_FAILURE(at.delete_there(store::RemoveState::removed));
  const auto again = put(at.a, at.space, "k", {ref_to(at.id)});
  ASSERT_TRUE(again);
  at.gate.open();
  ASSERT_TRUE(at.repeated(at.space));
  ASSERT_EQ(accepted_head(at.b, at.space), at.before) << "a head reached the member, so nothing is tested";
  EXPECT_TRUE(at.b.data().has(at.id)) << "the later commit's copy was never paid";
  const auto claims = at.b.claims().claims(RetentionClass::data, at.id).adds;
  const auto by_a = claims.find(again.author);
  ASSERT_NE(by_a, claims.end()) << "no claim under the later commit";
  EXPECT_GE(by_a->second, again.sequence) << "claimed under the number that a delete ended";
  at.a.stop();
  at.b.stop();
}

// A caller's delete held on its way into a member while the object it names is put again there. Its clock covers
// every claim the object had, and the member's published inventory names the object nowhere: only what the new put
// leaves there can keep the copy. `late`, the delete is worked off after its sender stopped waiting; otherwise the
// sender still waits, and the two messages only changed places.
struct DeleteAcrossAPut : RepeatPair {
  std::vector<uint8_t> bytes = test::numbered(110);
  store::ObjectId id;
  // Named by the same delete and never put again. A delete removes in the order of the ids, and this one is the
  // later: once it is gone, what becomes of the other is decided.
  store::ObjectId marker;
  std::shared_ptr<dannan::test::Gate> in_flight = std::make_shared<dannan::test::Gate>();

  void cross(bool claimed, bool late) {
    ASSERT_NO_FATAL_FAILURE(start());
    auto other = test::numbered(111);
    if (store::object_id(other) < store::object_id(bytes)) std::swap(bytes, other);
    id = store::object_id(bytes);
    marker = store::object_id(other);
    for (auto* node : {&a, &b}) ASSERT_TRUE(node->data().put(id, bytes) && node->data().put(marker, other));
    const auto named = put(a, space, "k", {ref_to(id), ref_to(marker)});
    ASSERT_TRUE(named);
    ASSERT_TRUE(repeated(space));
    ASSERT_TRUE(put(a, space, "k", {}));
    ASSERT_TRUE(repeated(space));
    ASSERT_TRUE(b_follows(space));
    ASSERT_NO_FATAL_FAILURE(sweep(b));
    ASSERT_TRUE(b.data().has(marker)) << "collected already, so the delete is not seen to run";

    b.interpose([held = in_flight](dannan::net::MessageType type, const dannan::membership::NodeRecord&,
                                   const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
      if (type == store::message::remove_objects) held->enter_and_wait();
      return std::nullopt;
    });
    auto sent = std::async(std::launch::async, [&] { return remove_at_b({{named.author, named.sequence}}, late ? 500ms : call_deadline); });
    // Let go before `sent` is waited for, however this ends.
    const dannan::test::GateOpener opened(*in_flight);
    ASSERT_TRUE(in_flight->wait_for_entries(1)) << "the delete never reached the member";
    if (late) {
      ASSERT_FALSE(sent.get()) << "answered before it ran";
    }

    (void)b.data().remove(id);
    std::shared_ptr<heads::OperationHold> hold;
    store::WriteOptions options;
    options.ack_level = store::Durability::durable;
    if (claimed) {
      hold = hold_on(a, space);
      ASSERT_TRUE(hold);
    }
    const auto written = claimed ? a.api().objects().write(*hold, bytes, options, call_deadline) : a.api().objects().write(bytes, options, call_deadline);
    ASSERT_TRUE(written.met);
    const auto* there = written.on(b.id());
    ASSERT_TRUE(there && there->state == store::ReplicaState::acknowledged) << "never stored there, so nothing is tested";
    ASSERT_TRUE(b.data().has(id) && b.data().has(marker));

    in_flight->open();
    ASSERT_TRUE(test::wait_until([&] { return !b.data().has(marker); })) << "the delete never ran, so nothing is tested";
    if (!late) {
      ASSERT_TRUE(sent.get()) << "the sender had stopped waiting, which is the other case";
    }
    if (claimed)
      EXPECT_TRUE(b.data().has(id)) << "a copy answered as stored was removed by a delete sent before it";
    else
      ASSERT_NO_FATAL_FAILURE(the_next_commit_is_not_short());
    hold.reset();
    a.stop();
    b.stop();
  }

  // Context::Objects, of a put that takes no hold: "The commit that names the object is then refused by name, or the
  // copies are paid back to the full count: it is never accepted silently short."
  void the_next_commit_is_not_short() {
    ASSERT_FALSE(b.data().has(id)) << "the delete left the copy, so nothing is tested";
    const auto said = a.api().heads().mutate_delta(space, test::neutral_mutation([&](test::NeutralEditing& editing) {
                                                     auto item = test::make_group(1);
                                                     item.refs = {ref_to(id)};
                                                     editing.delta.upsert_keys["k"] = item;
                                                   }),
                                                   call_deadline);
    if (!said.finished) {
      EXPECT_NE(said.why.find(store::to_string(id)), std::string::npos) << "refused, and not by the object's name: " << said.why;
      return;
    }
    EXPECT_TRUE(test::wait_until([&] { return b.data().has(id) && b.claims().retained(RetentionClass::data, id); }))
        << "a commit was accepted a copy short, and the copy was never paid back";
  }

  // The delete of both objects, sent to `b` alone; whether it answered inside `within`.
  bool remove_at_b(const contract::RetentionClock& observed, std::chrono::milliseconds within) {
    const store::message::WritePrincipal writer{{dannan::contract::Principal::Kind::node, dannan::identity::to_string(a.id())}, "test"};
    for (const auto& record : a.context().nodes().active()) {
      if (record.id != b.id()) continue;
      const auto outcome =
          a.context().routes().call_and_wait(record, store::message::remove_objects, store::message::encode_remove({observed, {id, marker}, writer, within}),
                                             dannan::sched::FrameType::loader, within);
      return outcome.reply && outcome.reply->type == store::message::remove_objects_reply;
    }
    return false;
  }
};

// Put under a hold, the copy has a claim that no delete's clock ends.
TEST(NodeDeclaredSpaces, ALateDeleteDoesNotRemoveACopyPutAgainUnderAHold) {
  DeleteAcrossAPut at;
  at.cross(true, true);
}
TEST(NodeDeclaredSpaces, ADeleteThatAPutUnderAHoldOvertookDoesNotRemoveItsCopy) {
  DeleteAcrossAPut at;
  at.cross(true, false);
}

// The same with no hold: the delete may take the copy, and the commit that names the object finds that out.
TEST(NodeDeclaredSpaces, ALateDeleteDoesNotRemoveACopyPutAgain) {
  DeleteAcrossAPut at;
  at.cross(false, true);
}
TEST(NodeDeclaredSpaces, ADeleteThatAPutOvertookDoesNotRemoveItsCopy) {
  DeleteAcrossAPut at;
  at.cross(false, false);
}

// That a claim is over ends the debt of its own number alone. A later commit that names the object
// again owes it under its own number, and its own repeat pays it.
TEST(NodeDeclaredSpaces, ALaterCommitThatNamesTheObjectAgainIsStillPaidOnAMemberThatRemovedIt) {
  RepeatPair at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  const auto id = control_object(at.a, 98);
  ASSERT_TRUE(at.repeated(at.space));
  at.gate.shut(at.b.id(), id);
  ASSERT_TRUE(put(at.a, at.space, "k", {ref_to(id, true)}));
  ASSERT_TRUE(test::wait_until([&] { return at.gate.reached(); })) << "the repeat never went to the member";
  ASSERT_TRUE(put(at.a, at.space, "k", {}));
  ASSERT_TRUE(at.b_follows(at.space));
  ASSERT_NO_FATAL_FAILURE(collect(at.b, at.bed.wall));
  ASSERT_FALSE(at.b.control().has(id)) << "not collected there, so nothing is tested";
  const auto again = put(at.a, at.space, "k", {ref_to(id, true)});
  ASSERT_TRUE(again);
  at.gate.open();
  ASSERT_TRUE(at.repeated(at.space));
  EXPECT_TRUE(at.b.control().has(id)) << "the later commit's copy was never paid";
  const auto claims = at.b.claims().claims(RetentionClass::control, id).adds;
  const auto by_a = claims.find(again.author);
  ASSERT_NE(by_a, claims.end()) << "held, with no claim";
  EXPECT_GE(by_a->second, again.sequence) << "claimed under the number that is over";
  at.a.stop();
  at.b.stop();
}

// A claim over in its own space is written all the same when a head of another space there names the object: the
// member lost bytes it needs. The other space's repeats are done before, so this one alone can bring them.
TEST(NodeDeclaredSpaces, ALateRepeatStillBringsAMemberWhatAnotherSpaceThereNames) {
  RepeatPair at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  const auto other = at.open("test/another-state");
  const auto id = control_object(at.a, 99);
  ASSERT_TRUE(put(at.a, other, "k", {ref_to(id, true)}));
  ASSERT_TRUE(at.repeated(other));
  ASSERT_TRUE(at.repeated(at.space));
  at.gate.shut(at.b.id(), id);
  ASSERT_TRUE(put(at.a, at.space, "k", {ref_to(id, true)}));
  ASSERT_TRUE(test::wait_until([&] { return at.gate.reached(); })) << "the repeat never went to the member";
  ASSERT_TRUE(put(at.a, at.space, "k", {}));
  ASSERT_TRUE(at.b_follows(at.space));
  ASSERT_TRUE(at.b_follows(other));
  ASSERT_NO_FATAL_FAILURE(collect(at.b, at.bed.wall));
  ASSERT_TRUE(at.b.control().has(id)) << "collected while another space names it";
  ASSERT_TRUE(at.b.control().remove(id));
  at.gate.open();
  ASSERT_TRUE(at.repeated(at.space));
  EXPECT_TRUE(at.b.control().has(id)) << "called over while another space's head names it";
  at.a.stop();
  at.b.stop();
}

// A claim made again on `b`, by hand and as its sender would, on an object `b` never saw. The claim's number is one
// `b`'s heads are past, and nothing there names the object: whether it is over is `b`'s to judge, and what it
// cannot judge so is written.
struct Judged : Pair {
  ClusterNode& c = bed.cluster.add("c", bed.options(2));
  heads::Dot past;

  // `b` follows a commit of `a`'s, and lists what its heads name.
  void list_past_a_commit() {
    past = put(a, space, "k", {});
    ASSERT_TRUE(past);
    ASSERT_TRUE(b.api().heads().read(space, HeadRead::converged, call_deadline).finished);
    ASSERT_EQ(past.author, author);
    ASSERT_NO_FATAL_FAILURE(sweep(b));
  }
  void start() {
    ASSERT_NO_FATAL_FAILURE(open());
    ASSERT_EQ(open_space(c), space);
    ASSERT_NO_FATAL_FAILURE(list_past_a_commit());
  }
  // `b` learnt who `a` writes as, and starts again where nobody answers for that; `between`, while it is stopped.
  void start_again(const std::function<void()>& between) {
    a.interpose([](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) {
      return type == heads::message::Types{}.get_authors ? std::optional(refused()) : std::nullopt;
    });
    b.stop();
    ASSERT_TRUE(std::filesystem::exists(proofs(b))) << "no proof is kept, so nothing is tested";
    between();
    b.start();
    ASSERT_TRUE(bed.cluster.converged());
    ASSERT_EQ(open_space(b), space);
    ASSERT_NO_FATAL_FAILURE(sweep(b));
  }
  std::filesystem::path proofs(ClusterNode& node) const { return heads::space_directory(node.state(), space) / "author-proofs.meta"; }

  std::optional<store::message::Repeated> repeated(uint64_t n, const heads::Dot& dot, std::optional<heads::SpaceId> named = std::nullopt, bool held = false) {
    const auto bytes = test::numbered(n);
    const auto id = store::object_id(bytes);
    EXPECT_EQ(b.data().has(id), held) << "nothing is tested";
    store::message::RepeatRequest request;
    request.time_left = std::chrono::duration_cast<std::chrono::milliseconds>(call_deadline);
    request.claims = {{named, {dot.author, dot.sequence}, {id}}};
    request.data = std::span<const uint8_t>(bytes);
    for (const auto& record : a.context().nodes().active()) {
      if (record.id != b.id()) continue;
      const auto outcome = a.context().routes().call_and_wait(record, store::message::repeat_object, store::message::encode_repeat(request),
                                                              dannan::sched::FrameType::loader, call_deadline);
      if (!outcome.reply || outcome.reply->type != store::message::repeat_reply) return std::nullopt;
      return store::message::decode_repeated(outcome.reply->payload, 1).front();
    }
    return std::nullopt;
  }
  void expect(store::message::Repeated answer, uint64_t n, const heads::Dot& dot, std::optional<heads::SpaceId> named = std::nullopt) {
    const auto got = repeated(n, dot, named);
    ASSERT_TRUE(got) << "the member did not answer the claim";
    EXPECT_EQ(*got, answer);
    const bool stands = answer == store::message::Repeated::stands;
    const auto id = store::object_id(test::numbered(n));
    EXPECT_EQ(b.data().has(id), stands);
    EXPECT_EQ(b.claims().claims(RetentionClass::data, id).adds.contains(dot.author), stands);
  }
  void stop() {
    a.stop();
    b.stop();
    c.stop();
  }
};

// The one space whose heads list the author speaks for the claim, once the author is proved a space's own; and what
// proved it is kept, so a member that starts again where nobody answers judges the same.
TEST(NodeDeclaredSpaces, AClaimThatNamesNoSpaceIsJudgedByTheOneItsAuthorWritesIn) {
  Judged at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  at.expect(store::message::Repeated::over, 120, at.past);
  at.expect(store::message::Repeated::over, 121, at.past, at.space);
  ASSERT_NO_FATAL_FAILURE(at.start_again([] {}));
  at.expect(store::message::Repeated::over, 122, at.past);
  at.stop();
}

// A number the member's heads have not come to is a commit it has not seen: nothing there says it is over.
TEST(NodeDeclaredSpaces, AClaimAboveWhatTheMembersHeadsCoverIsWritten) {
  Judged at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  auto later = at.past;
  later.sequence += 100;
  at.expect(store::message::Repeated::stands, 123, later);
  at.expect(store::message::Repeated::stands, 124, later, at.space);
  at.stop();
}

// Past the number, and started again with no listing since: a sweep before the start may have taken the copy, so none
// is brought, and it is asked again. The next listing settles it.
TEST(NodeDeclaredSpaces, AClaimTheMemberHasNotListedPastBringsNoCopy) {
  Judged at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  at.b.stop();
  at.b.start();
  ASSERT_TRUE(at.bed.cluster.converged());
  ASSERT_EQ(open_space(at.b), at.space);
  at.expect(store::message::Repeated::unchecked, 125, at.past, at.space);
  ASSERT_NO_FATAL_FAILURE(sweep(at.b));
  at.expect(store::message::Repeated::over, 125, at.past, at.space);
  at.stop();
}

// Past the number, with the space's last listing behind it: no listing there has ended the claim, so it is made, and
// its copy brought. The listing that comes to its number ends it, since nothing names the object.
TEST(NodeDeclaredSpaces, AClaimTheMembersListingIsBehindIsMadeWithItsCopy) {
  Judged at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  const auto unlisted = put(at.a, at.space, "k", {});
  ASSERT_TRUE(unlisted);
  ASSERT_TRUE(at.b.api().heads().read(at.space, HeadRead::converged, call_deadline).finished);
  at.expect(store::message::Repeated::stands, 135, unlisted, at.space);
  ASSERT_NO_FATAL_FAILURE(sweep(at.b));
  const auto id = store::object_id(test::numbered(135));
  EXPECT_FALSE(at.b.claims().claims(RetentionClass::data, id).adds.contains(unlisted.author)) << "the listing did not end it";
  at.stop();
}

// The same claim where the copy is there already, as a commit's nearly always is: it is made at once, and leaves no
// debt. The listing that comes to its number ends it, since nothing names the object.
TEST(NodeDeclaredSpaces, AClaimTheMemberHasNotListedPastIsMadeOnACopyThere) {
  Judged at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  const auto unlisted = put(at.a, at.space, "k", {});
  ASSERT_TRUE(unlisted);
  ASSERT_TRUE(at.b.api().heads().read(at.space, HeadRead::converged, call_deadline).finished);
  const auto id = data_object(at.b, 134);
  EXPECT_EQ(at.repeated(134, unlisted, at.space, true), std::optional(store::message::Repeated::stands));
  EXPECT_TRUE(at.b.claims().claims(RetentionClass::data, id).adds.contains(unlisted.author));
  ASSERT_NO_FATAL_FAILURE(sweep(at.b));
  EXPECT_FALSE(at.b.claims().claims(RetentionClass::data, id).adds.contains(unlisted.author)) << "the listing did not end it";
  at.stop();
}

// The same claim, made there already with its copy, as the commit itself makes it: it stands, and is not asked again.
TEST(NodeDeclaredSpaces, AClaimMadeThereAlreadyStandsBeforeAnyListingCoversIt) {
  Judged at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  const auto unlisted = put(at.a, at.space, "k", {});
  const auto next = put(at.a, at.space, "k", {});
  ASSERT_TRUE(unlisted);
  ASSERT_TRUE(next);
  ASSERT_TRUE(at.b.api().heads().read(at.space, HeadRead::converged, call_deadline).finished);
  const auto bytes = test::numbered(134);
  const auto id = store::object_id(bytes);
  ASSERT_TRUE(at.b.data().put(id, bytes));
  at.b.claims().retain(RetentionClass::data, id, {unlisted.author, unlisted.sequence});
  EXPECT_EQ(at.repeated(134, unlisted, at.space, true), std::optional(store::message::Repeated::stands));
  // The next commit's claim is not the one made: it is made now, on the copy there.
  EXPECT_EQ(at.repeated(134, next, at.space, true), std::optional(store::message::Repeated::stands));
  EXPECT_EQ(at.b.claims().claims(RetentionClass::data, id).adds.at(next.author), next.sequence);
  at.stop();
}

// Nobody has answered for the author, so the member cannot tell which space it speaks for.
TEST(NodeDeclaredSpaces, AClaimThatNamesNoSpaceIsWrittenWhileItsAuthorIsNotProved) {
  Judged at;
  at.answer(refused);
  ASSERT_NO_FATAL_FAILURE(at.start());
  at.expect(store::message::Repeated::stands, 126, at.past);
  at.stop();
}

// An author no head there lists: its space is not open here, or its heads have moved on without it.
TEST(NodeDeclaredSpaces, AClaimThatNamesNoSpaceIsWrittenWhereNoHeadListsItsAuthor) {
  Judged at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  heads::Dot unlisted;
  unlisted.author.bytes.fill(0x5e);
  unlisted.sequence = 1;
  at.expect(store::message::Repeated::stands, 127, unlisted);
  at.stop();
}

// A member calls the id its own and a node's in one answer: a node's id speaks for no one space.
TEST(NodeDeclaredSpaces, AnAuthorAnsweredForAsANodesIdEndsNoClaim) {
  Judged at;
  ASSERT_NO_FATAL_FAILURE(at.open());
  at.answer([author = at.author] {
    return dannan::net::Handled::processed(
        dannan::net::Message{heads::message::Types{}.authors_reply, heads::message::encode_authors({{{author}, author}, {}, {}}), {}});
  });
  ASSERT_EQ(open_space(at.c), at.space);
  ASSERT_NO_FATAL_FAILURE(at.list_past_a_commit());
  at.expect(store::message::Repeated::stands, 128, at.past);
  at.stop();
}

// The kept proofs count only as this node wrote them, for this directory.
TEST(NodeDeclaredSpaces, KeptProofsThatWereAlteredEndNoClaim) {
  Judged at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  ASSERT_NO_FATAL_FAILURE(at.start_again([&] { test::flip_byte_at(at.proofs(at.b), 40); }));
  at.expect(store::message::Repeated::stands, 129, at.past);
  at.stop();
}

TEST(NodeDeclaredSpaces, KeptProofsAnotherNodeWroteEndNoClaim) {
  Judged at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  // `c` has learnt the same of the same author, so its file would prove it if it opened here.
  ASSERT_TRUE(at.c.api().heads().read(at.space, HeadRead::converged, call_deadline).finished);
  ASSERT_NO_FATAL_FAILURE(sweep(at.c));
  const auto kept = at.c.dagda_node().spaces()->find(at.space)->replica().author_proofs();
  ASSERT_TRUE(kept.own.contains(at.author)) << "it proves nothing there either, so nothing is tested";
  ASSERT_NO_FATAL_FAILURE(
      at.start_again([&] { std::filesystem::copy_file(at.proofs(at.c), at.proofs(at.b), std::filesystem::copy_options::overwrite_existing); }));
  at.expect(store::message::Repeated::stands, 130, at.past);
  at.stop();
}

TEST(NodeDeclaredSpaces, KeptProofsInADirectoryPutBackEndNoClaim) {
  Judged at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  dannan::test::TempDir saved;
  ASSERT_NO_FATAL_FAILURE(at.start_again([&] {
    const auto directory = heads::space_directory(at.b.state(), at.space);
    std::filesystem::copy(directory, saved.path() / "space", std::filesystem::copy_options::recursive);
    std::filesystem::remove_all(directory);
    std::filesystem::copy(saved.path() / "space", directory, std::filesystem::copy_options::recursive);
  }));
  at.expect(store::message::Repeated::stands, 131, at.past);
  at.stop();
}

// Proved, and then read to be a node's: the later reading wins, and is asked for because a new author came.
TEST(NodeDeclaredSpaces, AProofThatALaterReadingContradictsEndsNoClaim) {
  Judged at;
  ASSERT_NO_FATAL_FAILURE(at.start());
  at.expect(store::message::Repeated::over, 132, at.past);
  at.answer([author = at.author] {
    return dannan::net::Handled::processed(
        dannan::net::Message{heads::message::Types{}.authors_reply, heads::message::encode_authors({{{author}, author}, {}, {}}), {}});
  });
  ASSERT_TRUE(put(at.c, at.space, "c", {}));
  ASSERT_TRUE(at.b.api().heads().read(at.space, HeadRead::converged, call_deadline).finished);
  ASSERT_NO_FATAL_FAILURE(sweep(at.b));
  at.expect(store::message::Repeated::stands, 133, at.past);
  at.stop();
}

// The head is still here and a node of its tree is not: every read that takes a head says it.
TEST(NodeDeclaredSpaces, SoonerEveryReadOfAReplacedHeadSaysReadAgain) {
  SoonerAlone at;
  ASSERT_NO_FATAL_FAILURE(at.open());
  ASSERT_TRUE(put(at.a, at.space, "k", {}));
  const auto before = head_now(at.a, at.space);
  ASSERT_NO_FATAL_FAILURE(lose_the_root(at.a, at.space));
  auto* opened = at.a.dagda_node().spaces()->find(at.space);
  auto head = test::neutral_head_from(opened->replica().committed().payload);
  head.clock[at.author] += 1;
  head.root.reset();
  const auto next = test::record_of(before.generation + 1, before.hash, head);
  ASSERT_TRUE(opened->replica().store_commit(next));
  ASSERT_TRUE(opened->accept(heads::Acceptance{next.generation, next.hash, 1, {at.a.id()}}));
  ASSERT_EQ(opened->usable_heads().size(), 1u) << "the older head stands yet, so nothing is tested";

  const auto lookup = looked_up(at.a, at.space, before, "k");
  EXPECT_FALSE(lookup.finished);
  EXPECT_TRUE(lookup.read_again) << lookup.why;
  const auto tree = test::neutral_tree();
  std::promise<HeadListing<test::NeutralItem>> answer;
  auto ready = answer.get_future();
  at.a.api().heads().list(tree, at.space, before, "", {}, 100, call_deadline, at.a.context().time().executor(),
                          [&](HeadListing<test::NeutralItem> read) { answer.set_value(std::move(read)); });
  const auto listing = ready.get();
  EXPECT_FALSE(listing.finished);
  EXPECT_TRUE(listing.read_again) << listing.why;
  dannan::sched::Budget budget;
  budget.operations(100);
  const auto changes = at.a.api().heads().changed(tree, at.space, before, {next.generation, next.hash}, {}, budget);
  EXPECT_FALSE(changes.finished);
  EXPECT_TRUE(changes.read_again) << changes.why;
  at.a.stop();
}

// A node missing under the head that stands is a loss, which reading again does not mend; and a head this node has
// yet to hear of is not one let go.
TEST(NodeDeclaredSpaces, SoonerWhatIsLostOrNotHereYetIsNotCalledGone) {
  SoonerAlone at;
  ASSERT_NO_FATAL_FAILURE(at.open());
  ASSERT_TRUE(put(at.a, at.space, "k", {}));
  auto ahead = head_now(at.a, at.space);
  ahead.generation += 10;
  ahead.hash.bytes[0] ^= 1;
  const auto unheard = looked_up(at.a, at.space, ahead, "k");
  EXPECT_FALSE(unheard.finished);
  EXPECT_FALSE(unheard.read_again) << unheard.why;
  ASSERT_NO_FATAL_FAILURE(lose_the_root(at.a, at.space));
  const auto lost = looked_up(at.a, at.space, std::nullopt, "k");
  EXPECT_FALSE(lost.finished);
  EXPECT_FALSE(lost.why.empty());
  EXPECT_FALSE(lost.read_again) << lost.why;
  at.a.stop();
}

// The register reads say it as the tree reads do.
TEST(NodeDeclaredSpaces, SoonerARegisterReadAtAHeadLetGoIsToldToReadAgain) {
  SoonerAlone at;
  at.a.start();
  auto& registers = at.a.api().registers();
  const auto opened = registers.open("test/gone", Context::Registers::defaults(), call_deadline);
  ASSERT_TRUE(opened.opened) << opened.why;
  const auto write = [&](const std::string& key) {
    const auto evidence = registers.commit(opened.space, {heads::RegisterOp::put(key, test::numbered(1))}, call_deadline);
    ASSERT_TRUE(evidence.mutation.finished) << evidence.mutation.why;
  };
  ASSERT_NO_FATAL_FAILURE(write("k"));
  const auto before = registers.get(opened.space, "k", call_deadline).at;
  ASSERT_NO_FATAL_FAILURE(write("l"));
  const auto after = registers.get(opened.space, "k", call_deadline).at;
  ASSERT_NE(before, after);
  sweep(at.a);
  for (int step = 0; step < 4; ++step) {
    at.bed.advance(24h * 11);
    sweep(at.a);
  }
  const auto got = registers.get_at(opened.space, before, "k", call_deadline);
  EXPECT_FALSE(got.finished);
  EXPECT_TRUE(got.read_again) << got.why;
  const auto listed = registers.list_at(opened.space, before, "", {}, 100, call_deadline);
  EXPECT_FALSE(listed.finished);
  EXPECT_TRUE(listed.read_again) << listed.why;
  const auto changed = registers.changed(opened.space, before, after, "", {}, 100, call_deadline);
  EXPECT_FALSE(changed.finished);
  EXPECT_TRUE(changed.read_again) << changed.why;
  const auto again = registers.get(opened.space, "k", call_deadline);
  EXPECT_TRUE(again.finished) << again.why;
  EXPECT_TRUE(again.value);
  at.a.stop();
}

}  // namespace
}  // namespace dagda
