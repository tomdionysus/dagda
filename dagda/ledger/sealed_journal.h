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
#include "dagda/export.h"
#include "dagda/store/object_id.h"
#include "dannan/status/log.h"
#include "dannan/storage/file_system.h"

namespace dagda::ledger {

using Bytes = store::Bytes;

// How a journal's bytes are read: as pread(2), up to `into` filled from `offset`, returning the
// bytes read, 0 at the end of the file, or -1 with errno set. Handed to whoever opens a journal,
// so a test's can fail; read_journal_file is the device.
using JournalRead = std::function<int64_t(int fd, std::span<uint8_t> into, uint64_t offset)>;
DAGDA_EXPORT int64_t read_journal_file(int fd, std::span<uint8_t> into, uint64_t offset);

// How a journal is made durable: as fsync(2), 0 or -1 with errno set. Handed in like the read,
// so a test's can fail; sync_journal_file is the device.
using JournalSync = std::function<int(int fd)>;
DAGDA_EXPORT int sync_journal_file(int fd);

// An append-only journal of sealed frames, the one crash-safe journal the
// retention store and the object trie share (requirement L2; Macha's layout
// v18's "sealed journal frame"). A frame is be32 length | 12-byte nonce |
// 16-byte tag | AES-GCM ciphertext, sealed under the key given (the
// node-local key, for a node's own ledgers) and the journal's own 8-byte
// associated data; the file has no magic. An append is
// written and fsynced before it returns. Replay reads frames in order and
// stops at the first that is torn, short or will not open, or that the
// caller rejects; the file is truncated there, so the next append follows
// the last durable frame. A frame that opens but that the caller refuses
// with Refused is not truncated: the replay throws and the file is left as
// it is (discipline 3). Nor is a read the device fails, of the journal or of
// what the caller reads to apply a frame: whole frames may stand behind it. Frames can also be appended unsynced, made durable
// together by sync(), and read back by offset: the object trie keeps its
// nodes this way.
//
// A write or a sync that fails takes every frame since the last good sync with it: the file is cut
// back to what that sync covered before anything is written after it, so no later frame stands behind
// a part of one. While the disk does not let it be cut, appends are refused, and the first one the
// disk takes again goes through.
//
// Every operation but reader() and its FrameReader waits on the state
// device. Not thread-safe: its owner serialises every call, const ones
// included.
class DAGDA_EXPORT SealedJournal {
 public:
  /// Opens nothing yet; the file is created on the first append. `files` makes a reset durable; its
  /// owner keeps it alive for the journal's life.
  SealedJournal(std::filesystem::path path, std::shared_ptr<const domain::StorageKey> key, std::array<uint8_t, 8> aad, uint32_t max_frame,
                dannan::status::ScopedLogger logger, dannan::storage::FileSystem& files, JournalRead read = read_journal_file,
                JournalSync sync = sync_journal_file);
  ~SealedJournal();
  SealedJournal(const SealedJournal&) = delete;
  SealedJournal& operator=(const SealedJournal&) = delete;

  // What a replay's `apply` throws for a frame that opened, so is no crash's
  // tear, but whose content this reader cannot accept: an unknown operation
  // or a bound past its own, from a newer writer. Dropping it would drop
  // every frame after it.
  class Refused : public std::runtime_error {
   public:
    using std::runtime_error::runtime_error;
  };

  // Calls `apply` with each durable frame's plaintext, oldest first. A frame
  // `apply` throws on ends the replay as a torn one does. Whatever ends it
  // before the file does is logged with `what`, the file, the offset, the
  // bytes dropped and the reason; a frame it throws Refused on ends it with Refused,
  // naming `what`, the file, the offset and the reason, and nothing is
  // truncated. Frames up to `max_read_frame` bytes are read (an older writer
  // may have written larger ones). Returns the frames applied. Throws
  // std::runtime_error if the file cannot be read, naming it, the offset and
  // the system's error and changing nothing, or cannot be truncated.
  // `before_cut` is called before a file whose frames end before it does is truncated:
  // for an owner that must have marked, durably, what the lost frames leave wrong. One
  // that throws fails the replay and leaves the file as it was.
  size_t replay(const std::function<void(std::span<const uint8_t>)>& apply, uint32_t max_read_frame, std::string_view what,
                const std::function<void()>& before_cut = {});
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
  // file. Throws std::runtime_error if the first frame does not open under
  // `from`, or the device fails a read, writing nothing. Waits on the state device.
  static Rekeyed rekey(const std::filesystem::path& path, const domain::StorageKey& from, const domain::StorageKey& to, std::array<uint8_t, 8> aad,
                       uint32_t max_read_frame, dannan::storage::FileSystem& files, const JournalRead& read = read_journal_file);

  struct ReadOnlyScan {
    uint64_t frames = 0;
    // Bytes after the last frame that opened.
    uint64_t tail_bytes = 0;
    // A whole frame would not open there, or `visit` threw: damage, or another
    // key. A tail that is merely short is a torn append.
    bool stopped_at_a_whole_frame = false;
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
  /// Whether a frame appended since the last good sync() still waits for one.
  bool unsynced() const noexcept { return _frames != _durable_frames; }
  /// How often frames appended and not yet synced were given up since open. An owner that applied a
  /// frame before its sync compares it to know whether that frame may be among them.
  uint64_t losses() const noexcept { return _losses; }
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
  dannan::storage::FileSystem& _files;
  const JournalRead _read;
  const JournalSync _sync;
  uint64_t _frames = 0;
  uint64_t _bytes = 0;
  // What the last good sync covered.
  uint64_t _durable_frames = 0;
  uint64_t _durable_bytes = 0;
  uint64_t _losses = 0;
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
