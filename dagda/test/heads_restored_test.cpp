//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A running node whose state directory is a backup put back (TODO/2026-12-11-restored-node.md,
// part A), on the file system the suite runs on: real copies, real births.

#include <gtest/gtest.h>

#include <algorithm>
#include <boost/asio/io_context.hpp>
#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

#include "dagda/heads/own_files.h"
#include "dagda/heads/sealed_file.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/heads_space.h"

namespace dagda::heads {
namespace {

using namespace std::chrono_literals;
using Opened = OwnFiles::Opened;
using test::make_group;
using test::neutral_mutation;
using test::NeutralEditing;

constexpr auto deep = std::filesystem::copy_options::recursive;

// The state as it stands, copied away with the node stopped, and the node started again.
void back_up(test::ClusterNode& node, const std::filesystem::path& to) {
  node.stop();
  std::filesystem::copy(node.state(), to, deep);
  node.start();
}

void restore(test::ClusterNode& node, const std::filesystem::path& from) {
  node.stop();
  std::filesystem::remove_all(node.state());
  std::filesystem::copy(from, node.state(), deep);
  node.start();
}

// The space, opened if this run of the node has not opened it yet: a second open is refused.
Space& opened(test::ClusterNode& node) {
  const auto id = node.api().heads().id_of("test/restored");
  if (auto* open = node.dagda_node().spaces()->find(id)) return *open;
  const auto result = node.api().heads().open(test::founded_spec("test/restored"), 10s);
  EXPECT_TRUE(result.opened) << result.why;
  auto* space = node.dagda_node().spaces()->find(result.space);
  if (!space) throw std::runtime_error("not open");
  return *space;
}

MutationEvidence put(test::ClusterNode& node, const std::string& key) {
  return node.api().heads().mutate_delta(node.api().heads().id_of("test/restored"),
                                         neutral_mutation([&](NeutralEditing& editing) { editing.delta.upsert_keys[key] = make_group(1); }), 10s);
}

bool holds(const std::vector<NodeId>& ids, const NodeId& id) { return std::ranges::find(ids, id) != ids.end(); }
bool holds_path(const std::vector<std::filesystem::path>& paths, const std::filesystem::path& path) { return std::ranges::find(paths, path) != paths.end(); }

TEST(NodeHeadsRestored, ANodeWithHeadsOffFindsItsStateCopiedBack) {
  test::Cluster cluster;
  test::ClusterNodeOptions options;
  options.heads = false;
  auto& a = cluster.add("a", options);
  a.start();
  EXPECT_EQ(a.dagda_node().own_files().opened(), Opened::own) << "begun here";
  a.restart();
  EXPECT_EQ(a.dagda_node().own_files().opened(), Opened::own);
  dannan::test::TempDir saved;
  back_up(a, saved.path() / "state");
  EXPECT_EQ(a.dagda_node().own_files().opened(), Opened::own) << "copied away, not put back";

  restore(a, saved.path() / "state");
  EXPECT_EQ(a.dagda_node().own_files().opened(), Opened::copy);
  const auto marks = a.dagda_node().own_files().marks();
  ASSERT_EQ(marks.size(), 1U);
  EXPECT_EQ(marks[0].by, RestoredBy::copy);
  EXPECT_FALSE(marks[0].old_author || marks[0].new_author) << "the directory has no author";
  a.restart();
  EXPECT_EQ(a.dagda_node().own_files().opened(), Opened::own);
  EXPECT_EQ(a.dagda_node().own_files().marks(), marks) << "until it is cleared";
}

// The same files under another name are no copy.
TEST(NodeHeadsRestored, AStateDirectoryMovedAwayAndBackIsItsOwn) {
  test::Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  a.stop();
  const auto aside = a.state().parent_path() / "aside";
  std::filesystem::rename(a.state(), aside);
  std::filesystem::rename(aside, a.state());
  a.start();
  EXPECT_EQ(a.dagda_node().own_files().opened(), Opened::own);
}

TEST(NodeHeadsRestored, AStateFromBeforeTheRecordCannotTellOnceOnly) {
  test::Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  a.stop();
  ASSERT_TRUE(std::filesystem::remove(a.state() / "ledger" / "own.meta"));
  a.start();
  EXPECT_EQ(a.dagda_node().own_files().opened(), Opened::cannot_tell);
  EXPECT_TRUE(a.dagda_node().own_files().marks().empty());
  a.restart();
  EXPECT_EQ(a.dagda_node().own_files().opened(), Opened::own);
}

// The space takes another author at its open, before any peer is heard and before its first commit,
// so no number it gives again is the old author's.
TEST(NodeHeadsRestored, ASharedSpacePutBackWritesAsAnotherAuthor) {
  test::Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  opened(a);
  ASSERT_TRUE(put(a, "before").finished);
  const auto before = opened(a).replica().own_authors().own;
  dannan::test::TempDir saved;
  back_up(a, saved.path() / "state");
  auto& kept = opened(a);
  EXPECT_EQ(kept.replica().own_authors().own, before) << "a restart alone keeps it";
  ASSERT_TRUE(put(a, "lost").finished);

  restore(a, saved.path() / "state");
  auto& space = opened(a);
  EXPECT_EQ(space.replica().own_files().opened(), Opened::copy);
  const auto marks = space.replica().own_files().marks();
  ASSERT_EQ(marks.size(), 1U);
  const auto after = marks[0].new_author;
  ASSERT_TRUE(marks[0].old_author && after);
  EXPECT_TRUE(holds(before, *marks[0].old_author));
  EXPECT_FALSE(holds(before, *after));
  EXPECT_TRUE(holds(space.replica().own_authors().own, *after));

  ASSERT_TRUE(put(a, "after").finished);
  const auto clock = space.fields(space.local()).clock;
  EXPECT_TRUE(clock.contains(*after)) << "the commit bears the new author";
}

// A backup from before own.meta: none of them, the state directory's, this space's, and those of
// the spaces the node opens itself.
void forget_own(test::ClusterNode& node) {
  const auto space = space_directory(node.state(), node.api().heads().id_of("test/restored")) / "own.meta";
  node.stop();
  std::vector<std::filesystem::path> found;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(node.state()))
    if (entry.path().filename() == "own.meta") found.push_back(entry.path());
  EXPECT_TRUE(holds_path(found, node.state() / "ledger" / "own.meta")) << "the state directory's";
  EXPECT_TRUE(holds_path(found, space)) << "the space's";
  for (const auto& path : found) std::filesystem::remove(path);
  node.start();
}

Restored answer(test::ClusterNode& node) {
  opened(node);
  return node.api().heads().restored(node.api().heads().id_of("test/restored"));
}

// What a host is told, for the space and for the state directory: "cannot tell" is never "own", and
// a restore stands over restarts until its mark is cleared.
TEST(NodeHeadsRestored, AHostIsToldWhatIsKnownAndNoMore) {
  test::Cluster cluster;
  test::ClusterNodeOptions options;
  options.heads = true;
  auto& a = cluster.add("a", options);
  a.start();
  const auto absent = a.api().heads().restored(a.api().heads().id_of("test/not-open"));
  EXPECT_FALSE(absent.finished);
  EXPECT_EQ(absent.answer, RestoreAnswer::cannot_tell);
  EXPECT_FALSE(absent.why.empty());

  for (const auto& told : {answer(a), a.api().state_restored()}) {
    EXPECT_TRUE(told.finished);
    EXPECT_EQ(told.answer, RestoreAnswer::own_unchecked) << "no peer to ask";
    EXPECT_EQ(told.peers_compared, 0U);
    EXPECT_GT(told.own_since_unix_ms, 0U);
  }

  forget_own(a);
  for (const auto& told : {answer(a), a.api().state_restored()}) {
    EXPECT_TRUE(told.finished);
    EXPECT_EQ(told.answer, RestoreAnswer::cannot_tell);
  }
  a.restart();
  EXPECT_EQ(answer(a).answer, RestoreAnswer::own_unchecked);

  dannan::test::TempDir saved;
  back_up(a, saved.path() / "state");
  restore(a, saved.path() / "state");
  const auto space = answer(a);
  const auto state = a.api().state_restored();
  for (const auto& told : {space, state}) {
    EXPECT_EQ(told.answer, RestoreAnswer::restored);
    ASSERT_EQ(told.marks.size(), 1U);
    EXPECT_EQ(told.marks[0].by, RestoredBy::copy);
  }
  a.restart();
  EXPECT_EQ(answer(a).marks, space.marks);
  EXPECT_EQ(a.api().state_restored().marks, state.marks);

  const auto id = a.api().heads().id_of("test/restored");
  EXPECT_FALSE(a.api().heads().clear_restored(id, state.marks[0].id)) << "the other's mark";
  EXPECT_TRUE(a.api().heads().clear_restored(id, space.marks[0].id));
  EXPECT_TRUE(a.api().clear_state_restored(state.marks[0].id));
  EXPECT_EQ(answer(a).answer, RestoreAnswer::own_unchecked);
  EXPECT_EQ(a.api().state_restored().answer, RestoreAnswer::own_unchecked);
}

TEST(NodeHeadsRestored, APeerComparedIsCountedAndWhatItShowsIsPosted) {
  boost::asio::io_context io;  // Outlives the cluster, which may post to it until it stops.
  test::Cluster cluster;
  test::ClusterNodeOptions options;
  options.spaces.push_back(test::founded_spec("test/restored"));
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto id = a.api().heads().id_of("test/restored");
  const auto written = put(b, "theirs");
  ASSERT_TRUE(written.finished) << written.why;
  const auto read = a.api().heads().read(id, dagda::HeadRead::converged, 10s);
  ASSERT_TRUE(read.finished) << read.why;
  const auto before = a.api().heads().restored(id);
  EXPECT_EQ(before.answer, RestoreAnswer::own_checked);
  EXPECT_EQ(before.peers_compared, 1U);

  std::vector<RestoreMark> told;
  const auto watching = a.api().heads().watch_restored(id, io.get_executor(), [&](const RestoreMark& mark) { told.push_back(mark); });
  ASSERT_TRUE(watching.watching) << watching.why;
  // What a peer's head past this node's numbers leads to, as heads_replica_test.cpp shows.
  auto& files = a.dagda_node().spaces()->find(id)->replica().own_files();
  const auto mark = files.found_by_peer(std::nullopt, {});
  EXPECT_TRUE(told.empty()) << "never inline";
  io.poll();
  io.restart();
  EXPECT_EQ(told, std::vector<RestoreMark>{mark});
  const auto after = a.api().heads().restored(id);
  EXPECT_EQ(after.answer, RestoreAnswer::restored);
  EXPECT_EQ(after.marks, told);

  a.api().heads().unwatch_restored(id, watching.token);
  (void)files.found_by_peer(std::nullopt, {});
  io.poll();
  EXPECT_EQ(told.size(), 1U);
  EXPECT_FALSE(a.api().heads().watch_restored(a.api().heads().id_of("test/not-open"), io.get_executor(), [](const RestoreMark&) {}).watching);
}

// The whole of it, on a node that cannot see that it was put back: its first commit bears a number its
// peer holds another commit under. The peer, its history cut above both, lets it go on the clocks
// alone, and the writer is told that its majority was not made. The next commit, with the peer heard,
// stands on both.
TEST(NodeHeadsRestored, ACommitUnderANumberUsedBeforeIsNotAnsweredAsHeldByAMajority) {
  test::Cluster cluster;
  const auto options = [](bool joiner) {
    test::ClusterNodeOptions out;
    auto spec = test::founded_spec("test/restored");
    spec.majority = true;
    out.spaces = {spec};
    out.exchange.write_copies = 1;
    out.exchange.joiner = joiner;
    return out;
  };
  auto& a = cluster.add("a", options(false));
  auto& b = cluster.add("b", options(true));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto id = a.api().heads().id_of("test/restored");
  const auto replica_on = [&](test::ClusterNode& node) -> Replica& { return node.dagda_node().spaces()->find(id)->replica(); };
  const auto before = put(a, "before");
  ASSERT_TRUE(before.finished) << before.why;

  // A backup from before own.meta, and two commits after it: the first under the number the restored
  // node will give again, the second so that b's history, compacted, is cut above that number (where
  // b's history reaches it, the history answers and the clocks are not asked).
  dannan::test::TempDir saved;
  back_up(a, saved.path() / "state");
  for (const auto& entry : std::filesystem::recursive_directory_iterator(saved.path() / "state"))
    if (entry.path().filename() == "own.meta") std::filesystem::remove(entry.path());
  ASSERT_TRUE(cluster.converged());
  const auto numbered = put(a, "numbered");
  ASSERT_TRUE(numbered.finished) << numbered.why;
  const auto lost = put(a, "lost");
  ASSERT_TRUE(lost.finished && lost.outcome) << lost.why;
  ASSERT_EQ(replica_on(b).committed().hash, lost.outcome->record.hash);
  ASSERT_TRUE(replica_on(b).compact_history_if_safe(1, 1));

  // Until it has written, a is told nothing of b's head, whichever way it would come.
  const auto& n = a.options().exchange.numbers;
  const auto refuses = [](std::vector<dannan::net::MessageType> types) {
    return [types = std::move(types)](dannan::net::MessageType type, const dannan::membership::NodeRecord&,
                                      const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
      if (std::ranges::find(types, type) == types.end()) return std::nullopt;
      return dannan::net::Handled::failed(503, "held_back", "held back by the test");
    };
  };
  b.interpose(refuses({n.get_heads, n.get_identity, n.get_committed, n.get_current}));
  a.interpose(refuses({n.notice, n.has_history_entry, n.put_history_entry, n.put_commit, n.accept_commit}));
  restore(a, saved.path() / "state");
  ASSERT_TRUE(cluster.converged());
  ASSERT_EQ(replica_on(a).own_files().opened(), Opened::cannot_tell) << "a sees the copy; the case proves nothing";

  const auto again = put(a, "again");
  EXPECT_FALSE(again.finished) << "answered as held by a node that let it go";
  EXPECT_EQ(replica_on(b).committed().hash, lost.outcome->record.hash);
  EXPECT_TRUE(replica_on(a).own_files().marks().empty()) << "a had heard of b's head; the case proves nothing";

  b.interpose({});
  a.interpose({});
  const auto read = a.api().heads().read(id, dagda::HeadRead::converged, 10s);
  ASSERT_TRUE(read.finished) << read.why;
  const auto after = put(a, "after");
  ASSERT_TRUE(after.finished && after.outcome) << after.why;
  EXPECT_TRUE(replica_on(b).history_contains(after.outcome->record.hash));
  EXPECT_TRUE(replica_on(a).history_is_ancestor(lost.outcome->record.hash, after.outcome->record.hash)) << "what was acknowledged before stands";
}

}  // namespace
}  // namespace dagda::heads
