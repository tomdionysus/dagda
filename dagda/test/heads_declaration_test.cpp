//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A space that says its values name every object it refers to (HeadFields::values_say_references):
// who may turn that on, that it is never turned off, and that no value which cannot say all its
// references enters it by a commit. The neutral owner's flag is its note "declared"; an item that
// cannot say all has the top bit of its weight set.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "dagda/context.h"
#include "dagda/heads/control_node_store.h"
#include "dagda/heads/exchange.h"
#include "dagda/heads/space.h"
#include "dagda/node.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/heads.h"
#include "dagda/test/fixtures/heads_merge.h"
#include "dagda/test/fixtures/heads_space.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace dagda::heads {
namespace {

using namespace std::chrono_literals;
using test::author;
using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;
using test::commit_record;
using test::declared_note;
using test::make_group;
using test::neutral_mutation;
using test::neutral_tree;
using test::NeutralCodec;
using test::NeutralEditing;
using test::NeutralEntries;
using test::NeutralHead;
using test::NeutralItem;
using test::NeutralMerge;
using test::record_after;
using test::record_of;
using test::SpaceBed;
using test::stamped_mutation;

const std::string space_name = "test/neutral";

NeutralItem unsaid(uint64_t seed) {
  auto item = make_group(seed);
  item.weight |= test::unsaid_bit;
  return item;
}

bool declared(const Record& record) {
  const auto codec = NeutralCodec();
  return codec.head_fields(codec.decode_full(record.payload)).values_say_references;
}

// A head that says it is declared, made by hand and standing here, as one that arrived.
Record stand_declared(SpaceBed& bed, Space& space, const NeutralEntries& entries = {{"a", make_group(1)}}) {
  NeutralHead head;
  head.floor = 1;
  head.notes.set("padding", std::string(1024, '.'));
  head.notes.set(declared_note, "yes");
  const auto writer = bed.store.factory()();
  head.root = neutral_tree().build(entries, *writer);
  auto record = record_of(2, bed.bed.genesis().hash, head);
  commit_record(space.replica(), record);
  return record;
}

MutationFactory declaring() {
  return neutral_mutation([](NeutralEditing& editing) { editing.set_note(declared_note, "yes"); });
}
MutationFactory writing(std::string key, NeutralItem item) {
  return neutral_mutation([key = std::move(key), item = std::move(item)](NeutralEditing& editing) { editing.delta.upsert_keys[key] = item; });
}

// Why `call` was refused; empty when it was not.
template <class Call>
std::string refusal(Call&& call) {
  try {
    (void)call();
  } catch (const std::exception& error) {
    return error.what();
  }
  return {};
}
bool names(const std::string& why, const std::string& what) { return why.find(what) != std::string::npos; }

TEST(HeadsDeclaration, IsNotTurnedOnWhereTheSpaceWasNotOpenedWithIt) {
  SpaceBed bed;
  auto space = bed.open();
  bed.found(*space);
  const auto before = space->replica().committed();
  const auto why = refusal([&] { return space->mutate_delta(declaring()); });
  EXPECT_TRUE(names(why, "values_say_references")) << why;
  EXPECT_TRUE(names(why, space_name)) << why;
  EXPECT_EQ(space->replica().committed().hash, before.hash);
}

TEST(HeadsDeclaration, IsTurnedOnByOneCommitAndNeverOff) {
  SpaceBed bed;
  bed.spec.values_say_references = true;
  auto space = bed.open();
  bed.found(*space);
  const auto on = space->mutate_delta(declaring());
  EXPECT_EQ(on.kind, CommitOutcome::Kind::committed);
  EXPECT_TRUE(declared(space->replica().committed()));
  const auto why = refusal([&] { return space->mutate_delta(neutral_mutation([](NeutralEditing& editing) { editing.erase_note(declared_note); })); });
  EXPECT_TRUE(names(why, "never turned off")) << why;
  EXPECT_EQ(space->replica().committed().hash, on.record.hash);
}

TEST(HeadsDeclaration, IsRefusedNamingTheFirstKeyWhoseValueCannotSayAll) {
  SpaceBed bed;
  bed.spec.values_say_references = true;
  auto space = bed.open();
  bed.found(*space, {{"a", make_group(1)}, {"m", unsaid(2)}, {"z", unsaid(3)}});
  const auto before = space->replica().committed();
  const auto why = refusal([&] { return space->mutate_delta(declaring()); });
  EXPECT_TRUE(names(why, "'m'")) << why;
  EXPECT_EQ(space->replica().committed().hash, before.hash);
  // Written again so that they say all, in the commit that turns it on.
  const auto on = space->mutate_delta(neutral_mutation([](NeutralEditing& editing) {
    editing.set_note(declared_note, "yes");
    editing.delta.upsert_keys["m"] = make_group(2);
    editing.delta.upsert_keys["z"] = make_group(3);
  }));
  EXPECT_EQ(on.kind, CommitOutcome::Kind::committed);
  EXPECT_TRUE(declared(space->replica().committed()));
}

// The commit that writes such a value is refused; one elsewhere is not refused for a value that came
// by a merge from a side that had not turned it on yet, though both lie in one leaf.
TEST(HeadsDeclaration, OnceOnACommitWritesNoValueThatCannotSayAll) {
  SpaceBed bed;
  bed.spec.values_say_references = true;
  auto space = bed.open();
  stand_declared(bed, *space, {{"a", make_group(1)}, {"m", unsaid(2)}});
  const auto elsewhere = space->mutate_delta(writing("a", make_group(7)));
  EXPECT_EQ(elsewhere.kind, CommitOutcome::Kind::committed);
  const auto why = refusal([&] { return space->mutate_delta(writing("b", unsaid(4))); });
  EXPECT_TRUE(names(why, "'b'")) << why;
  EXPECT_EQ(space->replica().committed().hash, elsewhere.record.hash);
  const auto rewritten = refusal([&] { return space->mutate_delta(writing("m", unsaid(5))); });
  EXPECT_TRUE(names(rewritten, "'m'")) << rewritten;
  EXPECT_EQ(space->mutate_delta(writing("m", make_group(6))).kind, CommitOutcome::Kind::committed);
}

TEST(HeadsDeclaration, ADeclaredSpaceIsNotOpenedWithoutIt) {
  SpaceBed bed;
  {
    auto space = bed.open();
    stand_declared(bed, *space);
  }
  const auto why = refusal([&] { return bed.open(); });
  EXPECT_TRUE(names(why, "values_say_references")) << why;
  EXPECT_TRUE(names(why, space_name)) << why;
  bed.spec.values_say_references = true;
  EXPECT_EQ(refusal([&] { return bed.open(); }), "");
}

TEST(HeadsDeclaration, APeersDeclaredHeadIsNotAdmittedWithoutIt) {
  for (const bool opened_with : {false, true}) {
    SpaceBed bed;
    bed.spec.values_say_references = opened_with;
    auto space = bed.open();
    auto offered = bed.found(*space);
    offered.notes.set(declared_note, "yes");
    offered.clock[author(2)] = 1;
    const auto record = record_after(space->replica().committed(), test::neutral_payload(offered));
    ASSERT_TRUE(space->replica().store_commit(record));
    const auto why = space->admit(record.hash, author(2));
    EXPECT_EQ(why.has_value(), !opened_with);
    if (why) {
      EXPECT_TRUE(names(*why, "values_say_references")) << *why;
    }
  }
}

// ---- With an exchange -------------------------------------------------------

ClusterNodeOptions solo(SpaceSpec spec) {
  ClusterNodeOptions out;
  out.spaces = {std::move(spec)};
  out.exchange.write_copies = 1;
  out.exchange.view_ttl = 0ms;
  return out;
}

Exchange& exchange_on(ClusterNode& node) {
  auto* found = node.dagda_node().spaces()->exchange(node.api().heads().id_of(space_name));
  if (!found) throw std::runtime_error("not open");
  return *found;
}

Space& space_on(ClusterNode& node) {
  auto* found = node.dagda_node().spaces()->find(node.api().heads().id_of(space_name));
  if (!found) throw std::runtime_error("not open");
  return *found;
}

// A merge that loses what one side declared.
class ForgettingMerge final : public NeutralMerge {
 public:
  explicit ForgettingMerge(bool forget) : _forget(forget) {}
  Result merge(const std::optional<State>& base, const MergeHeads& heads) const override {
    auto result = NeutralMerge::merge(base, heads);
    if (!result.state) return result;
    auto next = std::make_shared<NeutralHead>(*NeutralCodec::as_head(result.state));
    if (_forget)
      next->notes.erase(declared_note);
    else
      next->notes.set(declared_note, "yes");
    result.state = std::move(next);
    // The note is not in the owner's delta: the whole record says it.
    result.delta.clear();
    return result;
  }

 private:
  const bool _forget;
};

TEST(HeadsDeclaration, AMergeKeepsWhatEitherSideDeclared) {
  for (const bool forget : {true, false}) {
    auto spec = test::reconciling_spec(space_name, std::make_shared<ForgettingMerge>(forget));
    spec.values_say_references = true;
    Cluster cluster;
    auto& node = cluster.add("a", solo(std::move(spec)));
    node.start();
    auto& space = space_on(node);
    const auto base = space.mutate_delta(stamped_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["b"] = make_group(2); })).record;
    (void)space.mutate_delta(stamped_mutation([](NeutralEditing& editing) { editing.set_note(declared_note, "yes"); }));
    // Another author's change to what stood before it was declared, holding a value that cannot say all.
    auto nodes = ControlTreeNodeStore::for_commit(node.control(), node.store());
    const auto base_head = NeutralCodec::as_head(NeutralCodec().decode_full(base.payload));
    const auto branch = test::neutral_branch(base, *base_head, Dot{NodeId::random(), 1}, {{"m", unsaid(3)}}, {}, nodes);
    ASSERT_TRUE(space.replica().store_commit(branch.record));
    ASSERT_TRUE(space.accept(Acceptance{branch.record.generation, branch.record.hash, 1, {node.id()}}));
    ASSERT_EQ(space.replica().accepted_heads().size(), 2U);

    // A read whose merge cannot be made serves this node's own head, and its answer says so, through the space
    // and through the API (the maintainer, 2026-12-29: "Answer says so"); one whose merge stands says nothing.
    EXPECT_EQ(refusal([&] { return space.converged(); }), "");
    const auto view = space.converged();
    const auto read = node.api().heads().read(node.api().heads().id_of(space_name), HeadRead::converged, 10s);
    ASSERT_TRUE(read.finished) << read.why;
    ASSERT_TRUE(read.view.has_value());
    if (forget) {
      EXPECT_TRUE(names(view.short_why, "own head")) << "the space's answer: " << view.short_why;
      EXPECT_TRUE(names(view.short_why, "declared")) << "the space's answer: " << view.short_why;
      EXPECT_TRUE(names(read.view->short_why, "own head")) << "the API's answer: " << read.view->short_why;
      EXPECT_TRUE(names(read.view->short_why, "declared")) << "the API's answer: " << read.view->short_why;
      EXPECT_EQ(view.from, ViewFrom::own_head_after_failure);
      EXPECT_EQ(read.view->from, ViewFrom::own_head_after_failure);
    } else {
      EXPECT_EQ(view.short_why, "");
      EXPECT_EQ(read.view->short_why, "");
      EXPECT_EQ(view.from, ViewFrom::converged);
      EXPECT_EQ(read.view->from, ViewFrom::converged);
    }
    const auto why = refusal([&] {
      exchange_on(node).repair_once();
      return true;
    });
    const auto heads = space.replica().accepted_heads();
    if (forget) {
      EXPECT_EQ(heads.size(), 2U) << "the merge that lost it was taken";
      EXPECT_TRUE(names(why, "declared")) << why;
    } else {
      EXPECT_EQ(why, "");
      ASSERT_EQ(heads.size(), 1U);
      EXPECT_TRUE(declared(heads.front()));
    }
  }
}

// A merge the owner cannot make until it is told it can.
class NoMergeYet final : public NeutralMerge {
 public:
  explicit NoMergeYet(std::shared_ptr<std::atomic_bool> can) : _can(std::move(can)) {}
  Result merge(const std::optional<State>& base, const MergeHeads& heads) const override {
    if (_can->load()) return NeutralMerge::merge(base, heads);
    Result result;
    result.why = "the owner cannot merge these now";
    return result;
  }

 private:
  std::shared_ptr<std::atomic_bool> _can;
};

TEST(HeadsDeclaration, AReadWhoseMergeCannotBeMadeSaysItServedThisNodesOwnHead) {
  // The read sets the other head aside and serves this node's own: the answer says so, through the space and
  // through the API, and so does every read the same view serves (the maintainer, 2026-12-29: "Answer says so").
  const auto can = std::make_shared<std::atomic_bool>(false);
  Cluster cluster;
  auto& node = cluster.add("a", solo(test::reconciling_spec(space_name, std::make_shared<NoMergeYet>(can))));
  node.start();
  auto& space = space_on(node);
  const auto base = space.mutate_delta(stamped_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["b"] = make_group(2); })).record;
  (void)space.mutate_delta(stamped_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["c"] = make_group(3); }));
  auto nodes = ControlTreeNodeStore::for_commit(node.control(), node.store());
  const auto base_head = NeutralCodec::as_head(NeutralCodec().decode_full(base.payload));
  const auto branch = test::neutral_branch(base, *base_head, Dot{NodeId::random(), 1}, {{"m", unsaid(4)}}, {}, nodes);
  ASSERT_TRUE(space.replica().store_commit(branch.record));
  ASSERT_TRUE(space.accept(Acceptance{branch.record.generation, branch.record.hash, 1, {node.id()}}));
  ASSERT_EQ(space.replica().accepted_heads().size(), 2U);

  const auto id = node.api().heads().id_of(space_name);
  for (int round = 0; round < 2; ++round) {
    const auto view = space.converged();
    EXPECT_TRUE(names(view.short_why, "own head")) << "round " << round << ", the space's answer: " << view.short_why;
    EXPECT_EQ(view.from, ViewFrom::own_head_after_failure) << "round " << round << ", the space's answer";
    const auto read = node.api().heads().read(id, HeadRead::converged, 10s);
    ASSERT_TRUE(read.finished) << read.why;
    ASSERT_TRUE(read.view.has_value());
    EXPECT_TRUE(names(read.view->short_why, "own head")) << "round " << round << ", the API's answer: " << read.view->short_why;
    EXPECT_EQ(read.view->from, ViewFrom::own_head_after_failure) << "round " << round << ", the API's answer";
    const auto current = node.api().heads().read(id, HeadRead::current, 10s);
    ASSERT_TRUE(current.view.has_value());
    EXPECT_TRUE(names(current.view->short_why, "own head")) << "round " << round << ", the current view: " << current.view->short_why;
    EXPECT_EQ(current.view->from, ViewFrom::own_head_after_failure) << "round " << round << ", the current view";
  }

  // The label does not outlive its cause: once the head set aside is back (as a change of membership
  // brings it) and the merge can be made, the next read merges and says so.
  can->store(true);
  space.replica().clear_set_aside();
  const auto merged = node.api().heads().read(id, HeadRead::converged, 10s);
  ASSERT_TRUE(merged.finished) << merged.why;
  ASSERT_TRUE(merged.view.has_value());
  EXPECT_EQ(merged.view->from, ViewFrom::converged);
  EXPECT_EQ(merged.view->short_why, "");
  EXPECT_EQ(space.replica().accepted_heads().size(), 1U) << "the heads were not merged";
  const auto after = node.api().heads().read(id, HeadRead::current, 10s);
  ASSERT_TRUE(after.view.has_value());
  EXPECT_EQ(after.view->from, ViewFrom::converged);
  EXPECT_EQ(node.api().heads().read(id, HeadRead::local, 10s).view->from, ViewFrom::held);
}

TEST(HeadsDeclaration, AReadWhoseSetAsideExpiresSaysConvergedAgain) {
  // The other way a set-aside ends: its head is dropped once it has stood aside for the absence horizon,
  // the merge never made. The next read serves the one head left, and says it converged, not that a
  // merge failed (the coordinator, 2026-12-29: a label cannot stick past its cause).
  const auto can = std::make_shared<std::atomic_bool>(false);
  dannan::test::SteppedWall wall;
  Cluster cluster;
  auto options = solo(test::reconciling_spec(space_name, std::make_shared<NoMergeYet>(can)));
  options.wall = &wall;
  options.garbage_grace = 1h;
  auto& node = cluster.add("a", options);
  node.start();
  auto& space = space_on(node);
  const auto base = space.mutate_delta(stamped_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["b"] = make_group(2); })).record;
  (void)space.mutate_delta(stamped_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["c"] = make_group(3); }));
  auto nodes = ControlTreeNodeStore::for_commit(node.control(), node.store());
  const auto base_head = NeutralCodec::as_head(NeutralCodec().decode_full(base.payload));
  const auto branch = test::neutral_branch(base, *base_head, Dot{NodeId::random(), 1}, {{"m", unsaid(4)}}, {}, nodes);
  ASSERT_TRUE(space.replica().store_commit(branch.record));
  ASSERT_TRUE(space.accept(Acceptance{branch.record.generation, branch.record.hash, 1, {node.id()}}));
  ASSERT_EQ(space.replica().accepted_heads().size(), 2U);

  const auto id = node.api().heads().id_of(space_name);
  const auto aside = node.api().heads().read(id, HeadRead::converged, 10s);
  ASSERT_TRUE(aside.view.has_value());
  ASSERT_EQ(aside.view->from, ViewFrom::own_head_after_failure);
  ASSERT_GT(space.replica().set_aside_generation(), 0U);

  // Within the horizon nothing goes and the label stands.
  wall.advance(30min);
  exchange_on(node).truncate_history(1, 1);
  EXPECT_EQ(space.replica().accepted_heads().size(), 2U);
  EXPECT_EQ(node.api().heads().read(id, HeadRead::converged, 10s).view->from, ViewFrom::own_head_after_failure);

  wall.advance(31min);
  exchange_on(node).truncate_history(1, 1);
  ASSERT_EQ(space.replica().accepted_heads().size(), 1U) << "the set-aside head was not dropped at the horizon";
  EXPECT_EQ(space.replica().set_aside_generation(), 0U);
  const auto after = node.api().heads().read(id, HeadRead::converged, 10s);
  ASSERT_TRUE(after.finished) << after.why;
  ASSERT_TRUE(after.view.has_value());
  EXPECT_EQ(after.view->from, ViewFrom::converged);
  EXPECT_EQ(after.view->short_why, "");
  const auto current = node.api().heads().read(id, HeadRead::current, 10s);
  ASSERT_TRUE(current.view.has_value());
  EXPECT_EQ(current.view->from, ViewFrom::converged);
  EXPECT_EQ(current.view->short_why, "");
}

TEST(HeadsDeclaration, ACommitWhileAHeadStandsAsideIsNotReadAsConverged) {
  // Review round one, M4: a commit made here installs its view as held, and the next converged read takes
  // it. While the other head still stands aside that read is this node's own head after a failed merge,
  // and says so, through the space and the API, as the read before the commit did. The view lives by a
  // clock that never moves, so every read after the commit is served from the cached view.
  const auto can = std::make_shared<std::atomic_bool>(false);
  dannan::test::SteppedTime view_time;
  Cluster cluster;
  auto options = solo(test::reconciling_spec(space_name, std::make_shared<NoMergeYet>(can)));
  options.exchange.view_ttl = 250ms;
  options.exchange.view_time = &view_time;
  auto& node = cluster.add("a", options);
  node.start();
  auto& space = space_on(node);
  const auto base = space.mutate_delta(stamped_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["b"] = make_group(2); })).record;
  (void)space.mutate_delta(stamped_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["c"] = make_group(3); }));
  auto nodes = ControlTreeNodeStore::for_commit(node.control(), node.store());
  const auto base_head = NeutralCodec::as_head(NeutralCodec().decode_full(base.payload));
  const auto branch = test::neutral_branch(base, *base_head, Dot{NodeId::random(), 1}, {{"m", unsaid(4)}}, {}, nodes);
  ASSERT_TRUE(space.replica().store_commit(branch.record));
  ASSERT_TRUE(space.accept(Acceptance{branch.record.generation, branch.record.hash, 1, {node.id()}}));
  const auto id = node.api().heads().id_of(space_name);
  ASSERT_EQ(node.api().heads().read(id, HeadRead::converged, 10s).view->from, ViewFrom::own_head_after_failure);
  ASSERT_GT(space.replica().set_aside_generation(), 0U);

  (void)space.mutate_delta(stamped_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["d"] = make_group(5); }));
  ASSERT_GT(space.replica().set_aside_generation(), 0U) << "the commit ended the set-aside; the case proves nothing";
  for (int round = 0; round < 2; ++round) {
    const auto view = space.converged();
    EXPECT_EQ(view.from, ViewFrom::own_head_after_failure) << "round " << round << ", the space's answer after a commit";
    EXPECT_TRUE(names(view.short_why, "own head")) << "round " << round << ", the space's answer: " << view.short_why;
    const auto read = node.api().heads().read(id, HeadRead::converged, 10s);
    ASSERT_TRUE(read.view.has_value());
    EXPECT_EQ(read.view->from, ViewFrom::own_head_after_failure) << "round " << round << ", the API's answer after a commit";
    const auto current = node.api().heads().read(id, HeadRead::current, 10s);
    ASSERT_TRUE(current.view.has_value());
    EXPECT_EQ(current.view->from, ViewFrom::own_head_after_failure) << "round " << round << ", the current view after a commit";
  }
}

TEST(HeadsDeclaration, ACatchUpReadCutShortWhileAHeadStandsAsideIsAFailure) {
  // Review round one, M5: a catch-up read whose view is this node's own head only because the other
  // head stands aside asks no catch-up again; one that was also cut short by a peer it could not hear
  // has not fetched, and is a failure, retried, whatever the view's label. Here the peer refuses the
  // whole read, so the read cuts it off and settles on this node alone: no why, only the member unheard.
  const auto can = std::make_shared<std::atomic_bool>(false);
  Cluster cluster;
  auto options = solo(test::reconciling_spec(space_name, std::make_shared<NoMergeYet>(can)));
  auto& node = cluster.add("a", options);
  auto& peer = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto& space = space_on(node);
  const auto base = space.mutate_delta(stamped_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["b"] = make_group(2); })).record;
  (void)space.mutate_delta(stamped_mutation([](NeutralEditing& editing) { editing.delta.upsert_keys["c"] = make_group(3); }));
  auto nodes = ControlTreeNodeStore::for_commit(node.control(), node.store());
  const auto base_head = NeutralCodec::as_head(NeutralCodec().decode_full(base.payload));
  const auto branch = test::neutral_branch(base, *base_head, Dot{NodeId::random(), 1}, {{"m", unsaid(4)}}, {}, nodes);
  ASSERT_TRUE(space.replica().store_commit(branch.record));
  ASSERT_TRUE(space.accept(Acceptance{branch.record.generation, branch.record.hash, 1, {node.id()}}));
  const auto id = node.api().heads().id_of(space_name);
  ASSERT_EQ(node.api().heads().read(id, HeadRead::converged, 10s).view->from, ViewFrom::own_head_after_failure);
  ASSERT_GT(space.replica().set_aside_generation(), 0U);

  // The peer now refuses every request: every read of it fails.
  peer.interpose([](dannan::net::MessageType, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
    return dannan::net::Handled::failed(503, "silenced", "silenced by the test");
  });
  auto& exchange = exchange_on(node);
  const auto failed_before = exchange.catch_up_failures();
  exchange.note_behind(Acceptance{branch.record.generation + 1, Hash256{}, 1, {peer.id()}});
  EXPECT_TRUE(test::wait_until([&] { return exchange.catch_up_failures() > failed_before; }, 15s))
      << exchange.catch_ups() << " catch-up reads ran, none counted as failed: the set-aside label hid a read cut short";
  ASSERT_GT(space.replica().set_aside_generation(), 0U) << "the set-aside ended; the case proves nothing";
}

std::function<State(TreeNodeStore&)> founding_declared(NeutralEntries entries) {
  return [entries = std::move(entries)](TreeNodeStore& nodes) -> State {
    auto head = std::make_shared<NeutralHead>(*NeutralCodec::as_head(test::neutral_founding(entries)(nodes)));
    head->notes.set(declared_note, "yes");
    return head;
  };
}

TEST(HeadsDeclaration, NoSpaceIsFoundedDeclaredWithoutItOrWithAValueThatCannotSayAll) {
  struct Case {
    bool opened_with;
    NeutralItem item;
    std::string named;
  };
  for (const auto& one : {Case{false, make_group(1), "values_say_references"}, Case{true, unsaid(1), "'a'"}, Case{true, make_group(1), ""}}) {
    auto spec = test::reconciling_spec(space_name);
    spec.values_say_references = one.opened_with;
    spec.founding = founding_declared({{"a", one.item}});
    Cluster cluster;
    auto& node = cluster.add("a", solo(std::move(spec)));
    node.start();
    auto& space = space_on(node);
    const auto why = refusal([&] { return space.converged(); });
    if (one.named.empty()) {
      EXPECT_EQ(why, "");
      EXPECT_TRUE(declared(space.replica().committed()));
    } else {
      EXPECT_TRUE(names(why, one.named)) << why;
      EXPECT_LE(space.replica().committed().generation, 1U);
    }
  }
}

TEST(HeadsDeclaration, NoNodeLocalSpaceIsFoundedDeclaredWithoutIt) {
  Cluster cluster;
  auto& node = cluster.add("a");
  cluster.start_all();
  auto spec = test::founded_spec("test/local");
  spec.policy = Policy::node_local();
  spec.founding = founding_declared({{"a", make_group(1)}});
  const auto refused = node.api().heads().open(spec, 10s);
  EXPECT_FALSE(refused.opened);
  EXPECT_TRUE(names(refused.why, "values_say_references")) << refused.why;
  spec.values_say_references = true;
  const auto opened = node.api().heads().open(spec, 10s);
  EXPECT_TRUE(opened.opened) << opened.why;
}

}  // namespace
}  // namespace dagda::heads
