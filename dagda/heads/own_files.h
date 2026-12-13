//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <array>
#include <boost/asio/any_io_executor.hpp>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dagda/export.h"
#include "dagda/heads/sealed_file.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_source.h"
#include "dannan/status/log.h"
#include "dannan/storage/file_system.h"

/// Whether a directory's files are this node's own or a copy put back.
namespace dagda::heads {

/// What a file system says of a file that no copy of it has: a copy is another inode, born when it
/// was copied, and no tool sets a birth time. A rename keeps both.
struct FileIdentity {
  uint64_t inode = 0;     ///< Its inode number.
  uint64_t birth_ns = 0;  ///< When it was made, nanoseconds on that host's wall clock.
  /// Both the same.
  bool operator==(const FileIdentity&) const = default;
};

/// Reads a file's identity; nothing where the file system keeps no birth time. Throws for a file
/// that cannot be asked about.
using FileIdentityReader = std::function<std::optional<FileIdentity>(const std::filesystem::path&)>;
/// The host's own answer, by statx (Linux) or stat (macOS). Waits on the file's disk.
DAGDA_EXPORT std::optional<FileIdentity> host_file_identity(const std::filesystem::path& path);

/// How a restore was found.
enum class RestoredBy : uint8_t {
  copy = 1,  ///< At the open, by the files: every commit since bears a new author.
  peer = 2,  ///< By a peer's head, so commits made between the open and then may bear numbers used before.
};

/// One restore found, kept until it is cleared by its id.
struct RestoreMark {
  std::array<uint8_t, 16> id{};      ///< Its name, made at random.
  uint64_t when_unix_ms = 0;         ///< When it was found, on this node's wall clock.
  RestoredBy by = RestoredBy::copy;  ///< How.
  std::optional<NodeId> old_author;  ///< Whom this directory's commits were written by; none where it has no author.
  std::optional<NodeId> new_author;  ///< Who writes them from here on.
  /// Every field the same.
  bool operator==(const RestoreMark&) const = default;
};

/// Two small files in a directory of sealed state, under the node-local key.
///
/// own.meta holds its own FileIdentity. Put back by cp, tar or rsync it disagrees with what it holds,
/// which is how a node knows at its open, before it writes or hears a peer, that its files are a copy.
/// It is written once, and again only after a copy was found.
///
/// restored.meta holds the marks: the last `marks_limit` restores found and not yet cleared.
///
/// Not seen: a whole file system or virtual machine put back, whose birth times come back with it, and
/// a backup older than own.meta.
///
/// Thread-safe. Waits on the directory's disk under its lock, which nests inside its owner's.
class DAGDA_EXPORT OwnFiles {
 public:
  /// The most marks kept; past it the oldest goes, with a warning.
  static constexpr size_t marks_limit = 64;

  /// What it runs on.
  struct Options {
    std::filesystem::path directory;                    ///< Where both files are; it exists.
    std::shared_ptr<const domain::StorageKey> key;      ///< The node-local key.
    AadRule aad;                                        ///< The directory's associated data.
    FileIdentityReader identity;                        ///< How a file is asked about; none: it cannot tell.
    const dannan::contract::WallClock* wall = nullptr;  ///< Dates a mark and the file; none: undated, as 0.
    /// Replaces a file durably.
    std::function<void(const std::filesystem::path&, std::string_view)> replace_file;
    dannan::status::ScopedLogger logger;           ///< Where a restore is told.
    dannan::storage::FileSystem* files = nullptr;  ///< Required: the directory is synced through it. Outlives this.
  };

  /// What the directory's own file said at the open.
  enum class Opened : uint8_t {
    cannot_tell = 0,  ///< No birth time here, or there was no file to ask in a directory already in use.
    own = 1,          ///< The files are this node's own, since `own_since_unix_ms`.
    copy = 2,         ///< They were a copy; the mark says what was done.
  };

  /// Makes `next` the directory's author, durably. Called with the mark that names it on the disk
  /// already, and only where the directory has an author.
  using Rotate = std::function<void(const NodeId& next)>;
  /// Who writes in the directory now; none where nobody has, or where its record cannot be read.
  using CurrentAuthor = std::function<std::optional<NodeId>()>;

  explicit OwnFiles(Options options);
  OwnFiles(const OwnFiles&) = delete;
  OwnFiles& operator=(const OwnFiles&) = delete;

  /// Looks once, at the directory's open and before anything is written by its author. `fresh`: the
  /// directory was empty, so a missing own.meta is no sign of age. For a copy: the mark first, then
  /// `rotate`, then own.meta anew, each durable before the next; a stop between any two is found
  /// again by the next open, at the price of one mark and one author more. Throws where a copy
  /// cannot be marked: nothing may be written as the old author.
  Opened settle(bool fresh, const CurrentAuthor& author, const Rotate& rotate) DANNAN_EXCLUDES(_mutex);
  /// A restore that a peer's head showed: the mark, then `rotate`. Throws as settle().
  RestoreMark found_by_peer(const std::optional<NodeId>& author, const Rotate& rotate) DANNAN_EXCLUDES(_mutex);

  /// Whether a restore is looked for at all: an identity reader was handed in.
  bool looks() const noexcept { return static_cast<bool>(_options.identity); }
  /// What settle() found; cannot_tell before it, and while the marks' file cannot be read.
  Opened opened() const DANNAN_EXCLUDES(_mutex);
  /// When own.meta was written, for `own`: nothing is known of a restore before it.
  uint64_t own_since_unix_ms() const DANNAN_EXCLUDES(_mutex);
  /// The marks not cleared, the oldest first.
  std::vector<RestoreMark> marks() const DANNAN_EXCLUDES(_mutex);
  /// What can be said of these files now, read in one piece.
  struct Standing {
    bool can_tell = false;           ///< Their own file said so at the open, and the marks can be read.
    uint64_t own_since_unix_ms = 0;  ///< As own_since_unix_ms().
    std::vector<RestoreMark> marks;  ///< As marks(): with any, the files were restored, whatever `can_tell` says.
  };
  /// The files' standing: own where `can_tell` and there is no mark. A copy whose marks are all
  /// cleared is this node's own again.
  Standing standing() const DANNAN_EXCLUDES(_mutex);

  /// Posts each mark found from here on to `executor`, in the order found and never inline, once it
  /// is on the disk. Marks found before are read with marks(): a watcher registers first and reads
  /// after, and may then see one mark both ways. The executor must outlive the watch.
  uint64_t watch(boost::asio::any_io_executor executor, std::function<void(RestoreMark)> notice) DANNAN_EXCLUDES(_mutex);
  /// Withdraws a watch; after it returns nothing more is posted for the token. An unknown token is nothing.
  void unwatch(uint64_t token) DANNAN_EXCLUDES(_mutex);
  /// Forgets one, durably; false for an id that is not here.
  bool clear(const std::array<uint8_t, 16>& id) DANNAN_EXCLUDES(_mutex);

 private:
  struct Own {
    FileIdentity identity;
    uint64_t since_unix_ms = 0;
  };
  // The file's contents; throws for one that does not open.
  Own read_own() const;
  // Writes own.meta anew; false, and no file left, where the file system keeps no birth time.
  bool write_own_locked() DANNAN_REQUIRES(_mutex);
  std::vector<RestoreMark> read_marks() const;
  // On the disk, then in memory.
  void keep_marks_locked(std::vector<RestoreMark> marks) DANNAN_REQUIRES(_mutex);
  void turn_locked(RestoreMark& mark, const Rotate& rotate) DANNAN_REQUIRES(_mutex);
  uint64_t now_unix_ms() const;

  const Options _options;
  const std::filesystem::path _own_path;
  const std::filesystem::path _marks_path;
  const Bytes _own_aad;
  const Bytes _marks_aad;

  mutable dannan::contract::IoMutex _mutex;
  Opened _opened DANNAN_GUARDED_BY(_mutex) = Opened::cannot_tell;
  uint64_t _since DANNAN_GUARDED_BY(_mutex) = 0;
  std::vector<RestoreMark> _marks DANNAN_GUARDED_BY(_mutex);
  bool _marks_unread DANNAN_GUARDED_BY(_mutex) = false;
  // own.meta names the file it is in: read so at the open, or written so since.
  bool _own_recorded DANNAN_GUARDED_BY(_mutex) = false;
  struct Watch {
    boost::asio::any_io_executor executor;
    std::function<void(RestoreMark)> notice;
  };
  std::map<uint64_t, Watch> _watches DANNAN_GUARDED_BY(_mutex);
  uint64_t _next_watch DANNAN_GUARDED_BY(_mutex) = 1;
};

}  // namespace dagda::heads
