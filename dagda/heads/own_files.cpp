//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/heads/own_files.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <boost/asio/post.hpp>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <utility>

#include "dannan/encoding/base.h"
#include "dannan/identity/crypto.h"
#include "dannan/identity/durable_file.h"

namespace dagda::heads {
namespace {

using dannan::contract::Lock;
using dannan::encoding::hex;
using dannan::net::Reader;
using dannan::net::Writer;

constexpr Magic own_magic{'D', 'G', 'O', 'W', 'N', 'F', '0', '1'};
constexpr Magic marks_magic{'D', 'G', 'R', 'S', 'T', 'M', '0', '1'};

std::string_view as_text(std::span<const uint8_t> bytes) { return {reinterpret_cast<const char*>(bytes.data()), bytes.size()}; }

Bytes read_whole(const std::filesystem::path& path) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) throw std::runtime_error("cannot open " + path.string());
  Bytes bytes(std::istreambuf_iterator<char>(stream), {});
  if (stream.bad()) throw std::runtime_error("cannot read " + path.string());
  return bytes;
}

[[noreturn]] void refuse(const std::string& what, const std::filesystem::path& path) {
  throw std::runtime_error(what + " " + path.string() + ": " + std::strerror(errno));
}

// A file open for writing, closed on the way out.
class Descriptor {
 public:
  explicit Descriptor(int fd) : _fd(fd) {}
  ~Descriptor() {
    if (_fd >= 0) ::close(_fd);
  }
  Descriptor(const Descriptor&) = delete;
  Descriptor& operator=(const Descriptor&) = delete;
  int get() const { return _fd; }

 private:
  const int _fd;
};

std::array<uint8_t, 16> random_name() { return NodeId::random().bytes; }

void write_optional(Writer& out, const std::optional<NodeId>& id) {
  out.u32(id ? 1 : 0);
  out.fixed(id ? id->bytes : NodeId{}.bytes);
}

std::optional<NodeId> read_optional(Reader& in) {
  const auto present = in.u32();
  if (present > 1) throw std::runtime_error("bad flag");
  NodeId id{in.fixed<16>()};
  return present == 1 ? std::optional(id) : std::nullopt;
}

}  // namespace

std::optional<FileIdentity> host_file_identity(const std::filesystem::path& path) {
  const auto joined = [](int64_t seconds, int64_t nanoseconds) {
    return static_cast<uint64_t>(seconds) * 1'000'000'000ULL + static_cast<uint64_t>(nanoseconds);
  };
#if defined(__linux__)
  struct statx told{};
  if (::statx(AT_FDCWD, path.c_str(), AT_SYMLINK_NOFOLLOW, STATX_INO | STATX_BTIME, &told) != 0) refuse("cannot ask about", path);
  if ((told.stx_mask & STATX_BTIME) == 0 || (told.stx_mask & STATX_INO) == 0) return std::nullopt;
  return FileIdentity{told.stx_ino, joined(told.stx_btime.tv_sec, told.stx_btime.tv_nsec)};
#elif defined(__APPLE__)
  struct stat told{};
  if (::lstat(path.c_str(), &told) != 0) refuse("cannot ask about", path);
  return FileIdentity{told.st_ino, joined(told.st_birthtimespec.tv_sec, told.st_birthtimespec.tv_nsec)};
#else
  (void)joined;
  (void)path;
  return std::nullopt;
#endif
}

OwnFiles::OwnFiles(Options options)
    : _options(std::move(options)),
      _own_path(_options.directory / "own.meta"),
      _marks_path(_options.directory / "restored.meta"),
      _own_aad(_options.aad(own_magic)),
      _marks_aad(_options.aad(marks_magic)) {
  if (!_options.files) throw std::invalid_argument("a head directory's own files need the file system");
  try {
    _marks = read_marks();
  } catch (const std::exception& error) {
    _marks_unread = true;
    _options.logger.warn("the record of restores found here cannot be read, so whether these files were restored is not known: " + _marks_path.string() + ": " +
                         error.what());
  }
}

uint64_t OwnFiles::now_unix_ms() const { return _options.wall ? static_cast<uint64_t>(_options.wall->unix_ms()) : 0; }

OwnFiles::Own OwnFiles::read_own() const {
  const auto plaintext = open_file(*_options.key, own_magic, _own_aad, read_whole(_own_path));
  Reader in(plaintext);
  Own own;
  own.identity.inode = in.u64();
  own.identity.birth_ns = in.u64();
  own.since_unix_ms = in.u64();
  in.finish();
  return own;
}

// The file's identity goes into the file, so it is asked of the new file before it has a word in
// it, and the rename keeps it.
bool OwnFiles::write_own_locked() {
  const std::filesystem::path making = _own_path.string() + ".new";
  std::error_code ignored;
  std::filesystem::remove(making, ignored);
  std::optional<FileIdentity> identity;
  const auto since = now_unix_ms();
  {
    const Descriptor file(::open(making.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600));
    if (file.get() < 0) refuse("cannot make", making);
    identity = _options.identity(making);
    if (identity) {
      Writer out;
      out.u64(identity->inode);
      out.u64(identity->birth_ns);
      out.u64(since);
      const auto sealed = seal_file(*_options.key, own_magic, _own_aad, out.data());
      for (size_t written = 0; written < sealed.size();) {
        const auto count = ::write(file.get(), sealed.data() + written, sealed.size() - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) refuse("cannot write", making);
        written += static_cast<size_t>(count);
      }
      if (::fsync(file.get()) != 0) refuse("cannot sync", making);
    }
  }
  if (!identity) {
    std::filesystem::remove(making, ignored);
    if (std::filesystem::remove(_own_path)) dannan::identity::durable_sync_directory(_options.directory, *_options.files);
    return false;
  }
  if (::rename(making.c_str(), _own_path.c_str()) != 0) refuse("cannot put in place", _own_path);
  dannan::identity::durable_sync_directory(_options.directory, *_options.files);
  _since = since;
  return true;
}

std::vector<RestoreMark> OwnFiles::read_marks() const {
  std::vector<RestoreMark> marks;
  if (!std::filesystem::exists(_marks_path)) return marks;
  const auto plaintext = open_file(*_options.key, marks_magic, _marks_aad, read_whole(_marks_path));
  Reader in(plaintext);
  const auto count = in.u32();
  if (count > marks_limit) throw std::runtime_error("too many marks");
  for (uint32_t i = 0; i < count; ++i) {
    RestoreMark mark;
    mark.id = in.fixed<16>();
    mark.when_unix_ms = in.u64();
    const auto by = in.u32();
    if (by != static_cast<uint32_t>(RestoredBy::copy) && by != static_cast<uint32_t>(RestoredBy::peer)) throw std::runtime_error("bad mark");
    mark.by = static_cast<RestoredBy>(by);
    mark.old_author = read_optional(in);
    mark.new_author = read_optional(in);
    marks.push_back(mark);
  }
  in.finish();
  return marks;
}

void OwnFiles::keep_marks_locked(std::vector<RestoreMark> marks) {
  if (marks.size() > marks_limit) {
    _options.logger.warn("more than " + std::to_string(marks_limit) +
                         " restores found here are not cleared; the oldest is forgotten: " + _options.directory.string());
    marks.erase(marks.begin(), marks.end() - static_cast<ptrdiff_t>(marks_limit));
  }
  Writer out;
  out.u32(static_cast<uint32_t>(marks.size()));
  for (const auto& mark : marks) {
    out.fixed(mark.id);
    out.u64(mark.when_unix_ms);
    out.u32(static_cast<uint32_t>(mark.by));
    write_optional(out, mark.old_author);
    write_optional(out, mark.new_author);
  }
  _options.replace_file(_marks_path, as_text(seal_file(*_options.key, marks_magic, _marks_aad, out.data())));
  _marks = std::move(marks);
}

// The mark, on the disk before the author it names is written.
void OwnFiles::turn_locked(RestoreMark& mark, const Rotate& rotate) {
  if (mark.old_author) mark.new_author = NodeId::random();
  auto marks = _marks;
  marks.push_back(mark);
  keep_marks_locked(std::move(marks));
  // Told once it is kept, whatever becomes of the author: the files are a copy either way. Posted
  // under the lock, which keeps the marks in order; nothing runs here.
  for (const auto& [_, watch] : _watches) boost::asio::post(watch.executor, [notice = watch.notice, mark] { notice(mark); });
  if (mark.new_author) rotate(*mark.new_author);
  _options.logger.warn(
      "these files are an older copy of this node's state, put back; " +
      (mark.new_author ? "commits are made as a new author from here on (" + hex(mark.old_author->bytes) + " before, " + hex(mark.new_author->bytes) + " now)"
                       : std::string("no author had written here")) +
      " found-by=" + (mark.by == RestoredBy::copy ? "copy" : "peer") + " mark=" + hex(mark.id) + " path=" + _options.directory.string());
}

OwnFiles::Opened OwnFiles::settle(bool fresh, const CurrentAuthor& author, const Rotate& rotate) {
  Lock lock(_mutex);
  _opened = Opened::cannot_tell;
  if (!_options.identity) return _opened;
  if (!std::filesystem::exists(_own_path)) {
    // A store from before this file, or a first open: kept as it is. A disk without room for the
    // file keeps the node from nothing it could do yesterday.
    try {
      if (write_own_locked() && fresh) _opened = Opened::own;
    } catch (const std::exception& error) {
      _options.logger.warn("cannot record that these files are this node's own, so a restore could not be told: " + std::string(error.what()));
    }
    return _opened;
  }

  std::optional<Own> own;
  try {
    own = read_own();
  } catch (const std::exception& error) {
    _options.logger.warn("the file that tells a copy from the original cannot be read, so these files are taken for a copy: " + _own_path.string() + ": " +
                         error.what());
  }
  if (own && _options.identity(_own_path) == own->identity) {
    _since = own->since_unix_ms;
    _own_recorded = true;
    _opened = Opened::own;
    return _opened;
  }

  RestoreMark mark;
  mark.id = random_name();
  mark.when_unix_ms = now_unix_ms();
  mark.by = RestoredBy::copy;
  mark.old_author = author();
  turn_locked(mark, rotate);
  _own_recorded = write_own_locked();
  _opened = Opened::copy;
  return _opened;
}

RestoreMark OwnFiles::found_by_peer(const std::optional<NodeId>& author, const Rotate& rotate) {
  Lock lock(_mutex);
  RestoreMark mark;
  mark.id = random_name();
  mark.when_unix_ms = now_unix_ms();
  mark.by = RestoredBy::peer;
  mark.old_author = author;
  turn_locked(mark, rotate);
  return mark;
}

OwnFiles::Opened OwnFiles::opened() const {
  Lock lock(_mutex);
  return _marks_unread && _opened == Opened::own ? Opened::cannot_tell : _opened;
}

uint64_t OwnFiles::own_since_unix_ms() const {
  Lock lock(_mutex);
  return _since;
}

std::vector<RestoreMark> OwnFiles::marks() const {
  Lock lock(_mutex);
  return _marks;
}

OwnFiles::Standing OwnFiles::standing() const {
  Lock lock(_mutex);
  const bool own = _opened == Opened::own || (_opened == Opened::copy && _own_recorded);
  return {own && !_marks_unread, _since, _marks};
}

uint64_t OwnFiles::watch(boost::asio::any_io_executor executor, std::function<void(RestoreMark)> notice) {
  if (!notice) throw std::invalid_argument("heads::OwnFiles::watch: no notice");
  Lock lock(_mutex);
  const auto token = _next_watch++;
  _watches.emplace(token, Watch{std::move(executor), std::move(notice)});
  return token;
}

void OwnFiles::unwatch(uint64_t token) {
  Lock lock(_mutex);
  _watches.erase(token);
}

bool OwnFiles::clear(const std::array<uint8_t, 16>& id) {
  Lock lock(_mutex);
  auto marks = _marks;
  const auto found = std::find_if(marks.begin(), marks.end(), [&](const RestoreMark& mark) { return mark.id == id; });
  if (found == marks.end()) return false;
  marks.erase(found);
  keep_marks_locked(std::move(marks));
  return true;
}

}  // namespace dagda::heads
