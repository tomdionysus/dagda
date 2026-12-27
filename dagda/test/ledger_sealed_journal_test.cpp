//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Requirement L2 and layout v18's sealed journal frame.
//
// Moved from Macha's tests/test_object_ledger.cpp (develop 5a06d3c):
// test_a_sealed_journal_replays_what_was_appended_in_order,
// test_a_torn_journal_keeps_what_came_before_the_tear,
// test_a_damaged_or_refused_frame_ends_the_replay_there,
// test_a_reset_journal_is_empty_and_keeps_appending. The known answers were
// computed outside both codebases from Macha's sealed_journal.cpp:59-195:
// AES-256 blocks by `openssl enc -aes-256-ecb`, GHASH by hand, checked
// first against the GCM specification's test case 16.

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dagda/ledger/object_trie.h"
#include "dagda/ledger/owed_copies.h"
#include "dagda/ledger/retention.h"
#include "dagda/ledger/sealed_journal.h"
#include "dagda/test/fixtures/full_disk.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/root.h"
#include "dannan/encoding/base.h"
#include "dannan/identity/crypto.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::ledger {
namespace {

using test::key_of;
using test::quiet_logger;

constexpr std::array<uint8_t, 8> test_aad{'M', 'A', 'C', 'H', 'T', 'E', 'S', 'T'};

Bytes frame_text(int i) {
  const auto text = "frame-" + std::to_string(i);
  return Bytes(text.begin(), text.end());
}

std::vector<std::string> replay_all(SealedJournal& journal) {
  std::vector<std::string> seen;
  journal.replay([&](std::span<const uint8_t> plain) { seen.emplace_back(plain.begin(), plain.end()); }, 1U << 20, "test journal");
  return seen;
}

// Each test's root: the file system its journals are written through.
class LedgerSealedJournal : public ::testing::Test {
 protected:
  dannan::storage::FileSystem& files() { return _ports.files(); }

 private:
  test::TestPorts _ports;
};

Bytes unhex(const std::string& text) { return dannan::encoding::unhex(text).value(); }

void write_file(const std::filesystem::path& path, const Bytes& bytes) {
  std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

// Macha: test_a_sealed_journal_replays_what_was_appended_in_order.
TEST_F(LedgerSealedJournal, ReplaysWhatWasAppendedInOrder) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  {
    SealedJournal journal(path, key_of(1), test_aad, 1U << 20, quiet_logger(), files());
    EXPECT_TRUE(replay_all(journal).empty());
    for (int i = 0; i < 5; ++i) journal.append(frame_text(i));
    EXPECT_EQ(journal.frames(), 5u);
  }
  SealedJournal reopened(path, key_of(1), test_aad, 1U << 20, quiet_logger(), files());
  const auto seen = replay_all(reopened);
  ASSERT_EQ(seen.size(), 5u);
  for (int i = 0; i < 5; ++i) EXPECT_EQ(seen[static_cast<size_t>(i)], "frame-" + std::to_string(i));
  EXPECT_EQ(reopened.frames(), 5u);
  EXPECT_EQ(reopened.bytes(), std::filesystem::file_size(path));
  // Replaying again changes nothing.
  EXPECT_EQ(replay_all(reopened).size(), 5u);
}

// A disk that fills part of the way through a frame: the frame is refused, and what is appended once there is room
// again follows the last whole frame. Left in the file, the part written is taken at the next open for a tear, and
// every frame after it, each acknowledged, is cut off with it.
// Each frame is a seal under the node-local key, counted on it (the nonce finding); a replay
// opens and counts nothing.
TEST_F(LedgerSealedJournal, EveryFrameIsCountedOnItsKeyAndAReplayIsNot) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  const auto key = key_of(1);
  {
    SealedJournal journal(path, key, test_aad, 1U << 20, quiet_logger(), files());
    for (int i = 0; i < 3; ++i) journal.append(frame_text(i));
  }
  EXPECT_EQ(key->seals(), 3u);
  SealedJournal reopened(path, key, test_aad, 1U << 20, quiet_logger(), files());
  EXPECT_EQ(replay_all(reopened).size(), 3u);
  EXPECT_EQ(key->seals(), 3u);
}

TEST_F(LedgerSealedJournal, AFrameTheDiskCutShortIsNotLeftBeforeLaterOnes) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  const auto text = [](int i) {
    const auto frame = frame_text(i);
    return std::string(frame.begin(), frame.end());
  };
  for (const uint64_t spare : {1U, 10U, 35U}) {
    std::filesystem::remove(path);
    {
      SealedJournal journal(path, key_of(1), test_aad, 1U << 20, quiet_logger(), files());
      journal.append(frame_text(0));
      const auto before = journal.bytes();
      {
        const test::FullAt full(path, spare);
        EXPECT_THROW(journal.append(frame_text(1)), std::runtime_error);
      }
      const auto offset = journal.append_unsynced(frame_text(2));
      journal.sync();
      EXPECT_EQ(offset, before);
      EXPECT_EQ(std::filesystem::file_size(path), journal.bytes());
    }
    SealedJournal reopened(path, key_of(1), test_aad, 1U << 20, quiet_logger(), files());
    EXPECT_EQ(replay_all(reopened), (std::vector<std::string>{text(0), text(2)})) << "spare " << spare;
  }
}

// The device under a journal as a crash would leave it. A sync that fails loses what was written since the last good
// one: the system takes those bytes for clean, so a later sync succeeds without them.
class LossyDisk {
 public:
  explicit LossyDisk(std::filesystem::path path) : _path(std::move(path)) {}
  void fail(int times) { _failing = times; }
  // The file after a crash now.
  const Bytes& after_a_crash() const { return _durable; }
  JournalSync sync() {
    return [this](int fd) {
      Bytes now = contents();
      _lost.resize(std::min(_lost.size(), now.size()));
      if (_failing > 0) {
        --_failing;
        _lost.resize(now.size(), false);
        for (size_t i = std::min(_synced, now.size()); i < now.size(); ++i) _lost[i] = true;
        _synced = now.size();
        errno = EIO;
        return -1;
      }
      _lost.resize(now.size(), false);
      for (size_t i = 0; i < now.size(); ++i)
        if (_lost[i]) now[i] = 0;
      _durable = std::move(now);
      _synced = _durable.size();
      return ::fsync(fd);
    };
  }

 private:
  Bytes contents() const {
    std::ifstream in(_path, std::ios::binary);
    Bytes bytes{std::istreambuf_iterator<char>(in), {}};
    return bytes;
  }

  const std::filesystem::path _path;
  int _failing = 0;
  size_t _synced = 0;
  std::vector<bool> _lost;
  Bytes _durable;
};

// A sync that fails: its frame is refused, and the next one, once the disk takes a sync again, follows the last frame
// that was synced, so it is there after a crash. Left in the file, the refused frame is what the crash loses, and the
// replay ends there.
TEST_F(LedgerSealedJournal, AFrameWhoseSyncFailedIsNotLeftBeforeLaterOnes) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  LossyDisk disk(path);
  SealedJournal journal(path, key_of(1), test_aad, 1U << 20, quiet_logger(), files(), read_journal_file, disk.sync());
  journal.append(frame_text(0));
  const auto synced = journal.bytes();
  disk.fail(1);
  EXPECT_THROW(journal.append(frame_text(1)), std::runtime_error);
  EXPECT_EQ(journal.bytes(), synced);
  EXPECT_EQ(journal.frames(), 1u);
  journal.append(frame_text(2));

  const auto crashed = dir.path() / "crashed.log";
  write_file(crashed, disk.after_a_crash());
  SealedJournal reopened(crashed, key_of(1), test_aad, 1U << 20, quiet_logger(), files());
  EXPECT_EQ(replay_all(reopened), (std::vector<std::string>{"frame-0", "frame-2"}));
}

// While the disk does not let the refused frame be cut off, nothing is appended and the error says why. The journal
// that refused takes the next frame once the disk does, with no restart.
TEST_F(LedgerSealedJournal, NothingIsAppendedUntilWhatFailedIsCutOff) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  int failing = 0;
  SealedJournal journal(path, key_of(1), test_aad, 1U << 20, quiet_logger(), files(), read_journal_file, [&](int fd) {
    if (failing == 0) return ::fsync(fd);
    --failing;
    errno = EIO;
    return -1;
  });
  journal.append(frame_text(0));
  const auto synced = journal.bytes();
  // The append's own, the cut's, and the cut's again at the next two appends.
  failing = 4;
  EXPECT_THROW(journal.append(frame_text(1)), std::runtime_error);
  for (int i = 2; i < 4; ++i) {
    try {
      journal.append(frame_text(i));
      ADD_FAILURE() << "appended behind a frame that may still be there";
    } catch (const std::runtime_error& error) {
      const std::string why = error.what();
      EXPECT_NE(why.find("takes nothing until its disk does"), std::string::npos) << why;
      EXPECT_NE(why.find(std::strerror(EIO)), std::string::npos) << why;
    }
    EXPECT_EQ(journal.bytes(), synced);
  }
  EXPECT_EQ(failing, 0);
  journal.append(frame_text(4));
  SealedJournal reopened(path, key_of(1), test_aad, 1U << 20, quiet_logger(), files());
  EXPECT_EQ(replay_all(reopened), (std::vector<std::string>{"frame-0", "frame-4"}));
}

// An operator is told when a journal's writes begin to fail and when they are good again, once each, whatever comes
// between.
TEST_F(LedgerSealedJournal, WritesThatFailAndComeBackAreSaidOnceEach) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  const auto sink = std::make_shared<test::RecordingSink>();
  bool fail = false;
  SealedJournal journal(path, key_of(1), test_aad, 1U << 20, test::logger_into(sink), files(), read_journal_file, [&](int fd) {
    if (!fail) return ::fsync(fd);
    errno = EIO;
    return -1;
  });
  const auto said = [&](dannan::status::LogLevel level, const char* what) { return sink->count(level, "journal " + path.string() + what); };
  for (size_t spell = 1; spell <= 2; ++spell) {
    journal.append(frame_text(0));
    EXPECT_EQ(said(dannan::status::LogLevel::warn, " takes no writes: "), spell - 1) << sink->text();
    fail = true;
    for (int i = 1; i < 4; ++i) EXPECT_THROW(journal.append(frame_text(i)), std::runtime_error);
    EXPECT_EQ(said(dannan::status::LogLevel::warn, " takes no writes: "), spell) << sink->text();
    EXPECT_EQ(said(dannan::status::LogLevel::info, " takes writes again"), spell - 1) << sink->text();
    fail = false;
    for (int i = 4; i < 6; ++i) journal.append(frame_text(i));
    EXPECT_EQ(said(dannan::status::LogLevel::info, " takes writes again"), spell) << sink->text();
  }
  // A reset that fails is a write that fails.
  {
    const test::NoMoreFiles none;
    for (int i = 0; i < 2; ++i) EXPECT_ANY_THROW(journal.reset());
  }
  EXPECT_EQ(said(dannan::status::LogLevel::warn, " takes no writes: "), 3u) << sink->text();
  journal.append(frame_text(6));
  EXPECT_EQ(said(dannan::status::LogLevel::info, " takes writes again"), 3u) << sink->text();
}

// Frames appended together go together: one that fails takes those still unsynced before it, and the sync that would
// have answered for them fails.
TEST_F(LedgerSealedJournal, AFrameThatFailsTakesTheUnsyncedOnesBeforeIt) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  SealedJournal journal(path, key_of(1), test_aad, 1U << 20, quiet_logger(), files());
  journal.append(frame_text(0));
  const auto synced = journal.bytes();
  {
    const test::FullAt full(path, synced + 10);
    EXPECT_EQ(journal.append_unsynced(frame_text(1)), synced);
    EXPECT_THROW((void)journal.append_unsynced(frame_text(2)), std::runtime_error);
  }
  EXPECT_THROW(journal.sync(), std::runtime_error);
  EXPECT_EQ(journal.bytes(), synced);
  EXPECT_EQ(journal.append_unsynced(frame_text(3)), synced);
  journal.sync();
  SealedJournal reopened(path, key_of(1), test_aad, 1U << 20, quiet_logger(), files());
  EXPECT_EQ(replay_all(reopened), (std::vector<std::string>{"frame-0", "frame-3"}));
}

// An owner that applied a frame before its sync can tell that it is still owed one, and that it was given up.
TEST_F(LedgerSealedJournal, FramesGivenUpBeforeTheirSyncAreCounted) {
  dannan::test::TempDir dir;
  bool fail = false;
  SealedJournal journal(dir.path() / "journal.log", key_of(1), test_aad, 1U << 20, quiet_logger(), files(), read_journal_file, [&](int fd) {
    if (!fail) return ::fsync(fd);
    errno = EIO;
    return -1;
  });
  (void)journal.append_unsynced(frame_text(0));
  EXPECT_TRUE(journal.unsynced());
  journal.append(frame_text(1));
  EXPECT_FALSE(journal.unsynced());
  EXPECT_EQ(journal.losses(), 0u);

  (void)journal.append_unsynced(frame_text(2));
  fail = true;
  EXPECT_THROW(journal.append(frame_text(3)), std::runtime_error);
  fail = false;
  EXPECT_FALSE(journal.unsynced());
  EXPECT_EQ(journal.losses(), 1u);
  journal.append(frame_text(4));
  EXPECT_EQ(journal.losses(), 1u);
}

// A reset that fails may or may not have taken effect: nothing is appended until it has been done again.
TEST_F(LedgerSealedJournal, AResetThatFailedIsDoneAgainBeforeTheNextFrame) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  SealedJournal journal(path, key_of(1), test_aad, 1U << 20, quiet_logger(), files());
  journal.append(frame_text(0));
  {
    const test::NoMoreFiles none;
    EXPECT_ANY_THROW(journal.reset());
    EXPECT_ANY_THROW(journal.append(frame_text(1)));
  }
  journal.append(frame_text(2));
  EXPECT_EQ(journal.frames(), 1u);
  SealedJournal reopened(path, key_of(1), test_aad, 1U << 20, quiet_logger(), files());
  EXPECT_EQ(replay_all(reopened), std::vector<std::string>{"frame-2"});
}

// A file that holds less than was synced has lost frames some other way: the cut never makes it longer, which would
// put zeros where they were.
TEST_F(LedgerSealedJournal, AFileShorterThanWasSyncedIsNotMadeLonger) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  bool fail = false;
  SealedJournal journal(path, key_of(1), test_aad, 1U << 20, quiet_logger(), files(), read_journal_file, [&](int fd) {
    if (!fail) return ::fsync(fd);
    errno = EIO;
    return -1;
  });
  for (int i = 0; i < 2; ++i) journal.append(frame_text(i));
  const auto first = journal.bytes() / 2;
  fail = true;
  EXPECT_THROW(journal.append(frame_text(2)), std::runtime_error);
  fail = false;
  std::filesystem::resize_file(path, first);
  EXPECT_THROW(journal.append(frame_text(3)), std::runtime_error);
  EXPECT_EQ(std::filesystem::file_size(path), first);
}

// Macha: test_a_torn_journal_keeps_what_came_before_the_tear.
TEST_F(LedgerSealedJournal, ATornJournalKeepsWhatCameBeforeTheTear) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  {
    SealedJournal journal(path, key_of(2), test_aad, 1U << 20, quiet_logger(), files());
    for (int i = 0; i < 4; ++i) journal.append(frame_text(i));
  }
  const auto whole = std::filesystem::file_size(path);
  // Every cut inside the last frame keeps the first three, and the file is
  // truncated to them, so the next append follows them.
  SealedJournal probe(path, key_of(2), test_aad, 1U << 20, quiet_logger(), files());
  ASSERT_EQ(replay_all(probe).size(), 4u);
  for (uint64_t cut = 1; cut < whole; cut += 7) {
    dannan::test::TempDir copy_dir;
    const auto copy = copy_dir.path() / "journal.log";
    std::filesystem::copy_file(path, copy);
    std::filesystem::resize_file(copy, cut);
    SealedJournal torn(copy, key_of(2), test_aad, 1U << 20, quiet_logger(), files());
    const auto seen = replay_all(torn);
    EXPECT_LT(seen.size(), 4u);
    EXPECT_EQ(std::filesystem::file_size(copy), torn.bytes());
    torn.append(frame_text(99));
    SealedJournal after(copy, key_of(2), test_aad, 1U << 20, quiet_logger(), files());
    const auto again = replay_all(after);
    ASSERT_EQ(again.size(), seen.size() + 1);
    EXPECT_EQ(again.back(), "frame-99");
  }
}

// Macha: test_a_damaged_or_refused_frame_ends_the_replay_there.
TEST_F(LedgerSealedJournal, ADamagedOrRefusedFrameEndsTheReplayThere) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  uint64_t second_frame_end = 0;
  {
    SealedJournal journal(path, key_of(3), test_aad, 1U << 20, quiet_logger(), files());
    journal.append(frame_text(0));
    journal.append(frame_text(1));
    second_frame_end = journal.bytes();
    journal.append(frame_text(2));
  }
  // A flipped byte in the third frame's ciphertext: two frames survive. Flipped, not set:
  // the byte is random and is the set value once in 256 runs, which left the frame whole.
  {
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    const auto last = static_cast<std::streamoff>(std::filesystem::file_size(path) - 1);
    file.seekg(last);
    const auto byte = static_cast<char>(file.get() ^ 0x01);
    file.seekp(last);
    file.put(byte);
  }
  const auto sink = std::make_shared<test::RecordingSink>();
  SealedJournal damaged(path, key_of(3), test_aad, 1U << 20, test::logger_into(sink), files());
  EXPECT_EQ(replay_all(damaged).size(), 2u);
  EXPECT_EQ(std::filesystem::file_size(path), second_frame_end);
  // Said where it stopped, as Macha logs it.
  EXPECT_TRUE(test::saw(*sink, "test journal recovered path=" + path.string() + " offset=" + std::to_string(second_frame_end)));

  // A frame the reader refuses ends the replay as a damaged one does.
  SealedJournal refusing(path, key_of(3), test_aad, 1U << 20, quiet_logger(), files());
  int applied = 0;
  refusing.replay(
      [&](std::span<const uint8_t>) {
        if (applied == 1) throw std::runtime_error("refused");
        ++applied;
      },
      1U << 20, "test journal");
  EXPECT_EQ(applied, 1);
  EXPECT_EQ(refusing.frames(), 1u);

  // Another key, or another journal's associated data, opens nothing.
  SealedJournal other_key(path, key_of(4), test_aad, 1U << 20, quiet_logger(), files());
  EXPECT_TRUE(replay_all(other_key).empty());
}

// New (nanny audit D2, discipline 3): a frame that opens is no crash's tear.
// One the reader refuses as content it cannot read fails the replay, naming
// why, and the file is left whole, tail and all, so no frame after it is lost;
// a torn tail with nothing refused is still truncated after the frames before it.
TEST_F(LedgerSealedJournal, AFrameTheReaderCannotReadRefusesTheReplayAndTruncatesNothing) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  uint64_t third_frame_end = 0;
  {
    SealedJournal journal(path, key_of(6), test_aad, 1U << 20, quiet_logger(), files());
    for (int i = 0; i < 3; ++i) journal.append(frame_text(i));
    third_frame_end = journal.bytes();
    journal.append(frame_text(3));
  }
  // The fourth frame torn: a crash during its append.
  std::filesystem::resize_file(path, third_frame_end + 9);
  std::ifstream before_in(path, std::ios::binary);
  const Bytes before{std::istreambuf_iterator<char>(before_in), {}};

  SealedJournal refusing(path, key_of(6), test_aad, 1U << 20, quiet_logger(), files());
  std::vector<std::string> seen;
  try {
    refusing.replay(
        [&](std::span<const uint8_t> plain) {
          std::string text(plain.begin(), plain.end());
          if (text == "frame-1") throw SealedJournal::Refused("unknown operation");
          seen.push_back(std::move(text));
        },
        1U << 20, "test journal");
    ADD_FAILURE() << "a refused frame let the replay finish";
  } catch (const SealedJournal::Refused& error) {
    const std::string message = error.what();
    EXPECT_NE(message.find("test journal " + path.string()), std::string::npos) << message;
    // The second frame, after the first's 32-byte header and 7-byte text.
    EXPECT_NE(message.find("at offset 39 "), std::string::npos) << message;
    EXPECT_NE(message.find("unknown operation"), std::string::npos) << message;
  }
  EXPECT_EQ(seen, std::vector<std::string>{"frame-0"});
  std::ifstream after_in(path, std::ios::binary);
  const Bytes after{std::istreambuf_iterator<char>(after_in), {}};
  EXPECT_EQ(after, before) << "a refused frame changed the file";

  // A reader that accepts every frame keeps the three whole ones and drops the tear.
  SealedJournal accepting(path, key_of(6), test_aad, 1U << 20, quiet_logger(), files());
  EXPECT_EQ(replay_all(accepting), (std::vector<std::string>{"frame-0", "frame-1", "frame-2"}));
  EXPECT_EQ(std::filesystem::file_size(path), third_frame_end);
  EXPECT_EQ(accepting.bytes(), third_frame_end);
}

// Macha: test_a_reset_journal_is_empty_and_keeps_appending.
TEST_F(LedgerSealedJournal, AResetJournalIsEmptyAndKeepsAppending) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  SealedJournal journal(path, key_of(5), test_aad, 1U << 20, quiet_logger(), files());
  journal.append(frame_text(0));
  journal.reset();
  EXPECT_EQ(journal.frames(), 0u);
  EXPECT_EQ(journal.bytes(), 0u);
  EXPECT_EQ(std::filesystem::file_size(path), 0u);
  journal.append(frame_text(1));
  SealedJournal reopened(path, key_of(5), test_aad, 1U << 20, quiet_logger(), files());
  EXPECT_EQ(replay_all(reopened), std::vector<std::string>{"frame-1"});

  // A frame over the limit is refused, and nothing is written.
  SealedJournal small(dir.path() / "small.log", key_of(5), test_aad, 8, quiet_logger(), files());
  EXPECT_THROW(small.append(frame_text(12345)), std::runtime_error);
  EXPECT_FALSE(std::filesystem::exists(dir.path() / "small.log"));
}

// The trie journal's frame that the object_trie known answers use: three
// changes under domain v1's known-answer storage key, nonce 00..0b.
constexpr char known_plaintext[] =
    "020000000384547628a69e4abe5b2bcf22a82f7e892b20cb1388251f8d20d1f2e075a5ef5c0100000000e6245056833abaff8e8b187d7772c70a01e84fcc7adbc1c64e8d43ae5806641f00ea7b"
    "c72"
    "e698d9fbf0f3dd51d9d82d3cc9b48853c92b33e4d120de4694f7db49f01000000080000000000000001";
constexpr char known_frame[] =
    "00000078000102030405060708090a0bead7a793135e705a4d752d5e369c5bdd003b2b73b546a36043e6fd31e3f0d5634d254866e463f5c21fa93d6bc5c3ee45d76b51c25977430d7f2865092a"
    "22fb6716bc99834b91dae8653606f348b708837e4c87bd9f4caa594bab735d184f325add0039f251632f9bb71f33d621a92d12fcd7abde887608f51bed1b8214278fcb47b4732c41bf8b4d";
constexpr std::array<uint8_t, 8> trie_journal_aad{'M', 'A', 'C', 'H', 'L', 'J', '0', '1'};

// A frame Macha wrote replays here: be32 length, nonce, tag, ciphertext,
// the journal's eight bytes as the associated data, no file magic.
TEST_F(LedgerSealedJournal, ReplaysAFrameMachaWrote) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  write_file(path, unhex(known_frame));
  SealedJournal journal(path, test::known_answer_key(), trie_journal_aad, 4U << 20, quiet_logger(), files());
  std::vector<Bytes> seen;
  journal.replay([&](std::span<const uint8_t> plain) { seen.emplace_back(plain.begin(), plain.end()); }, 4U << 20, "test journal");
  ASSERT_EQ(seen.size(), 1u);
  EXPECT_EQ(dannan::encoding::hex(seen.front()), known_plaintext);
  EXPECT_EQ(journal.frames(), 1u);
  EXPECT_EQ(journal.bytes(), 32u + 120u);
  // And by offset, as the trie reads its nodes.
  EXPECT_EQ(dannan::encoding::hex(journal.read_at(0)), known_plaintext);
}

// What Dagda appends is that frame: under the same nonce, the same bytes.
TEST_F(LedgerSealedJournal, AppendsMachasFraming) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  const auto key = test::known_answer_key();
  const auto plain = unhex(known_plaintext);
  {
    SealedJournal journal(path, key, trie_journal_aad, 4U << 20, quiet_logger(), files());
    journal.append(plain);
    EXPECT_EQ(journal.bytes(), 32u + plain.size());
  }
  std::ifstream in(path, std::ios::binary);
  const Bytes written{std::istreambuf_iterator<char>(in), {}};
  ASSERT_EQ(written.size(), 32u + plain.size());
  EXPECT_EQ(dannan::encoding::hex(std::span(written).first(4)), "00000078");
  const auto nonce = std::span<const uint8_t, 12>(written.data() + 4, 12);
  const auto tag = std::span<const uint8_t, 16>(written.data() + 16, 16);
  const auto ciphertext = std::span(written).subspan(32);
  EXPECT_EQ(dannan::identity::aes_gcm_open(key->bytes(), nonce, tag, ciphertext, trie_journal_aad), plain);

  // Sealed under the known nonce, the frame is Macha's byte for byte.
  const auto known_nonce = unhex("000102030405060708090a0b");
  const auto sealed = dannan::identity::aes_gcm_seal(key->bytes(), std::span<const uint8_t, 12>(known_nonce.data(), 12), plain, trie_journal_aad);
  Bytes frame(written.begin(), written.begin() + 4);
  frame.insert(frame.end(), sealed.nonce.begin(), sealed.nonce.end());
  frame.insert(frame.end(), sealed.tag.begin(), sealed.tag.end());
  frame.insert(frame.end(), sealed.ciphertext.begin(), sealed.ciphertext.end());
  EXPECT_EQ(dannan::encoding::hex(frame), known_frame);
}

Bytes file_bytes(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return Bytes{std::istreambuf_iterator<char>(in), {}};
}

// Where each frame of `bytes` begins, by its lengths alone.
std::vector<uint64_t> frame_offsets(const Bytes& bytes) {
  std::vector<uint64_t> out;
  for (uint64_t at = 0; at + 32 <= bytes.size();) {
    out.push_back(at);
    at += 32 + ((uint64_t{bytes[at]} << 24U) | (uint64_t{bytes[at + 1]} << 16U) | (uint64_t{bytes[at + 2]} << 8U) | uint64_t{bytes[at + 3]});
  }
  return out;
}

// A disk that fails a read of `path`, in the first, a middle and the last frame, in its length and
// in its body: `open` refuses each time, naming the file, where, and the system's error, and the
// file keeps every byte.
void expect_a_failed_read_refuses(const std::filesystem::path& path, const std::function<void(JournalRead)>& open) {
  const auto before = file_bytes(path);
  const auto frames = frame_offsets(before);
  ASSERT_GE(frames.size(), 3u);
  for (const auto frame : {frames.front(), frames[frames.size() / 2], frames.back()}) {
    for (const uint64_t within : {uint64_t{0}, uint64_t{32}}) {
      SCOPED_TRACE("frame at " + std::to_string(frame) + ", byte " + std::to_string(within));
      try {
        open(test::read_failing_at(path, frame + within));
        ADD_FAILURE() << "a failed read let the open finish";
      } catch (const std::runtime_error& error) {
        const std::string message = error.what();
        EXPECT_NE(message.find(path.string()), std::string::npos) << message;
        EXPECT_NE(message.find("offset " + std::to_string(frame)), std::string::npos) << message;
        EXPECT_NE(message.find(std::strerror(EIO)), std::string::npos) << message;
        EXPECT_NE(message.find("nothing was changed"), std::string::npos) << message;
      }
      const auto after = file_bytes(path);
      EXPECT_EQ(after, before) << "a failed read changed the file";
      // Put back, so that one loss does not hide the next.
      if (after != before) write_file(path, before);
    }
  }
}

ObjectId numbered(uint8_t n) {
  ObjectId out{};
  out.bytes[0] = n;
  return out;
}

// New (2026-12-11, the coordinator's order): a read the disk fails is no crash's tear. It was taken
// for one, and every whole frame after it was cut off for good.
TEST_F(LedgerSealedJournal, AFailedReadRefusesTheReplayAndTruncatesNothing) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  {
    SealedJournal journal(path, key_of(7), test_aad, 1U << 20, quiet_logger(), files());
    for (int i = 0; i < 5; ++i) journal.append(frame_text(i));
  }
  expect_a_failed_read_refuses(path, [&](JournalRead read) {
    SealedJournal failing(path, key_of(7), test_aad, 1U << 20, quiet_logger(), files(), std::move(read));
    (void)replay_all(failing);
  });
  SealedJournal healthy(path, key_of(7), test_aad, 1U << 20, quiet_logger(), files());
  EXPECT_EQ(replay_all(healthy).size(), 5u);
}

// The claims: one lost is a live object the collector may delete.
TEST_F(LedgerSealedJournal, AFailedReadOfTheClaimsRefusesTheOpenAndLosesNoClaim) {
  dannan::test::TempDir dir;
  const auto state = dir.path() / "state";
  const auto writer = contract::NodeId::random();
  const auto data = contract::RetentionClass::data;
  {
    RetentionStore claims(state, key_of(8), quiet_logger(), files());
    for (uint8_t n = 1; n <= 5; ++n) claims.retain(data, numbered(n), {writer, n});
  }
  expect_a_failed_read_refuses(state / "retention" / "claims.log",
                               [&](JournalRead read) { RetentionStore failing(state, key_of(8), quiet_logger(), files(), 1U << 20, std::move(read)); });
  RetentionStore again(state, key_of(8), quiet_logger(), files());
  EXPECT_EQ(again.claim_objects(data), 5u);
  for (uint8_t n = 1; n <= 5; ++n) {
    const auto adds = again.claims(data, numbered(n)).adds;
    ASSERT_TRUE(adds.contains(writer)) << int{n};
    EXPECT_EQ(adds.at(writer), n);
  }
}

// The claims ledger's own journal, which holds what its tries have not saved.
TEST_F(LedgerSealedJournal, AFailedReadOfATriesJournalRefusesTheOpenAndLosesNoRecord) {
  dannan::test::TempDir dir;
  const auto trie_dir = dir.path() / "trie";
  {
    ObjectTrie trie(trie_dir, key_of(9), test::small_options(), quiet_logger(), files());
    for (uint8_t n = 1; n <= 5; ++n) trie.write(std::vector<ObjectTrie::Change>{{numbered(n), Bytes{n}}});
  }
  expect_a_failed_read_refuses(trie_dir / "journal.log", [&](JournalRead read) {
    ObjectTrie failing(trie_dir, key_of(9), test::small_options(), quiet_logger(), files(), std::move(read));
  });
  ObjectTrie again(trie_dir, key_of(9), test::small_options(), quiet_logger(), files());
  EXPECT_EQ(again.size(), 5u);
  for (uint8_t n = 1; n <= 5; ++n) EXPECT_EQ(again.get(numbered(n)), Bytes{n}) << int{n};
}

// Replaying a trie's journal reads the nodes it changes. A failed read there is not the journal's
// tear either.
TEST_F(LedgerSealedJournal, AFailedReadOfATriesNodesNeverCutsItsJournal) {
  dannan::test::TempDir dir;
  const auto trie_dir = dir.path() / "trie";
  constexpr int saved = 600;
  const auto id_of = [](int n) {
    auto id = numbered(static_cast<uint8_t>(n % 256));
    id.bytes[1] = static_cast<uint8_t>(n / 256);
    return id;
  };
  {
    ObjectTrie trie(trie_dir, key_of(9), test::small_options(), quiet_logger(), files());
    for (int n = 0; n < saved; ++n) trie.apply(std::vector<ObjectTrie::Change>{{id_of(n), Bytes{1}}});
    trie.checkpoint();
    for (int n = 0; n < saved; n += 100) trie.apply(std::vector<ObjectTrie::Change>{{id_of(n), Bytes{2}}});
  }
  std::filesystem::path nodes;
  for (const auto& entry : std::filesystem::directory_iterator(trie_dir))
    if (entry.path().filename().string().starts_with("nodes-")) nodes = entry.path();
  ASSERT_FALSE(nodes.empty());
  const auto journal = trie_dir / "journal.log";
  const auto before = file_bytes(journal);
  ASSERT_EQ(frame_offsets(before).size(), 6u);
  int refused_in_the_replay = 0;
  for (const auto at : frame_offsets(file_bytes(nodes))) {
    try {
      ObjectTrie failing(trie_dir, key_of(9), test::small_options(), quiet_logger(), files(), test::read_failing_at(nodes, at));
    } catch (const std::runtime_error& error) {
      const std::string message = error.what();
      EXPECT_NE(message.find(std::strerror(EIO)), std::string::npos) << message;
      if (message.find(journal.string()) != std::string::npos) ++refused_in_the_replay;
    }
    const auto after = file_bytes(journal);
    EXPECT_EQ(after, before) << "a failed read of the node at " << at << " cut the journal";
    if (after != before) write_file(journal, before);
  }
  EXPECT_GT(refused_in_the_replay, 0);
  ObjectTrie again(trie_dir, key_of(9), test::small_options(), quiet_logger(), files());
  EXPECT_EQ(again.size(), static_cast<uint64_t>(saved));
  for (int n = 0; n < saved; n += 100) EXPECT_EQ(again.get(id_of(n)), Bytes{2}) << n;
}

TEST_F(LedgerSealedJournal, AFailedReadOfTheOwedCopiesRefusesTheOpenAndLosesNoDebt) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "owed-copies.bin";
  {
    OwedCopies owed(path, key_of(10), quiet_logger(), files());
    for (uint8_t n = 1; n <= 5; ++n) ASSERT_TRUE(owed.owe(numbered(n)));
  }
  expect_a_failed_read_refuses(path, [&](JournalRead read) { OwedCopies failing(path, key_of(10), quiet_logger(), files(), std::move(read)); });
  OwedCopies again(path, key_of(10), quiet_logger(), files());
  EXPECT_EQ(again.size(), 5u);
}

// The migration's rewrite of a journal under another key: a failed read left the frames from there
// on out of the new file.
TEST_F(LedgerSealedJournal, AFailedReadRefusesARekeyAndLeavesTheFile) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  {
    SealedJournal journal(path, key_of(11), test_aad, 1U << 20, quiet_logger(), files());
    for (int i = 0; i < 4; ++i) journal.append(frame_text(i));
  }
  const auto before = file_bytes(path);
  const auto frames = frame_offsets(before);
  ASSERT_EQ(frames.size(), 4u);
  for (const uint64_t within : {uint64_t{0}, uint64_t{32}}) {
    try {
      (void)SealedJournal::rekey(path, *key_of(11), *key_of(12), test_aad, 1U << 20, files(), test::read_failing_at(path, frames[2] + within));
      ADD_FAILURE() << "a failed read let the rekey finish";
    } catch (const std::runtime_error& error) {
      const std::string message = error.what();
      EXPECT_NE(message.find(path.string()), std::string::npos) << message;
      EXPECT_NE(message.find("offset " + std::to_string(frames[2])), std::string::npos) << message;
      EXPECT_NE(message.find(std::strerror(EIO)), std::string::npos) << message;
    }
    EXPECT_EQ(file_bytes(path), before);
    // Nothing beside it either, which the next try could take for a whole journal.
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(dir.path()), {}), 1);
    write_file(path, before);
  }
  EXPECT_EQ(SealedJournal::rekey(path, *key_of(11), *key_of(12), test_aad, 1U << 20, files()).frames, 4u);
  SealedJournal moved(path, key_of(12), test_aad, 1U << 20, quiet_logger(), files());
  EXPECT_EQ(replay_all(moved).size(), 4u);
}

// A signal's interruption and a short answer are no failures, and a crash's torn tail still opens.
TEST_F(LedgerSealedJournal, InterruptedAndShortReadsAndATornTailStillOpen) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  uint64_t whole = 0;
  {
    SealedJournal journal(path, key_of(13), test_aad, 1U << 20, quiet_logger(), files());
    for (int i = 0; i < 3; ++i) journal.append(frame_text(i));
    whole = journal.bytes();
    journal.append(frame_text(3));
  }
  std::filesystem::resize_file(path, whole + 9);
  bool interrupted = false;
  const JournalRead one_byte_after_an_interruption = [&](int fd, std::span<uint8_t> into, uint64_t offset) -> int64_t {
    interrupted = !interrupted;
    if (interrupted) {
      errno = EINTR;
      return -1;
    }
    return read_journal_file(fd, into.first(1), offset);
  };
  SealedJournal journal(path, key_of(13), test_aad, 1U << 20, quiet_logger(), files(), one_byte_after_an_interruption);
  EXPECT_EQ(replay_all(journal), (std::vector<std::string>{"frame-0", "frame-1", "frame-2"}));
  EXPECT_EQ(std::filesystem::file_size(path), whole);
}

// Every cut is said, with where, how much went and why: all but the last of these were silent, so
// an operator could not know that claims might have gone with them.
TEST_F(LedgerSealedJournal, EveryCutIsLoggedWithItsOffsetAndTheBytesDropped) {
  struct Cut {
    const char* name;
    std::function<void(Bytes&, uint64_t)> damage;
  };
  const std::vector<Cut> cuts{
      {"under a frame's length", [](Bytes& bytes, uint64_t second) { bytes.resize(second + 3); }},
      {"a torn frame", [](Bytes& bytes, uint64_t second) { bytes.resize(second + 20); }},
      {"an impossible length, whole frames after it", [](Bytes& bytes, uint64_t second) { bytes[second] = 0xff; }},
      {"a length past the end, whole frames after it", [](Bytes& bytes, uint64_t second) { bytes[second + 2] = 0x40; }},
      {"a frame that does not open", [](Bytes& bytes, uint64_t second) { bytes[second + 32] ^= 0x01; }},
  };
  for (const auto& cut : cuts) {
    SCOPED_TRACE(cut.name);
    dannan::test::TempDir dir;
    const auto path = dir.path() / "journal.log";
    {
      SealedJournal journal(path, key_of(14), test_aad, 1U << 20, quiet_logger(), files());
      for (int i = 0; i < 4; ++i) journal.append(frame_text(i));
    }
    auto bytes = file_bytes(path);
    const auto second = frame_offsets(bytes)[1];
    cut.damage(bytes, second);
    write_file(path, bytes);
    const auto sink = std::make_shared<test::RecordingSink>();
    SealedJournal damaged(path, key_of(14), test_aad, 1U << 20, test::logger_into(sink), files());
    EXPECT_EQ(replay_all(damaged), std::vector<std::string>{"frame-0"});
    EXPECT_EQ(std::filesystem::file_size(path), second);
    EXPECT_EQ(sink->count(dannan::status::LogLevel::warn, "test journal recovered path=" + path.string() + " offset=" + std::to_string(second) +
                                                              " dropped_bytes=" + std::to_string(bytes.size() - second) + " reason="),
              1u)
        << sink->text();
  }
  // A journal that ends where its last frame does says nothing.
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  SealedJournal(path, key_of(14), test_aad, 1U << 20, quiet_logger(), files()).append(frame_text(0));
  const auto sink = std::make_shared<test::RecordingSink>();
  SealedJournal whole(path, key_of(14), test_aad, 1U << 20, test::logger_into(sink), files());
  EXPECT_EQ(replay_all(whole).size(), 1u);
  EXPECT_EQ(sink->text(), "");
}

}  // namespace
}  // namespace dagda::ledger
