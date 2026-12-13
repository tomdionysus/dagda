//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Requirement L15: an owner's references counted per object on the state
// device, kept at a root across a restart.
//
// Moved from Macha's tests/test_object_ledger.cpp (develop 5a06d3c), every
// assertion kept: test_reference_counts_follow_and_survive_a_restart. The
// state file's known answer was computed outside both codebases from Macha's
// reference_counts.cpp:17, :109-121 (hashlib for the root id).

#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>

#include "dagda/ledger/reference_counts.h"
#include "dagda/test/fixtures/full_disk.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/root.h"
#include "dannan/encoding/base.h"
#include "dannan/identity/crypto.h"
#include "dannan/net/codec.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::ledger {
namespace {

using test::id_of;
using test::key_of;
using test::quiet_logger;

uint64_t count_of(const ObjectTrie::Snapshot& view, const ObjectId& id) {
  const auto value = view.get(id);
  if (!value) return 0;
  dannan::net::Reader reader(*value);
  return reader.u64();
}

// Each test's root: the file system the counts are written through.
class LedgerReferenceCounts : public ::testing::Test {
 protected:
  dannan::storage::FileSystem& files() { return _ports.files(); }

 private:
  test::TestPorts _ports;
};

// Macha: test_reference_counts_follow_and_survive_a_restart. Counted per
// reference, kept across a reopen at their root, a bad change refused whole,
// an interrupted one leaving no root (the next count walks).
TEST_F(LedgerReferenceCounts, FollowAndSurviveARestart) {
  dannan::test::TempDir dir;
  std::mt19937_64 random(23);
  const auto key = key_of(19);
  const auto a = id_of(random);
  const auto b = id_of(random);
  const auto node = id_of(random);
  const auto root1 = id_of(random);
  const auto root2 = id_of(random);
  {
    ReferenceCounts counts(dir.path() / "referenced", key, 1 << 20, quiet_logger(), files());
    EXPECT_FALSE(counts.root());
    // `a` is shared by two references.
    counts.reset(root1, {a, b, a}, {node}, {3, 3});
    const auto views = counts.views();
    EXPECT_EQ(count_of(views.extents, a), 2u);
    EXPECT_EQ(count_of(views.extents, b), 1u);
    EXPECT_EQ(views.nodes.size(), 1u);
    // One reference to `a` goes, `b` goes: `a` stays, `b` is gone.
    EXPECT_TRUE(counts.change(root2, {}, {a, b}, {}, {}, {1, 1}));
    // The earlier view is frozen.
    EXPECT_EQ(count_of(views.extents, b), 1u);
    // Taking out what is not counted is refused, changing nothing.
    EXPECT_FALSE(counts.change(root1, {}, {b}, {}, {}, {0, 0}));
    EXPECT_EQ(counts.root(), std::optional(root2));
  }
  {
    ReferenceCounts counts(dir.path() / "referenced", key, 1 << 20, quiet_logger(), files());
    EXPECT_EQ(counts.root(), std::optional(root2));
    EXPECT_EQ(counts.totals().entries, 1u);
    const auto views = counts.views();
    EXPECT_EQ(count_of(views.extents, a), 1u);
    EXPECT_FALSE(views.extents.get(b));
    EXPECT_TRUE(views.nodes.get(node).has_value());
  }
  // A change interrupted between its first state write and its last.
  {
    std::ofstream state(dir.path() / "referenced" / "state", std::ios::binary | std::ios::in | std::ios::out);
    state.seekp(8);
    state.put(0);
  }
  ReferenceCounts interrupted(dir.path() / "referenced", key, 1 << 20, quiet_logger(), files());
  EXPECT_FALSE(interrupted.root());
}

// Counts whose replacement failed part of the way stand at no root, in the process as after a restart, until they are
// replaced whole.
TEST_F(LedgerReferenceCounts, AReplacementTheDiskCutShortLeavesNoRoot) {
  dannan::test::TempDir dir;
  std::mt19937_64 random(29);
  const auto a = id_of(random);
  const auto b = id_of(random);
  const auto root1 = id_of(random);
  const auto root2 = id_of(random);
  const auto path = dir.path() / "referenced";
  {
    ReferenceCounts counts(path, key_of(19), 1 << 20, quiet_logger(), files());
    counts.reset(root1, {a, b}, {}, {2, 2});
    {
      const test::FullAt full(path / "state", 1);
      EXPECT_ANY_THROW(counts.reset(root2, {a}, {}, {1, 1}));
    }
    EXPECT_FALSE(counts.root());
    EXPECT_FALSE(ReferenceCounts(path, key_of(19), 1 << 20, quiet_logger(), files()).root());
    counts.reset(root2, {a}, {}, {1, 1});
    EXPECT_EQ(counts.root(), std::optional(root2));
  }
  const ReferenceCounts reopened(path, key_of(19), 1 << 20, quiet_logger(), files());
  EXPECT_EQ(reopened.root(), std::optional(root2));
  EXPECT_EQ(count_of(reopened.views().extents, a), 1u);
  EXPECT_FALSE(reopened.views().extents.get(b));
}

// What an older version left behind a write its disk cut short: part of a frame in the middle of a count trie's
// journal, with a later change behind it, and the state clean. The open cuts the journal there, and the later change
// goes with it.
struct CountsWithAPartLeft {
  CountsWithAPartLeft(dannan::storage::FileSystem& files, const char* trie) : journal(path / trie / "journal.log") {
    {
      ReferenceCounts counts(path, key_of(19), 1 << 20, quiet_logger(), files);
      counts.reset(root1, {a}, {a}, {1, 1});
      EXPECT_TRUE(counts.change(root2, {b}, {}, {b}, {}, {2, 2}));
      whole = std::filesystem::file_size(journal);
      const auto frame = contents();
      std::ofstream(journal, std::ios::binary | std::ios::app).write(frame.data(), 40);
      // `a` gets its second reference, which the cut takes away.
      EXPECT_TRUE(counts.change(root3, {a}, {}, {a}, {}, {3, 3}));
    }
    EXPECT_GT(std::filesystem::file_size(journal), whole + 40);
    EXPECT_EQ(state_byte(), 1);
  }
  std::string contents() const {
    std::ifstream in(journal, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
  }
  // The state file's clean byte, or -1 for no such file.
  int state_byte() const {
    std::ifstream in(path / "state", std::ios::binary);
    in.seekg(8);
    return in.get();
  }

  dannan::test::TempDir dir;
  std::mt19937_64 random{31};
  const ObjectId a = id_of(random);
  const ObjectId b = id_of(random);
  const ObjectId root1 = id_of(random);
  const ObjectId root2 = id_of(random);
  const ObjectId root3 = id_of(random);
  const std::filesystem::path path = dir.path() / "referenced";
  const std::filesystem::path journal;
  uint64_t whole = 0;
};

constexpr const char* left_part_warning = "counted again from the start";

// Counts that lost a change stand at no root, after that open and after the next, until they are replaced whole: at
// their old root they would be too low, and an object still named would be let go. Said once.
TEST_F(LedgerReferenceCounts, AJournalCutUnderACleanStateLeavesNoRoot) {
  for (const auto* trie : {"extents", "nodes"}) {
    SCOPED_TRACE(trie);
    const CountsWithAPartLeft bed(files(), trie);
    const auto sink = std::make_shared<test::RecordingSink>();
    {
      ReferenceCounts counts(bed.path, key_of(19), 1 << 20, test::logger_into(sink), files());
      EXPECT_EQ(std::filesystem::file_size(bed.journal), bed.whole);
      EXPECT_FALSE(counts.root());
    }
    EXPECT_NE(bed.state_byte(), 1);
    EXPECT_EQ(sink->count(dannan::status::LogLevel::warn, left_part_warning), 1u) << sink->text();
    ReferenceCounts again(bed.path, key_of(19), 1 << 20, test::logger_into(sink), files());
    EXPECT_FALSE(again.root());
    EXPECT_EQ(sink->count(dannan::status::LogLevel::warn, left_part_warning), 1u) << sink->text();
    again.reset(bed.root3, {bed.a, bed.a, bed.b}, {bed.a, bed.a, bed.b}, {3, 3});
    const ReferenceCounts counted(bed.path, key_of(19), 1 << 20, quiet_logger(), files());
    EXPECT_EQ(counted.root(), std::optional(bed.root3));
    EXPECT_EQ(count_of(counted.views().extents, bed.a), 2u);
  }
}

// The mark is on disk before the journal is cut. The other way round, a stop between the two leaves a whole journal
// and a clean state, and nothing at the next open to tell that a change is gone.
TEST_F(LedgerReferenceCounts, AStopBetweenTheMarkAndTheCutStillLeavesNoRoot) {
  for (const auto* trie : {"extents", "nodes"}) {
    SCOPED_TRACE(trie);
    const CountsWithAPartLeft bed(files(), trie);
    const auto uncut = bed.contents();
    // The open stops there: its read of the part is the last thing it does with the journal before the mark.
    int marks = 0;
    ObjectTrie::Options options;
    options.before_cut = [&] {
      ++marks;
      EXPECT_EQ(bed.contents(), uncut) << "cut before it was marked";
      throw std::runtime_error("stopped here");
    };
    EXPECT_THROW(ObjectTrie(bed.path / trie, key_of(19), options, quiet_logger(), files()), std::runtime_error);
    EXPECT_EQ(marks, 1);
    EXPECT_EQ(bed.contents(), uncut);
    // And the disk as such a stop leaves it: marked, and the journal uncut.
    (void)ReferenceCounts(bed.path, key_of(19), 1 << 20, quiet_logger(), files());
    std::ofstream(bed.journal, std::ios::binary).write(uncut.data(), static_cast<std::streamsize>(uncut.size()));
    EXPECT_FALSE(ReferenceCounts(bed.path, key_of(19), 1 << 20, quiet_logger(), files()).root());
  }
}

// A crash in the middle of a change leaves a torn frame and a state that says so already: nothing to warn of.
TEST_F(LedgerReferenceCounts, ATornFrameUnderADirtyStateIsNotWarnedOf) {
  const CountsWithAPartLeft bed(files(), "extents");
  std::filesystem::resize_file(bed.journal, bed.whole + 40);
  {
    std::ofstream state(bed.path / "state", std::ios::binary | std::ios::in | std::ios::out);
    state.seekp(8);
    state.put(0);
  }
  const auto sink = std::make_shared<test::RecordingSink>();
  EXPECT_FALSE(ReferenceCounts(bed.path, key_of(19), 1 << 20, test::logger_into(sink), files()).root());
  EXPECT_FALSE(test::saw(*sink, left_part_warning)) << sink->text();
}

// The state file is layout v18's byte for byte, a count is a u64 trie value,
// and a state Macha wrote opens at its root.
TEST_F(LedgerReferenceCounts, TheStateIsLayoutV18s) {
  const auto root = store::object_id(
      Bytes{'d', 'a', 'g', 'd', 'a', ' ', 'r', 'e', 'f', 'e', 'r', 'e', 'n', 'c', 'e', ' ', 'c', 'o', 'u', 'n', 't', 's', ' ', 'r', 'o', 'o', 't'});
  ASSERT_EQ(dannan::encoding::hex(root.bytes), "940a17e39138cf491e51a75332cbd7c4cf46d1286f4e7247df8b62b8b9a3b737");
  constexpr char clean[] = "4d524546303030310101940a17e39138cf491e51a75332cbd7c4cf46d1286f4e7247df8b62b8b9a3b73700000000000000010000000000000001";
  dannan::test::TempDir dir;
  ObjectId a{};
  a.bytes[0] = 1;
  {
    ReferenceCounts counts(dir.path(), key_of(3), 1 << 20, quiet_logger(), files());
    counts.reset(root, {a, a}, {}, {1, 1});
    EXPECT_EQ(dannan::encoding::hex(counts.views().extents.get(a).value()), "0000000000000002");
  }
  std::ifstream in(dir.path() / "state", std::ios::binary);
  const Bytes written{std::istreambuf_iterator<char>(in), {}};
  EXPECT_EQ(dannan::encoding::hex(written), clean);

  dannan::test::TempDir other;
  const auto bytes = dannan::encoding::unhex(clean).value();
  std::ofstream(other.path() / "state", std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  ReferenceCounts opened(other.path(), key_of(3), 1 << 20, quiet_logger(), files());
  EXPECT_EQ(opened.root(), std::optional(root));
  EXPECT_EQ(opened.totals().entries, 1u);
  EXPECT_EQ(opened.totals().extent_count, 1u);
}

// The node's status timer reads the totals while the census sets them: each read
// is one reset's or one change's pair, never half of each. A race here is what
// ThreadSanitizer reported from the delete stress case; this case shows it there.
TEST_F(LedgerReferenceCounts, TotalsAreReadWholeWhileTheCensusSetsThem) {
  dannan::test::TempDir dir;
  std::mt19937_64 random(41);
  ReferenceCounts counts(dir.path(), key_of(5), 1 << 20, quiet_logger(), files());
  const auto a = id_of(random);
  const auto root = id_of(random);
  std::atomic_bool done{false};
  uint64_t reads = 0;
  bool torn = false;
  bool fell = false;
  std::thread status([&] {
    uint64_t last = 0;
    while (!done.load()) {
      const auto totals = counts.totals();
      torn = torn || totals.entries != totals.extent_count;
      fell = fell || totals.entries < last;
      last = totals.entries;
      ++reads;
    }
  });
  counts.reset(root, {a}, {}, {1, 1});
  for (uint64_t n = 2; n <= 60; ++n) {
    if (n % 2)
      counts.reset(root, {a}, {}, {n, n});
    else
      ASSERT_TRUE(counts.change(root, {a}, {}, {}, {}, {n, n}));
  }
  done.store(true);
  status.join();
  EXPECT_FALSE(torn);
  EXPECT_FALSE(fell);
  EXPECT_GT(reads, 0u);
  EXPECT_EQ(counts.totals().entries, 60u);
}

}  // namespace
}  // namespace dagda::ledger
