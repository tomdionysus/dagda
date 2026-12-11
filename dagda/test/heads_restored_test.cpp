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
#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

#include "dagda/heads/own_files.h"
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

Space& opened(test::ClusterNode& node) {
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

}  // namespace
}  // namespace dagda::heads
