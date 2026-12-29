//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The operator's check for heads that name what nobody holds. From the design: every head of every open space
// is walked, each object it names is held, held by nobody, or not known, a missing tree node hides only what
// lies under it, what was not checked is said, and nothing anywhere is changed by looking.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "dagda/context.h"
#include "dagda/heads/exchange.h"
#include "dagda/heads/head_check.h"
#include "dagda/heads/space.h"
#include "dagda/heads/spaces.h"
#include "dagda/node.h"
#include "dagda/store/messages.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/heads.h"
#include "dagda/test/fixtures/heads_merge.h"
#include "dagda/test/fixtures/heads_space.h"
#include "dagda/test/fixtures/reachability.h"
#include "dagda/test/fixtures/store.h"
#include "dagda/test/fixtures/tree.h"
#include "dannan/test/fixtures/gate.h"

namespace dagda {
namespace {

using namespace std::chrono_literals;
using contract::RetentionClass;
using heads::HeadObjectState;
using store::ObjectId;
using test::Cluster;
using test::ClusterNode;

constexpr auto call_deadline = std::chrono::milliseconds(10000);
const std::string space_name = "test/head-check";

test::ClusterNodeOptions one_copy() {
  test::ClusterNodeOptions out;
  out.store.replication = 1;
  out.store.write_copies = 1;
  return out;
}

heads::SpaceId open_space(ClusterNode& node, const std::string& name = space_name) {
  auto spec = test::founded_spec(name);
  spec.values_say_references = true;
  const auto opened = node.api().heads().open(std::move(spec), call_deadline);
  EXPECT_TRUE(opened.opened) << opened.why;
  EXPECT_TRUE(node.api().heads().read(opened.space, HeadRead::converged, call_deadline).finished);
  return opened.space;
}

void edit(ClusterNode& node, const heads::SpaceId& space, std::function<void(test::NeutralEditing&)> change) {
  const auto evidence = node.api().heads().mutate_delta(space, test::neutral_mutation(std::move(change)), call_deadline);
  ASSERT_TRUE(evidence.finished) << evidence.why;
  // Every copy the commit makes is made, so that none comes back once a case has taken it away.
  ASSERT_TRUE(node.dagda_node().spaces()->exchange(space)->wait_replicated(call_deadline));
}

test::NeutralRef ref_to(const ObjectId& id, bool control, uint64_t start = 0) {
  test::NeutralRef ref;
  ref.start = start;
  ref.span = 1;
  ref.id = id;
  ref.control = control;
  return ref;
}

void put(ClusterNode& node, const heads::SpaceId& space, const std::string& key, const std::vector<test::NeutralRef>& refs) {
  edit(node, space, [&](test::NeutralEditing& editing) {
    auto item = test::make_group(1);
    item.refs = refs;
    editing.delta.upsert_keys[key] = item;
  });
}

ObjectId object_on(ClusterNode& node, uint64_t n, bool control) {
  const auto bytes = test::numbered(n);
  const auto id = store::object_id(bytes);
  EXPECT_TRUE(control ? node.control().put(id, bytes) : node.data().put(id, bytes));
  return id;
}

heads::HeadIdentity head_of(ClusterNode& node, const heads::SpaceId& space) {
  return node.dagda_node().spaces()->find(space)->replica().usable_head_identities().front();
}

// The spaces open on the node and the heads standing in them: the case's own, and the lease space every node opens.
struct Open {
  size_t spaces = 0;
  size_t heads = 0;
};
Open open_on(ClusterNode& node) {
  Open out;
  for (const auto* exchange : node.dagda_node().spaces()->exchanges()) {
    ++out.spaces;
    out.heads += node.dagda_node().spaces()->find(exchange->space_id())->usable_heads().size();
  }
  return out;
}

const heads::HeadObjectFinding* finding(const heads::HeadCheckReport& report, const ObjectId& id) {
  const auto found = std::find_if(report.findings.begin(), report.findings.end(), [&](const auto& one) { return one.id == id; });
  return found == report.findings.end() ? nullptr : &*found;
}

// One object of each class named and there: the run ends clean, having looked at both.
TEST(NodeHeadCheck, AHeadWhoseObjectsAreAllHeldIsClean) {
  Cluster cluster;
  auto& a = cluster.add("a", one_copy());
  a.start();
  const auto space = open_space(a);
  put(a, space, "k", {ref_to(object_on(a, 1, false), false), ref_to(object_on(a, 2, true), true, 1)});
  const auto report = a.dagda_node().check_heads();
  EXPECT_TRUE(report.finished);
  EXPECT_TRUE(report.clean());
  EXPECT_EQ(report.spaces, open_on(a).spaces);
  EXPECT_EQ(report.heads, open_on(a).heads);
  EXPECT_GE(report.objects, 3u) << "the two objects and the tree's root";
  a.stop();
}

void what_nobody_holds_is_reported(bool control) {
  Cluster cluster;
  auto& a = cluster.add("a", one_copy());
  a.start();
  const auto space = open_space(a);
  const auto lost = object_on(a, 3, control);
  const auto kept = object_on(a, 4, control);
  put(a, space, "k", {ref_to(lost, control), ref_to(kept, control, 1)});
  ASSERT_TRUE(control ? a.control().remove(lost) : a.data().remove(lost));

  const auto report = a.dagda_node().check_heads();
  EXPECT_TRUE(report.finished);
  EXPECT_FALSE(report.clean());
  EXPECT_EQ(report.findings.size(), 1u);
  const auto* found = finding(report, lost);
  ASSERT_TRUE(found) << "an object no node holds is not reported";
  EXPECT_EQ(found->state, HeadObjectState::nobody);
  EXPECT_EQ(found->space, space_name);
  EXPECT_EQ(found->head, head_of(a, space).hash);
  EXPECT_FALSE(found->owner_generation);
  EXPECT_EQ(found->object_class, control ? RetentionClass::control : RetentionClass::data);
  EXPECT_FALSE(found->tree_node);
  EXPECT_TRUE(found->waiting.empty());

  // What the check reports is refused by name when it is read, never served as something else.
  if (!control) {
    ReadOptions reading;
    reading.settle_absence = true;
    const auto read = a.api().objects().read(lost, reading, call_deadline);
    EXPECT_EQ(read.object, nullptr);
    EXPECT_TRUE(read.settled);
    EXPECT_EQ(read.absent, std::vector<contract::NodeId>{a.id()}) << "the read does not say who has no copy";
  } else {
    EXPECT_FALSE(a.api().control().get(lost));
  }
  a.stop();
}
TEST(NodeHeadCheck, AControlObjectNobodyHoldsIsReportedWithItsSpaceAndHead) { what_nobody_holds_is_reported(true); }
TEST(NodeHeadCheck, ADataObjectNobodyHoldsIsReportedWithItsSpaceAndHead) { what_nobody_holds_is_reported(false); }

// Two heads stand, and only the one made elsewhere still names the object that is gone.
TEST(NodeHeadCheck, EveryStandingHeadIsCheckedAndNotTheFirstAlone) {
  Cluster cluster;
  auto& a = cluster.add("a", one_copy());
  a.start();
  const auto space = open_space(a);
  const auto lost = object_on(a, 5, false);
  put(a, space, "k", {ref_to(lost, false)});
  auto* opened = a.dagda_node().spaces()->find(space);
  const auto shared = opened->replica().committed();
  put(a, space, "k", {ref_to(object_on(a, 6, false), false)});
  auto head = test::neutral_head_from(shared.payload);
  head.clock[test::author(9)] = 1;
  const auto sibling = test::record_of(shared.generation + 1, shared.hash, head);
  ASSERT_TRUE(opened->replica().store_commit(sibling));
  ASSERT_TRUE(opened->accept(heads::Acceptance{sibling.generation, sibling.hash, 1, {a.id()}}));
  ASSERT_EQ(opened->usable_heads().size(), 2u) << "one head, so nothing is tested";
  ASSERT_TRUE(a.data().remove(lost));

  const auto report = a.dagda_node().check_heads();
  EXPECT_EQ(report.heads, open_on(a).heads);
  const auto* found = finding(report, lost);
  ASSERT_TRUE(found) << "the head that names it was not looked at";
  EXPECT_EQ(found->state, HeadObjectState::nobody);
  EXPECT_EQ(found->head, sibling.hash);
  a.stop();
}

// The only holder is away: not known, and the member waited for named. Back, it is held.
TEST(NodeHeadCheck, AnObjectWhoseOnlyHolderIsAwayIsNotKnownAndThenHeld) {
  Cluster cluster;
  auto& a = cluster.add("a", one_copy());
  auto& b = cluster.add("b", one_copy());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto space = open_space(a);
  const auto away = object_on(b, 7, false);
  put(a, space, "k", {ref_to(away, false)});
  ASSERT_FALSE(a.data().has(away)) << "held here too, so nothing is tested";
  const auto member = b.id();
  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, member));

  const auto without = a.dagda_node().check_heads();
  EXPECT_FALSE(without.clean());
  const auto* found = finding(without, away);
  ASSERT_TRUE(found) << "its only holder is away and the report says nothing";
  EXPECT_EQ(found->state, HeadObjectState::unknown) << "a member away was read as an answer";
  EXPECT_EQ(found->waiting, std::vector<contract::NodeId>{member});

  b.start();
  ASSERT_TRUE(cluster.converged());
  const auto with = a.dagda_node().check_heads();
  EXPECT_TRUE(with.finished);
  EXPECT_FALSE(finding(with, away)) << "held by the member that came back";
  b.stop();
  a.stop();
}

// A copy that does not open is no copy; the check reports it and leaves it as it was.
TEST(NodeHeadCheck, ACopyThatDoesNotOpenIsNotHeldAndIsLeftAsItWas) {
  Cluster cluster;
  auto& a = cluster.add("a", one_copy());
  a.start();
  const auto space = open_space(a);
  const auto bad = object_on(a, 8, false);
  put(a, space, "k", {ref_to(bad, false)});
  const auto tail = store::to_string(bad).substr(8);
  std::filesystem::path file;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(a.backend()))
    if (entry.is_regular_file() && entry.path().filename().string().find(tail) != std::string::npos) file = entry.path();
  ASSERT_FALSE(file.empty()) << "not in a file of its own, so nothing is tested";
  const auto size = std::filesystem::file_size(file);
  ASSERT_NO_FATAL_FAILURE(test::flip_byte_at(file, size - 1));

  const auto report = a.dagda_node().check_heads();
  const auto* found = finding(report, bad);
  ASSERT_TRUE(found) << "a copy that does not open was counted as held";
  EXPECT_EQ(found->state, HeadObjectState::nobody);
  ASSERT_TRUE(std::filesystem::exists(file)) << "the check removed the copy";
  EXPECT_EQ(std::filesystem::file_size(file), size);
  a.stop();
}

// A value's own list has nodes under the root. With them gone what they name cannot be told; the rest is checked.
TEST(NodeHeadCheck, AMissingTreeNodeIsReportedAndTheRestOfTheHeadChecked) {
  Cluster cluster;
  auto& a = cluster.add("a", one_copy());
  a.start();
  const auto space = open_space(a);
  const auto under = object_on(a, 9, true);
  const auto beside = object_on(a, 10, true);
  std::vector<test::NeutralRef> refs{ref_to(under, true)};
  for (size_t n = 0; n < 600; ++n) {
    test::NeutralRef gap;
    gap.start = n + 1;
    gap.gap = true;
    gap.id = test::fake_object(n);
    refs.push_back(gap);
  }
  put(a, space, "k", refs);
  put(a, space, "m", {ref_to(beside, true)});
  const auto* opened = a.dagda_node().spaces()->find(space);
  const auto view = opened->current();
  ASSERT_TRUE(view);
  const auto root = *opened->fields(*view).root;
  std::vector<ObjectId> nodes;
  opened->spec().tree->collect_nodes(root, *opened->reader(), nodes);
  std::erase(nodes, root);
  ASSERT_FALSE(nodes.empty()) << "the value's list has no node of its own, so nothing is tested";
  for (const auto& id : nodes) ASSERT_TRUE(a.control().remove(id));
  ASSERT_TRUE(a.control().remove(beside));

  const auto report = a.dagda_node().check_heads();
  EXPECT_TRUE(report.finished);
  EXPECT_EQ(report.heads_cut_short, 1u);
  EXPECT_TRUE(std::any_of(nodes.begin(), nodes.end(), [&](const auto& id) {
    const auto* found = finding(report, id);
    return found && found->tree_node && found->state == HeadObjectState::nobody && found->object_class == RetentionClass::control;
  })) << "the missing node is not reported";
  const auto* sibling = finding(report, beside);
  ASSERT_TRUE(sibling) << "a node missing elsewhere in the tree hid it";
  EXPECT_FALSE(sibling->tree_node);
  EXPECT_FALSE(finding(report, under)) << "reported though nothing here can tell it is named";
  a.stop();
}

// A space this node keeps and has not opened since it started is said, and the run is not clean for it.
TEST(NodeHeadCheck, ASpaceNotOpenIsListedAsNotChecked) {
  Cluster cluster;
  auto& a = cluster.add("a", one_copy());
  a.start();
  (void)open_space(a);
  const auto shut = open_space(a, "test/head-check-shut");
  put(a, shut, "k", {ref_to(object_on(a, 11, false), false)});
  a.stop();
  a.start();
  (void)open_space(a);
  const auto report = a.dagda_node().check_heads();
  EXPECT_TRUE(report.finished);
  EXPECT_EQ(report.spaces, open_on(a).spaces);
  ASSERT_EQ(report.not_checked.size(), 1u) << "a space on this node's disk was passed over in silence";
  EXPECT_FALSE(report.not_checked.front().why.empty());
  EXPECT_FALSE(report.clean());
  a.stop();
}

// An owner that keeps its own heads is checked from its inventory, under its generation; one that cannot answer
// whole is not checked.
TEST(NodeHeadCheck, AnOwnersStateIsCheckedUnderItsGeneration) {
  Cluster cluster;
  auto& a = cluster.add("a", one_copy());
  a.start();
  test::TestProvider owner;
  owner.current_generation = owner.known = 12;
  const auto lost = store::object_id(test::numbered(13));
  owner.answer.data = {lost, object_on(a, 14, false)};
  owner.answer.complete = true;
  a.dagda_node().register_reachability(domain::domain_v1, owner);
  const auto whole = a.dagda_node().check_heads();
  EXPECT_EQ(whole.findings.size(), 1u);
  const auto* found = finding(whole, lost);
  EXPECT_TRUE(found) << "an owner's object nobody holds is not reported";
  if (found) {
    EXPECT_EQ(found->state, HeadObjectState::nobody);
    EXPECT_EQ(found->owner_generation, 12u);
    EXPECT_FALSE(found->head);
  }
  owner.answer.complete = false;
  const auto part = a.dagda_node().check_heads();
  EXPECT_EQ(part.not_checked.size(), 1u) << "an owner that could not read its state passed for checked";
  EXPECT_FALSE(part.clean());
  a.dagda_node().unregister_reachability(domain::domain_v1);
  a.stop();
}

// Stopped before it began, it says it did not finish; and a call time of nothing is refused.
TEST(NodeHeadCheck, AStoppedRunIsNotFinishedAndNoTimeAtAllIsRefused) {
  Cluster cluster;
  auto& a = cluster.add("a", one_copy());
  a.start();
  const auto space = open_space(a);
  put(a, space, "k", {ref_to(object_on(a, 15, false), false)});
  EXPECT_TRUE(a.dagda_node().check_heads().finished) << "never finishes, so the stop is not tested";
  std::stop_source stop;
  stop.request_stop();
  const auto stopped = a.dagda_node().check_heads({}, stop.get_token());
  EXPECT_FALSE(stopped.finished);
  EXPECT_FALSE(stopped.clean());
  EXPECT_THROW((void)a.dagda_node().check_heads({.call = 0ms}), std::invalid_argument);
  a.stop();
}

// The file of an object that is in no pack, in whichever store under `root` has it.
std::filesystem::path file_of(const std::filesystem::path& root, const ObjectId& id) {
  const auto tail = store::to_string(id).substr(8);
  for (const auto& entry : std::filesystem::recursive_directory_iterator(root))
    if (entry.is_regular_file() && entry.path().filename().string().find(tail) != std::string::npos) return entry.path();
  return {};
}

// An empty file is what a crash leaves of an object: it holds nothing, and the check says so and leaves it, here
// and on the member it asks.
void an_empty_file_is_left(bool control) {
  Cluster cluster;
  auto options = one_copy();
  // Each object in a file of its own, in either store.
  options.control.pack_threshold = 0;
  options.control.pack_target_size = 0;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto space = open_space(a);
  const auto lost = object_on(a, 20, control);
  ASSERT_EQ(object_on(b, 20, control), lost);
  put(a, space, "k", {ref_to(lost, control)});
  std::vector<std::filesystem::path> files;
  for (auto* node : {&a, &b}) files.push_back(file_of(control ? node->state() : node->backend(), lost));
  for (const auto& file : files) {
    ASSERT_FALSE(file.empty()) << "not in a file of its own, so nothing is tested";
    std::filesystem::resize_file(file, 0);
  }
  const auto report = a.dagda_node().check_heads();
  EXPECT_TRUE(report.finished);
  const auto* found = finding(report, lost);
  EXPECT_TRUE(found) << "an empty file was counted as a copy";
  if (found) {
    EXPECT_EQ(found->state, HeadObjectState::nobody);
  }
  EXPECT_TRUE(std::filesystem::exists(files[0])) << "the check removed the file here";
  EXPECT_TRUE(std::filesystem::exists(files[1])) << "the check removed the member's file";
  b.stop();
  a.stop();
}
TEST(NodeHeadCheck, AnEmptyDataFileIsNoCopyAndIsLeftHereAndOnAMember) { an_empty_file_is_left(false); }
TEST(NodeHeadCheck, AnEmptyControlFileIsNoCopyAndIsLeftHereAndOnAMember) { an_empty_file_is_left(true); }

// Does `then` on `node` each time the check asks it, before it answers.
void when_asked(ClusterNode& node, std::function<void()> then) {
  node.interpose([then = std::move(then)](dannan::net::MessageType type, const dannan::membership::NodeRecord&,
                                          const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
    if (type == store::message::check_objects) then();
    return std::nullopt;
  });
}

// The one copy moves, during the check, to the node that has already said it has none. It is there all the while.
TEST(NodeHeadCheck, ACopyThatMovesWhileTheMembersAreAskedIsHeld) {
  Cluster cluster;
  auto& a = cluster.add("a", one_copy());
  auto& b = cluster.add("b", one_copy());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto space = open_space(a);
  const auto moving = object_on(b, 21, false);
  put(a, space, "k", {ref_to(moving, false)});
  ASSERT_FALSE(a.data().has(moving)) << "held here too, so nothing is tested";
  std::atomic_size_t asked{0};
  when_asked(b, [&] {
    if (asked.fetch_add(1)) return;
    object_on(a, 21, false);
    EXPECT_TRUE(b.data().remove(moving));
  });
  const auto report = a.dagda_node().check_heads();
  b.interpose({});
  EXPECT_GE(asked.load(), 1u) << "the member was never asked, so nothing moved";
  EXPECT_TRUE(report.finished);
  EXPECT_FALSE(finding(report, moving)) << "an object held throughout was said to be lost";
  b.stop();
  a.stop();
}

// The head that names it is replaced while the members are asked: what only that head named may rightly be gone.
TEST(NodeHeadCheck, WhatOnlyAHeadReplacedDuringTheCheckNamedIsNotReported) {
  Cluster cluster;
  auto& a = cluster.add("a", one_copy());
  auto& b = cluster.add("b", one_copy());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto space = open_space(a);
  const auto gone = object_on(a, 22, false);
  const auto kept = object_on(a, 23, false);
  put(a, space, "k", {ref_to(gone, false)});
  ASSERT_TRUE(a.data().remove(gone));
  std::atomic_size_t asked{0};
  when_asked(b, [&] {
    if (!asked.fetch_add(1)) put(a, space, "k", {ref_to(kept, false)});
  });
  const auto report = a.dagda_node().check_heads();
  b.interpose({});
  EXPECT_GE(asked.load(), 1u) << "the member was never asked, so no head was replaced";
  EXPECT_TRUE(report.clean()) << "reported against a head that no longer stands";
  EXPECT_EQ(report.spaces, open_on(a).spaces);
  EXPECT_EQ(report.heads, open_on(a).heads);
  b.stop();
  a.stop();
}

// A space written to at every question is checked all the same when nothing it names is missing; with something
// missing under heads that never stand still, it is said not to have been checked.
void a_space_always_written_to(bool missing) {
  Cluster cluster;
  auto& a = cluster.add("a", one_copy());
  auto& b = cluster.add("b", one_copy());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto space = open_space(a);
  const auto named = object_on(b, 24, false);
  put(a, space, "k", {ref_to(named, false)});
  ASSERT_FALSE(a.data().has(named)) << "held here too, so the member is not asked";
  if (missing) {
    ASSERT_TRUE(b.data().remove(named));
  }
  std::atomic_size_t asked{0};
  when_asked(b, [&] { put(a, space, "m" + std::to_string(asked.fetch_add(1)), {}); });
  const auto report = a.dagda_node().check_heads();
  b.interpose({});
  EXPECT_GE(asked.load(), 1u) << "the member was never asked, so nothing was written";
  EXPECT_TRUE(report.finished);
  EXPECT_FALSE(finding(report, named));
  EXPECT_EQ(report.spaces, open_on(a).spaces - (missing ? 1u : 0u));
  ASSERT_EQ(report.not_checked.size(), missing ? 1u : 0u);
  if (missing) {
    EXPECT_EQ(report.not_checked.front().space, space_name);
  }
  EXPECT_EQ(report.clean(), !missing);
  b.stop();
  a.stop();
}
TEST(NodeHeadCheck, ASpaceAlwaysWrittenToThatLacksNothingIsChecked) { a_space_always_written_to(false); }
TEST(NodeHeadCheck, ASpaceAlwaysWrittenToThatLacksSomethingIsNotChecked) { a_space_always_written_to(true); }

// Two objects of two classes are two questions; a member that never answers is waited for once.
TEST(NodeHeadCheck, AMemberThatDoesNotAnswerIsWaitedForOnce) {
  dannan::test::Gate held;
  Cluster cluster;
  auto& a = cluster.add("a", one_copy());
  auto& b = cluster.add("b", one_copy());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto space = open_space(a);
  const auto data = object_on(a, 25, false);
  const auto control = object_on(a, 26, true);
  put(a, space, "k", {ref_to(data, false), ref_to(control, true, 1)});
  ASSERT_TRUE(a.data().remove(data));
  ASSERT_TRUE(a.control().remove(control));
  dannan::test::GateOpener opener(held);
  when_asked(b, [&] { held.enter_and_wait(); });
  const auto report = a.dagda_node().check_heads({.call = 300ms});
  EXPECT_TRUE(report.finished);
  EXPECT_EQ(b.calls_of(store::message::check_objects), 1u);
  for (const auto& id : {data, control}) {
    const auto* found = finding(report, id);
    EXPECT_TRUE(found);
    if (found) {
      EXPECT_EQ(found->state, HeadObjectState::unknown) << "silence was read as an answer";
      EXPECT_EQ(found->waiting, std::vector<contract::NodeId>{b.id()});
    }
  }
  held.open();
  b.interpose({});
  b.stop();
  a.stop();
}

// Not running, there is nothing to check.
TEST(NodeHeadCheck, ANodeThatHasStoppedRefusesTheCheck) {
  Cluster cluster;
  auto& a = cluster.add("a", one_copy());
  a.start();
  auto& node = a.dagda_node();
  EXPECT_TRUE(node.check_heads().finished);
  node.stop();
  EXPECT_THROW((void)node.check_heads(), std::logic_error);
  a.stop();
}

std::map<std::filesystem::path, std::string> files_under(const std::vector<std::filesystem::path>& roots) {
  std::map<std::filesystem::path, std::string> out;
  for (const auto& root : roots)
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
      if (!entry.is_regular_file()) continue;
      std::ifstream in(entry.path(), std::ios::binary);
      out[entry.path()] = std::string(std::istreambuf_iterator<char>(in), {});
    }
  return out;
}

// The check opens no store beside the node's own: opening one removes what is half written and cuts a torn pack,
// which on a running node are writes under way.
TEST(NodeHeadCheck, WhatIsHalfWrittenInTheStoresIsLeftByteForByte) {
  Cluster cluster;
  auto options = one_copy();
  options.packed = true;
  options.pack_target_size = 64 * 1024;
  auto& a = cluster.add("a", options);
  a.start();
  const auto space = open_space(a);
  const auto lost = object_on(a, 16, false);
  const auto lost_control = object_on(a, 17, true);
  put(a, space, "k", {ref_to(lost, false), ref_to(lost_control, true, 1), ref_to(object_on(a, 18, false), false, 2)});
  ASSERT_TRUE(a.data().remove(lost));
  ASSERT_TRUE(a.control().remove(lost_control));

  // The roots of the CONTROL store and of the DATA backend: each has its packs beside its objects.
  std::vector<std::filesystem::path> roots;
  for (const auto& under : {a.state(), a.backend()})
    for (const auto& entry : std::filesystem::recursive_directory_iterator(under))
      if (entry.is_directory() && entry.path().filename() == "packs" && std::filesystem::is_directory(entry.path().parent_path() / "objects"))
        roots.push_back(entry.path().parent_path());
  std::sort(roots.begin(), roots.end());
  roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
  ASSERT_GE(roots.size(), 2u) << "not both stores were found";
  for (const auto& root : roots) {
    std::ofstream(root / "objects" / "half.tmp", std::ios::binary) << "half an object";
    std::ofstream(root / "packs" / ".compact-1-9.tmp", std::ios::binary) << "half a pack";
    // Shorter than a record's header, in a pack this node never comes to.
    std::ofstream(root / "packs" / "pack-00000000000000900000.pack", std::ios::binary) << "torn";
  }
  const auto before = files_under(roots);
  const auto claimed = a.claims().claim_objects(RetentionClass::data) + a.claims().claim_objects(RetentionClass::control);
  const auto head = head_of(a, space);

  const auto report = a.dagda_node().check_heads();
  EXPECT_TRUE(report.finished);
  EXPECT_TRUE(finding(report, lost));
  EXPECT_TRUE(finding(report, lost_control));
  const auto after = files_under(roots);
  EXPECT_EQ(after.size(), before.size()) << "a file was made or removed";
  for (const auto& [path, bytes] : before) {
    const auto now = after.find(path);
    ASSERT_NE(now, after.end()) << path.filename() << " was removed";
    EXPECT_TRUE(now->second == bytes) << path.filename() << " was changed";
  }
  EXPECT_EQ(a.claims().claim_objects(RetentionClass::data) + a.claims().claim_objects(RetentionClass::control), claimed);
  EXPECT_EQ(head_of(a, space), head);
  a.stop();
}

}  // namespace
}  // namespace dagda
