//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Whether a directory's files are the node's own or a backup put back (TODO/2026-12-11-restored-node.md,
// part A): told at the open, by the files alone, before anything is written or any peer is heard.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <fstream>
#include <utility>

#include "dagda/heads/own_files.h"
#include "dagda/test/fixtures/heads.h"
#include "dagda/test/fixtures/root.h"
#include "dannan/identity/durable_file.h"

namespace dagda::test {
namespace {

using heads::OwnFiles;
using heads::RestoredBy;
using heads::RestoreMark;
using Opened = heads::OwnFiles::Opened;

class StepWall final : public dannan::contract::WallClock {
 public:
  uint64_t now = 1000;
  uint64_t unix_ms() const noexcept override { return now; }
};

struct OwnBed {
  TestPorts ports;
  dannan::test::TempDir dir;
  FakeBirths births;
  StepWall wall;
  std::shared_ptr<const domain::StorageKey> key = key_of(42);
  std::optional<NodeId> writes;  // The directory's author, as its record holds it.
  std::vector<NodeId> rotated;

  std::filesystem::path path() const { return dir.path() / "state"; }
  std::filesystem::path backup() const { return dir.path() / "backup"; }
  std::filesystem::path own() const { return path() / "own.meta"; }

  OwnBed() { std::filesystem::create_directories(path()); }

  OwnFiles files(std::function<void(const std::filesystem::path&, std::string_view)> replace = {}) {
    if (!replace)
      replace = [this](const std::filesystem::path& to, std::string_view contents) { dannan::identity::durable_replace_file(to, contents, ports.files()); };
    return OwnFiles(
        {path(), key, heads::replica_aad(neutral_domain(), neutral_space()), births.reader(), &wall, std::move(replace), quiet_logger(), &ports.files()});
  }
  Opened settle(OwnFiles& files, bool fresh = false) {
    return files.settle(
        fresh, [this] { return writes; },
        [this](const NodeId& next) {
          writes = next;
          rotated.push_back(next);
        });
  }
  Opened open(bool fresh = false) {
    auto opened = files();
    return settle(opened, fresh);
  }
  std::vector<RestoreMark> marks() { return files().marks(); }
};

TEST(HeadsOwnFiles, ANewDirectoryIsItsOwnAndStaysSo) {
  OwnBed bed;
  auto first = bed.files();
  EXPECT_EQ(first.opened(), Opened::cannot_tell) << "before it has looked";
  EXPECT_EQ(bed.settle(first, true), Opened::own);
  bed.writes = author(1);

  bed.wall.now = 9000;
  auto again = bed.files();
  EXPECT_EQ(bed.settle(again), Opened::own);
  EXPECT_EQ(again.own_since_unix_ms(), 1000u) << "written once";
  EXPECT_TRUE(again.marks().empty());
  EXPECT_TRUE(bed.rotated.empty());
}

// Nothing in a store from before this file says whether it is a copy, so it is not said to be its own.
TEST(HeadsOwnFiles, AStoreFromBeforeTheFileCannotTellAndKeepsItsAuthor) {
  OwnBed bed;
  bed.writes = author(1);
  EXPECT_EQ(bed.open(), Opened::cannot_tell);
  EXPECT_TRUE(bed.rotated.empty());
  EXPECT_EQ(bed.open(), Opened::own) << "from here on it can";
  EXPECT_TRUE(bed.marks().empty());
}

TEST(HeadsOwnFiles, ACopyPutBackIsMarkedAndTakesANewAuthorOnce) {
  OwnBed bed;
  bed.writes = author(1);
  ASSERT_EQ(bed.open(true), Opened::own);
  bed.births.put_back(bed.path(), bed.backup());

  bed.births.put_back(bed.backup(), bed.path());
  bed.wall.now = 5000;
  EXPECT_EQ(bed.open(), Opened::copy);
  const auto marks = bed.marks();
  ASSERT_EQ(marks.size(), 1u);
  EXPECT_EQ(marks[0].by, RestoredBy::copy);
  EXPECT_EQ(marks[0].when_unix_ms, 5000u);
  EXPECT_EQ(marks[0].old_author, std::optional(author(1)));
  ASSERT_EQ(bed.rotated.size(), 1u);
  EXPECT_EQ(marks[0].new_author, std::optional(bed.rotated[0]));

  // The files are its own again, and the mark stands until it is cleared.
  auto next = bed.files();
  EXPECT_EQ(bed.settle(next), Opened::own);
  EXPECT_EQ(next.own_since_unix_ms(), 5000u);
  EXPECT_EQ(next.marks(), marks);
  EXPECT_EQ(bed.rotated.size(), 1u);

  EXPECT_FALSE(next.clear({}));
  EXPECT_TRUE(next.clear(marks[0].id));
  EXPECT_TRUE(next.standing().can_tell);
  EXPECT_TRUE(next.marks().empty());
  EXPECT_TRUE(bed.marks().empty()) << "on the disk too";
}

TEST(HeadsOwnFiles, TheSameBackupPutBackTwiceIsTwoRestores) {
  OwnBed bed;
  bed.writes = author(1);
  ASSERT_EQ(bed.open(true), Opened::own);
  bed.births.put_back(bed.path(), bed.backup());

  bed.births.put_back(bed.backup(), bed.path());
  ASSERT_EQ(bed.open(), Opened::copy);
  const auto first = bed.marks();
  bed.births.put_back(bed.backup(), bed.path());
  ASSERT_EQ(bed.open(), Opened::copy);
  const auto both = bed.marks();
  ASSERT_EQ(both.size(), 2u);
  EXPECT_EQ(both[0], first[0]);
  EXPECT_NE(both[1].id, both[0].id);
  EXPECT_NE(both[1].new_author, both[0].new_author);
}

// The mark is on the disk before the author it names, and own.meta is written last: a stop at either
// point leaves what the next open finds again.
TEST(HeadsOwnFiles, AStopBetweenTheStepsIsFoundAgain) {
  OwnBed bed;
  bed.writes = author(1);
  ASSERT_EQ(bed.open(true), Opened::own);
  bed.births.put_back(bed.path(), bed.backup());
  bed.births.put_back(bed.backup(), bed.path());

  struct Stop {};
  {
    auto files = bed.files();
    EXPECT_THROW((void)files.settle(
                     false, [&] { return bed.writes; },
                     [&](const NodeId& next) {
                       const auto marks = bed.marks();
                       ASSERT_EQ(marks.size(), 1u) << "on the disk already";
                       EXPECT_EQ(marks[0].new_author, std::optional(next));
                       throw Stop{};
                     }),
                 Stop);
  }
  EXPECT_EQ(bed.writes, std::optional(author(1)));
  EXPECT_EQ(bed.open(), Opened::copy);
  EXPECT_NE(bed.writes, std::optional(author(1)));
  EXPECT_EQ(bed.marks().size(), 2u);

  // Stopped once the author was written: own.meta is the copy still.
  const auto half = *bed.writes;
  std::filesystem::copy_file(bed.backup() / "own.meta", bed.own(), std::filesystem::copy_options::overwrite_existing);
  EXPECT_EQ(bed.open(), Opened::copy);
  EXPECT_NE(bed.writes, std::optional(half));
  EXPECT_EQ(bed.open(), Opened::own);
}

TEST(HeadsOwnFiles, NothingIsWrittenAsTheOldAuthorWhereACopyCannotBeMarked) {
  OwnBed bed;
  bed.writes = author(1);
  ASSERT_EQ(bed.open(true), Opened::own);
  bed.births.put_back(bed.path(), bed.backup());
  bed.births.put_back(bed.backup(), bed.path());
  auto files = bed.files([](const std::filesystem::path&, std::string_view) { throw std::runtime_error("no space left on device"); });
  EXPECT_THROW((void)bed.settle(files), std::runtime_error);
  EXPECT_TRUE(bed.rotated.empty());
  EXPECT_EQ(bed.open(), Opened::copy) << "found again once there is room";
}

TEST(HeadsOwnFiles, WhereNoBirthTimeIsKeptItCannotTell) {
  OwnBed bed;
  bed.births.unknown = true;
  EXPECT_EQ(bed.open(true), Opened::cannot_tell);
  EXPECT_FALSE(std::filesystem::exists(bed.own()));
  EXPECT_TRUE(std::filesystem::is_empty(bed.path()));
  EXPECT_EQ(bed.open(), Opened::cannot_tell);
}

// Files that could be told apart and now cannot were moved to another file system, so copied.
TEST(HeadsOwnFiles, AMoveToAFileSystemWithoutBirthTimesIsACopyAndThenCannotTell) {
  OwnBed bed;
  bed.writes = author(1);
  ASSERT_EQ(bed.open(true), Opened::own);
  bed.births.unknown = true;
  EXPECT_EQ(bed.open(), Opened::copy);
  EXPECT_EQ(bed.rotated.size(), 1u);
  EXPECT_FALSE(std::filesystem::exists(bed.own()));
  EXPECT_EQ(bed.open(), Opened::cannot_tell);
  EXPECT_EQ(bed.rotated.size(), 1u);
}

TEST(HeadsOwnFiles, AFileThatDoesNotOpenIsTakenForACopy) {
  OwnBed bed;
  bed.writes = author(1);
  ASSERT_EQ(bed.open(true), Opened::own);
  std::ofstream(bed.own(), std::ios::trunc) << "damaged";
  EXPECT_EQ(bed.open(), Opened::copy);
  EXPECT_EQ(bed.rotated.size(), 1u);
  EXPECT_EQ(bed.open(), Opened::own);
}

TEST(HeadsOwnFiles, ADirectoryWithoutAnAuthorIsMarkedAndGivenNone) {
  OwnBed bed;
  ASSERT_EQ(bed.open(true), Opened::own);
  bed.births.put_back(bed.path(), bed.backup());
  bed.births.put_back(bed.backup(), bed.path());
  EXPECT_EQ(bed.open(), Opened::copy);
  EXPECT_TRUE(bed.rotated.empty());
  const auto marks = bed.marks();
  ASSERT_EQ(marks.size(), 1u);
  EXPECT_EQ(marks[0].old_author, std::nullopt);
  EXPECT_EQ(marks[0].new_author, std::nullopt);
}

// Marks that cannot be read may have said "restored", so "own" would be more than is known.
TEST(HeadsOwnFiles, MarksThatCannotBeReadAreNotSaidToBeNone) {
  OwnBed bed;
  ASSERT_EQ(bed.open(true), Opened::own);
  std::ofstream(bed.path() / "restored.meta") << "damaged";
  auto files = bed.files();
  (void)bed.settle(files);
  EXPECT_EQ(files.opened(), Opened::cannot_tell);
  EXPECT_FALSE(files.standing().can_tell);
}

// Cleared in the run that found it, the copy is this node's own from then on, where that could be
// written down, and cannot tell where it could not.
TEST(HeadsOwnFiles, ACopyWhoseMarksAreClearedIsItsOwnOnlyIfThatIsRecorded) {
  for (const bool births_kept : {true, false}) {
    OwnBed bed;
    bed.writes = author(1);
    ASSERT_EQ(bed.open(true), Opened::own);
    bed.births.put_back(bed.path(), bed.backup());
    bed.births.put_back(bed.backup(), bed.path());
    bed.births.unknown = !births_kept;
    auto files = bed.files();
    ASSERT_EQ(bed.settle(files), Opened::copy);
    const auto marks = files.standing().marks;
    ASSERT_EQ(marks.size(), 1u);
    ASSERT_TRUE(files.clear(marks[0].id));
    EXPECT_TRUE(files.standing().marks.empty());
    EXPECT_EQ(files.standing().can_tell, births_kept);
  }
}

// Told on the watcher's executor, in the order found, with the mark on the disk already; also where
// the new author could not be written, since the files are a copy either way.
TEST(HeadsOwnFiles, EachRestoreAPeerShowsIsPostedOnceItsMarkIsKept) {
  OwnBed bed;
  auto files = bed.files();
  boost::asio::io_context io;
  std::vector<RestoreMark> told;
  std::vector<std::vector<RestoreMark>> on_disk;
  const auto token = files.watch(io.get_executor(), [&](const RestoreMark& mark) {
    told.push_back(mark);
    on_disk.push_back(bed.marks());
  });
  const auto none = [](const NodeId&) {};
  const auto first = files.found_by_peer(author(1), none);
  EXPECT_TRUE(told.empty()) << "never inline";
  io.poll();
  io.restart();
  ASSERT_EQ(told, std::vector<RestoreMark>{first});
  EXPECT_EQ(on_disk[0], told);

  EXPECT_THROW((void)files.found_by_peer(author(1), [](const NodeId&) { throw std::runtime_error("no space left on device"); }), std::runtime_error);
  (void)files.found_by_peer(author(2), none);
  io.poll();
  io.restart();
  EXPECT_EQ(told, files.marks()) << "all three, in the order found";

  files.unwatch(token);
  (void)files.found_by_peer(author(3), none);
  io.poll();
  EXPECT_EQ(told.size(), 3u);
  EXPECT_THROW((void)files.watch(io.get_executor(), {}), std::invalid_argument);
}

TEST(HeadsOwnFiles, TheMarksAreBoundedAndTheOldestGoes) {
  OwnBed bed;
  auto files = bed.files();
  std::vector<RestoreMark> made;
  for (size_t i = 0; i <= OwnFiles::marks_limit; ++i) made.push_back(files.found_by_peer(author(1), [](const NodeId&) {}));
  made.erase(made.begin());
  EXPECT_EQ(files.marks(), made);
  EXPECT_EQ(bed.marks(), made);
  EXPECT_EQ(made.back().by, RestoredBy::peer);
}

// The host's own file system: a rename keeps a file's identity and a copy has another.
TEST(HeadsOwnFiles, TheHostsAnswerFollowsARenameAndNotACopy) {
  dannan::test::TempDir dir;
  const auto file = dir.path() / "file";
  std::ofstream(file) << "contents";
  const auto identity = heads::host_file_identity(file);
  ASSERT_TRUE(identity.has_value()) << "the file system the suite runs on keeps no birth time";
  const auto renamed = dir.path() / "renamed";
  std::filesystem::rename(file, renamed);
  EXPECT_EQ(heads::host_file_identity(renamed), identity);
  std::ofstream(renamed, std::ios::app) << "more";
  EXPECT_EQ(heads::host_file_identity(renamed), identity);
  const auto copy = dir.path() / "copy";
  std::filesystem::copy_file(renamed, copy);
  EXPECT_NE(heads::host_file_identity(copy), identity);
  EXPECT_THROW((void)heads::host_file_identity(dir.path() / "absent"), std::runtime_error);
}

}  // namespace
}  // namespace dagda::test
