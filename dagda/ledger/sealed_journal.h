//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>

#include "dagda/domain/storage_key.h"
#include "dagda/store/object_id.h"
#include "dannan/status/log.h"

namespace dagda::ledger {

using Bytes = store::Bytes;

// How a journal's bytes are read: as pread(2), up to `into` filled from `offset`, returning the
// bytes read, 0 at the end of the file, or -1 with errno set. Handed to whoever opens a journal,
// so a test's can fail; read_journal_file is the device.
using JournalRead = std::function<int64_t(int fd, std::span<uint8_t> into, uint64_t offset)>;
int64_t read_journal_file(int fd, std::span<uint8_t> into, uint64_t offset);

// How a journal is made durable: as fsync(2), 0 or -1 with errno set. Handed in like the read,
// so a test's can fail; sync_journal_file is the device.
using JournalSync = std::function<int(int fd)>;
int sync_journal_file(int fd);

// An append-only journal of sealed frames, the one crash-safe journal the
// retention store and the object trie share (requirement L2; Macha's layout
// v18's "sealed journal frame"). A frame is be32 length | 12-byte nonce |
// 16-byte tag | AES-GCM ciphertext, sealed under the key given (the
// node-local key, for a node's own ledgers) and the journal's own 8-byte
// associated data; the file has no magic. An append is
// written and fsynced before it returns, so only the last frame can be torn by
// a crash. Replay reads frames in order and truncates the file at a frame that
// will not open with no whole frame behind it, so the next append follows the
// last durable frame. Anything else is damage to what was acknowledged, and is
// refused with the file left as it is (discipline 3): a frame that will not
// open with a whole one behind it, or one that opens and that the caller does
// not accept. Nor is the file truncated for a read the device fails. Gone past,
// truncating nothing: a frame cut short with the next one begun inside it, which
// a disk that filled left before 0.8.5, and a frame whose length alone is damaged,
// which is read. Frames can also be appended unsynced, made durable together by
// sync(), and read back by offset: the object trie keeps its nodes this way.
//
// A write or a sync that fails takes every frame since the last good sync with it: the file is cut
// back to what that sync covered before anything is written after it, so no later frame stands behind
// a part of one. While the disk does not let it be cut, appends are refused, and the first one the
// disk takes again goes through.
//
// Every operation but reader() and its FrameReader waits on the state
// device. Not thread-safe: its owner serialises every call, const ones
// included.
class SealedJournal {
 public:
  // Opens nothing yet; the file is created on the first append.
  SealedJournal(std::filesystem::path path, std::shared_ptr<const domain::StorageKey> key, std::array<uint8_t, 8> aad, uint32_t max_frame,
                dannan::status::ScopedLogger logger, JournalRead read = read_journal_file, JournalSync sync = sync_journal_file);
  ~SealedJournal();
  SealedJournal(const SealedJournal&) = delete;
  SealedJournal& operator=(const SealedJournal&) = delete;

  // What a replay ends with at damage no crash leaves, or at a frame that
  // opened and whose content this reader cannot accept: an unknown operation
  // or a bound past its own, from a newer writer. Cutting there would drop
  // every frame after it.
  class Refused : public std::runtime_error {
   public:
    using std::runtime_error::runtime_error;
  };

  // How many frames one sync may cover. With several, a crash can leave a later
  // frame whole and an earlier one not, so damage with a whole frame behind it is
  // no proof of a loss, and is cut as a tear is.
  enum class Synced : uint8_t { each, several };

  // Calls `apply` with each durable frame's plaintext, oldest first, and
  // truncates a torn end. The cut, and each part gone past, is logged with `what`,
  // the file, the offset, the bytes and the reason. Damage that is no tear, and
  // whatever `apply` throws, end it with Refused, naming `what`, the file, the
  // offset and the reason, and nothing is truncated; a first frame that does not
  // open and is not the last is refused too, as the key may be another's. Frames
  // up to `max_read_frame` bytes are read (an older writer may have written larger
  // ones). Returns the frames applied. Throws std::runtime_error if the file
  // cannot be read, naming it, the offset and the system's error and changing
  // nothing, or cannot be truncated.
  // `before_cut` is called before a torn end is truncated: for an owner that must
  // have marked, durably, what the lost frames leave wrong. One that throws fails
  // the replay and leaves the file as it was.
  size_t replay(const std::function<void(std::span<const uint8_t>)>& apply, uint32_t max_read_frame, std::string_view what,
                const std::function<void()>& before_cut = {}, Synced synced = Synced::each);
  // The same, `apply` given each frame's offset too, for read_at().
  size_t replay_with_offsets(const std::function<void(uint64_t, std::span<const uint8_t>)>& apply, uint32_t max_read_frame, std::string_view what,
                             const std::function<void()>& before_cut = {}, Synced synced = Synced::each);
  // Throws std::runtime_error for a frame over max_frame (writing nothing)
  // or a failed write or sync, or while a file that one left cannot be cut back.
  // Writes that begin to fail are logged once, and once when one is good again.
  void append(std::span<const uint8_t> plaintext);
  // Appends without syncing; returns the frame's offset. One that fails takes with it every frame
  // since the last good sync, so a caller that appends several holds its own lock until sync().
  uint64_t append_unsynced(std::span<const uint8_t> plaintext);
  // Makes every frame appended so far durable. Throws if it cannot, and those frames are gone; and
  // after an append that failed, until another has begun.
  void sync();
  // The plaintext of the frame at `offset`, as an append returned it.
  // Throws std::runtime_error if it is not a whole frame that opens.
  Bytes read_at(uint64_t offset) const;

  // A read-only handle on the frames appended so far, with its own
  // descriptor: it stays readable after the file is replaced or removed.
  // Thread-safe; waits on the state device.
  class FrameReader {
   public:
    ~FrameReader();
    FrameReader(const FrameReader&) = delete;
    FrameReader& operator=(const FrameReader&) = delete;
    Bytes read_at(uint64_t offset) const;

   private:
    friend class SealedJournal;
    FrameReader(int fd, std::shared_ptr<const domain::StorageKey> key, std::array<uint8_t, 8> aad, uint32_t max_frame, uint64_t limit);
    const int _fd;
    const std::shared_ptr<const domain::StorageKey> _key;
    const std::array<uint8_t, 8> _aad;
    const uint32_t _max_frame;
    const uint64_t _limit;
  };
  std::shared_ptr<const FrameReader> reader() const;
  // Empties the journal durably, once what it held is checkpointed. One that fails is done again
  // before the next append.
  void reset();

  // Whether the frame at `offset` opens under `key` and `aad`: nothing for
  // a missing or empty file, which opens under any key. For the migration
  // (migrate/), which must know a file's key before opening it as a journal,
  // since replay truncates at the first frame that will not open. Waits on
  // the state device.
  static std::optional<bool> probe(const std::filesystem::path& path, const domain::StorageKey& key, std::array<uint8_t, 8> aad, uint32_t max_read_frame,
                                   uint64_t offset = 0);
  // Whether the file holds nothing but the front of a first frame: too short for
  // a frame's header, or a length that runs past its end. A crash's torn append,
  // which replay drops; no key opens it and no key is proved by it. Waits on the
  // state device.
  static bool holds_only_a_torn_frame(const std::filesystem::path& path, uint32_t max_read_frame);
  struct Rekeyed {
    uint64_t frames = 0;
    // Bytes after the last frame that opened under `from`: a torn tail,
    // which replay would have truncated, left behind.
    uint64_t dropped_bytes = 0;
  };
  // Re-seals every frame that opens under `from` with `to` (fresh nonces,
  // the same plaintexts, so every frame keeps its offset and size), written
  // whole to a sibling file and renamed over the journal: a reader sees the
  // old file or the new, never a mixture. Peak extra space: one copy of the
  // file. A part replay would go past is copied as it stands. Throws
  // std::runtime_error, writing nothing, if the first frame does not open under
  // `from`, at damage replay would refuse, or if the device fails a read. Waits on
  // the state device.
  static Rekeyed rekey(const std::filesystem::path& path, const domain::StorageKey& from, const domain::StorageKey& to, std::array<uint8_t, 8> aad,
                       uint32_t max_read_frame, const JournalRead& read = read_journal_file);

  struct ReadOnlyScan {
    uint64_t frames = 0;
    // Bytes after the last frame that opened.
    uint64_t tail_bytes = 0;
    // Replay would refuse the file there, or its first frame is as long as it
    // claims and does not open: damage, or another key. Any other tail is a torn
    // append.
    bool stopped_at_a_whole_frame = false;
    // Parts of frames gone past, and frames read whose length alone is damaged:
    // read_at() does not open one of those.
    uint64_t parts_passed = 0;
    uint64_t damaged_lengths = 0;
  };
  // What replay would read, from a file that is left exactly as it is: nothing
  // is created, truncated or written, and a missing file holds no frames.
  // `visit` is called with each frame's plaintext. Throws std::runtime_error if
  // the file cannot be read. Waits on the state device.
  static ReadOnlyScan read_only(const std::filesystem::path& path, const domain::StorageKey& key, std::array<uint8_t, 8> aad, uint32_t max_read_frame,
                                const std::function<void(std::span<const uint8_t>)>& visit);
  // The plaintext of the frame at `offset` of the open file `fd`, `size` bytes
  // long. Throws std::runtime_error if it is not a whole frame that opens. Waits
  // on the state device.
  static Bytes read_only_frame(int fd, const domain::StorageKey& key, std::array<uint8_t, 8> aad, uint32_t max_read_frame, uint64_t size, uint64_t offset);

  // Frames replayed or appended since open; bytes() is the file's length.
  uint64_t frames() const noexcept { return _frames; }
  uint64_t bytes() const noexcept { return _bytes; }
  const std::filesystem::path& path() const noexcept { return _path; }

 private:
  int fd() const;
  void close_fd() const noexcept;
  void sync_file(int fd) const;
  // Drops every frame since the last good sync, and cuts the file if the disk lets it.
  void give_up_unsynced(const std::exception& why) noexcept;
  // Logs `why` if the journal's writes were good until now.
  void note_failed(const std::exception& why) noexcept;
  // Makes the file what the last good sync covered. Throws if the disk does not let it.
  void cut_back();

  const std::filesystem::path _path;
  const std::shared_ptr<const domain::StorageKey> _key;
  const std::array<uint8_t, 8> _aad;
  const uint32_t _max_frame;
  const dannan::status::ScopedLogger _logger;
  const JournalRead _read;
  const JournalSync _sync;
  uint64_t _frames = 0;
  uint64_t _bytes = 0;
  // What the last good sync covered.
  uint64_t _durable_frames = 0;
  uint64_t _durable_bytes = 0;
  // The file may hold more than that: cut back before the next append.
  bool _cut_due = false;
  // A reset that failed, which may or may not have taken effect: done again before the next append.
  bool _reset_due = false;
  // Frames were given up since the last append began, so a sync has nothing to make durable.
  bool _gave_up = false;
  // A write failed and none has been good since.
  bool _failing = false;
  // Opened on first use and kept; closed before a replay or a reset.
  mutable int _fd = -1;
};

}  // namespace dagda::ledger
