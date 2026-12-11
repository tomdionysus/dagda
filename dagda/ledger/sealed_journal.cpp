//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/ledger/sealed_journal.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dannan/identity/crypto.h"
#include "dannan/identity/durable_file.h"

namespace dagda::ledger {
namespace {

void write_all(int fd, std::span<const uint8_t> bytes) {
  size_t done = 0;
  while (done < bytes.size()) {
    const auto n = ::write(fd, bytes.data() + done, bytes.size() - done);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) throw std::runtime_error(std::string("journal write failed: ") + std::strerror(errno));
    done += static_cast<size_t>(n);
  }
}

// The device failed a read. Never a tear: what it failed to give may be whole frames.
class ReadFailed : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// False at the end of the file. Throws ReadFailed if the device fails.
bool pread_all(const JournalRead& read, int fd, std::span<uint8_t> bytes, uint64_t offset) {
  size_t done = 0;
  while (done < bytes.size()) {
    const auto n = read(fd, bytes.subspan(done), offset + done);
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) throw ReadFailed("read at offset " + std::to_string(offset + done) + " failed: " + std::strerror(errno));
    if (n == 0) return false;
    done += static_cast<size_t>(n);
  }
  return true;
}

uint32_t read_be32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24U) | (static_cast<uint32_t>(p[1]) << 16U) | (static_cast<uint32_t>(p[2]) << 8U) | static_cast<uint32_t>(p[3]);
}

constexpr uint64_t frame_header = 4 + 12 + 16;

std::shared_ptr<const domain::StorageKey> required(std::shared_ptr<const domain::StorageKey> key) {
  if (!key) throw std::invalid_argument("a sealed journal needs a key");
  return key;
}

Bytes seal_frame(const domain::StorageKey& key, std::span<const uint8_t> aad, std::span<const uint8_t> plaintext, uint32_t max_frame,
                 const std::filesystem::path& path) {
  const auto sealed = dannan::identity::aes_gcm_seal(key.bytes(), plaintext, aad);
  if (sealed.ciphertext.size() > max_frame) throw std::runtime_error("journal frame too large: " + path.string());
  const auto length = static_cast<uint32_t>(sealed.ciphertext.size());
  Bytes frame;
  frame.reserve(frame_header + sealed.ciphertext.size());
  frame.push_back(static_cast<uint8_t>(length >> 24U));
  frame.push_back(static_cast<uint8_t>(length >> 16U));
  frame.push_back(static_cast<uint8_t>(length >> 8U));
  frame.push_back(static_cast<uint8_t>(length));
  frame.insert(frame.end(), sealed.nonce.begin(), sealed.nonce.end());
  frame.insert(frame.end(), sealed.tag.begin(), sealed.tag.end());
  frame.insert(frame.end(), sealed.ciphertext.begin(), sealed.ciphertext.end());
  return frame;
}

Bytes read_frame(int fd, const domain::StorageKey& key, const std::array<uint8_t, 8>& aad, uint32_t max_frame, uint64_t limit, uint64_t offset,
                 const JournalRead& read = read_journal_file) {
  std::array<uint8_t, 4> length_bytes{};
  if (offset + frame_header > limit || !pread_all(read, fd, length_bytes, offset))
    throw std::runtime_error("no journal frame at offset " + std::to_string(offset));
  const uint32_t length = read_be32(length_bytes.data());
  if (length > max_frame || offset + frame_header + length > limit)
    throw std::runtime_error("journal frame at offset " + std::to_string(offset) + " runs past the end");
  std::array<uint8_t, 12> nonce{};
  std::array<uint8_t, 16> tag{};
  Bytes ciphertext(length);
  if (!pread_all(read, fd, nonce, offset + 4) || !pread_all(read, fd, tag, offset + 16) || !pread_all(read, fd, ciphertext, offset + 32))
    throw std::runtime_error("short journal frame at offset " + std::to_string(offset));
  return dannan::identity::aes_gcm_open(key.bytes(), nonce, tag, ciphertext, aad);
}

// The plaintext of the frame at `offset` taken as `length` bytes of ciphertext, or nothing if it does not open.
std::optional<Bytes> open_frame(const JournalRead& read, int fd, const domain::StorageKey& key, const std::array<uint8_t, 8>& aad, uint64_t offset,
                                uint32_t length) {
  std::array<uint8_t, 12> nonce{};
  std::array<uint8_t, 16> tag{};
  Bytes ciphertext(length);
  if (!pread_all(read, fd, nonce, offset + 4) || !pread_all(read, fd, tag, offset + 16) || !pread_all(read, fd, ciphertext, offset + 32)) return std::nullopt;
  try {
    return dannan::identity::aes_gcm_open(key.bytes(), nonce, tag, ciphertext, aad);
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

// The first offset in [from, to) at which a whole frame stands. Its length must fit and its tag verify, so neither
// zeros nor old blocks are taken for one; a frame of no bytes, which nobody writes, is not looked for.
std::optional<uint64_t> find_frame(const JournalRead& read, int fd, const domain::StorageKey& key, const std::array<uint8_t, 8>& aad, uint32_t max_read_frame,
                                   uint64_t size, uint64_t from, uint64_t to) {
  constexpr uint64_t window = 256U * 1024U;
  if (size < frame_header) return std::nullopt;
  to = std::min(to, size - frame_header + 1);
  Bytes bytes;
  for (uint64_t start = from; start < to; start += window) {
    const auto count = std::min(window, to - start);
    bytes.resize(static_cast<size_t>(count + 3));
    if (!pread_all(read, fd, bytes, start)) return std::nullopt;
    for (uint64_t i = 0; i < count; ++i) {
      const uint32_t length = read_be32(bytes.data() + i);
      if (length == 0 || length > max_read_frame || length > size - (start + i) - frame_header) continue;
      if (open_frame(read, fd, key, aad, start + i, length)) return start + i;
    }
  }
  return std::nullopt;
}

// A journal's frames from its first byte, changing nothing, and how they end.
struct Walk {
  enum class End : uint8_t {
    whole,    // at the end of the file
    torn,     // at `offset`: what follows was never synced, and may be cut
    refused,  // at `offset`: what stands there was, or may have been
  };
  End end = End::whole;
  uint64_t offset = 0;
  uint64_t frames = 0;
  std::string why;
  // Opened, and then not accepted by the caller.
  bool unaccepted = false;
  // The frame it ended at is as long as it claims.
  bool fits = false;
};

struct WalkOf {
  const JournalRead& read;
  int fd;
  const domain::StorageKey& key;
  const std::array<uint8_t, 8>& aad;
  uint32_t max_read_frame;
  uint64_t size;
  bool many_to_a_sync;
  // A frame's offset and plaintext.
  std::function<void(uint64_t, std::span<const uint8_t>)> visit;
  // Bytes that are no whole frame, from and up to, with the reason; or, where the last is true, a frame whose length
  // alone is damaged, which `visit` gets next.
  std::function<void(uint64_t, uint64_t, const std::string&, bool)> passed;
};

// An append starts only once the one before it is synced, so damage with a whole frame behind it is damage to what was
// acknowledged, and is refused; alone at the end it is what a crash leaves. Two things a disk that filled under an older
// version leaves are gone past: a frame cut short with the next one begun inside it. ReadFailed goes to the caller, with
// `walk.offset` where it happened.
void walk_frames(const WalkOf& of, Walk& walk) {
  while (walk.offset < of.size) {
    const auto offset = walk.offset;
    const auto left = of.size - offset;
    std::array<uint8_t, 4> length_bytes{};
    if (left < length_bytes.size() || !pread_all(of.read, of.fd, length_bytes, offset)) {
      walk.end = Walk::End::torn;
      walk.why = "the file ends inside a frame's length";
      return;
    }
    const uint32_t length = read_be32(length_bytes.data());
    const bool possible = length <= of.max_read_frame;
    const auto claimed = frame_header + static_cast<uint64_t>(length);
    const bool fits = possible && claimed <= left;

    std::optional<Bytes> plain;
    if (fits) plain = open_frame(of.read, of.fd, of.key, of.aad, offset, length);
    uint64_t next = offset + claimed;
    if (!plain) {
      walk.fits = fits;
      walk.why = !possible ? "a frame's length of " + std::to_string(length) + " bytes is past the limit of " + std::to_string(of.max_read_frame)
                 : !fits   ? "a frame of " + std::to_string(claimed) + " bytes runs past the end of the file"
                           : "a frame of " + std::to_string(claimed) + " bytes does not open";
      const auto find = [&](uint64_t from, uint64_t to) {
        return find_frame(of.read, of.fd, of.key, of.aad, of.max_read_frame, of.size, from, to);
      };
      // Up to the end it claims first, and no further where nothing has opened yet and more than this one was written:
      // the key may be another's, and then the rest says no more.
      const auto end = fits ? offset + claimed : of.size;
      auto found = find(offset + 1, end);
      if (!found && !of.many_to_a_sync && fits && end < of.size && length != 0 && walk.frames == 0) {
        walk.end = Walk::End::refused;
        walk.why += ", the first of the file and not the last, so it is damaged or sealed under another key";
        return;
      }
      if (!found && end < of.size) found = find(end, of.size);
      if (!found) {
        walk.end = Walk::End::torn;
        return;
      }
      const auto gap = *found - offset;
      const bool inside = gap < frame_header || (possible && *found < offset + claimed);
      if (!inside) {
        walk.end = of.many_to_a_sync ? Walk::End::torn : Walk::End::refused;
        walk.why += ", and a whole frame stands at offset " + std::to_string(*found);
        return;
      }
      if (gap > frame_header) plain = open_frame(of.read, of.fd, of.key, of.aad, offset, static_cast<uint32_t>(gap - frame_header));
      of.passed(offset, *found, plain ? walk.why + ": only its length is damaged, and it was read" : walk.why + ": the next frame begins inside it",
                plain.has_value());
      walk.why.clear();
      next = *found;
    }
    if (plain) {
      try {
        of.visit(offset, *plain);
      } catch (const ReadFailed&) {
        throw;
      } catch (const std::exception& error) {
        walk.end = Walk::End::refused;
        walk.unaccepted = true;
        walk.why = error.what();
        return;
      }
      ++walk.frames;
    }
    walk.offset = next;
  }
}

// What a refusal says, the offset and the reason in it.
std::string refusal(const Walk& walk) {
  return walk.unaccepted ? "holds a frame at offset " + std::to_string(walk.offset) + " this version cannot read: " + walk.why
                         : "is damaged at offset " + std::to_string(walk.offset) + ": " + walk.why;
}

}  // namespace

int64_t read_journal_file(int fd, std::span<uint8_t> into, uint64_t offset) { return ::pread(fd, into.data(), into.size(), static_cast<off_t>(offset)); }

int sync_journal_file(int fd) { return ::fsync(fd); }

SealedJournal::SealedJournal(std::filesystem::path path, std::shared_ptr<const domain::StorageKey> key, std::array<uint8_t, 8> aad, uint32_t max_frame,
                             dannan::status::ScopedLogger logger, JournalRead read, JournalSync sync)
    : _path(std::move(path)),
      _key(required(std::move(key))),
      _aad(aad),
      _max_frame(max_frame),
      _logger(std::move(logger)),
      _read(std::move(read)),
      _sync(std::move(sync)) {
  // A file read by offset and never replayed (the trie's nodes) appends
  // after what is already there.
  std::error_code ec;
  if (const auto size = std::filesystem::file_size(_path, ec); !ec) _bytes = _durable_bytes = size;
}

SealedJournal::~SealedJournal() { close_fd(); }

int SealedJournal::fd() const {
  if (_fd < 0) {
    _fd = ::open(_path.c_str(), O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (_fd < 0) throw std::runtime_error("cannot open journal " + _path.string() + ": " + std::strerror(errno));
  }
  return _fd;
}

void SealedJournal::close_fd() const noexcept {
  if (_fd >= 0) {
    ::close(_fd);
    _fd = -1;
  }
}

void SealedJournal::sync_file(int fd) const {
  int rc;
  do {
    rc = _sync(fd);
  } while (rc != 0 && errno == EINTR);
  if (rc != 0) throw std::runtime_error("journal sync failed: " + _path.string() + ": " + std::strerror(errno));
}

size_t SealedJournal::replay(const std::function<void(std::span<const uint8_t>)>& apply, uint32_t max_read_frame, std::string_view what,
                             const std::function<void()>& before_cut, Synced synced) {
  return replay_with_offsets([&](uint64_t, std::span<const uint8_t> plain) { apply(plain); }, max_read_frame, what, before_cut, synced);
}

size_t SealedJournal::replay_with_offsets(const std::function<void(uint64_t, std::span<const uint8_t>)>& apply, uint32_t max_read_frame, std::string_view what,
                             const std::function<void()>& before_cut, Synced synced) {
  close_fd();
  _frames = _durable_frames = 0;
  _bytes = _durable_bytes = 0;
  _cut_due = _reset_due = _gave_up = false;
  if (!std::filesystem::exists(_path)) return 0;
  const int fd = ::open(_path.c_str(), O_RDWR | O_CLOEXEC);
  if (fd < 0) throw std::runtime_error("cannot read " + std::string(what) + " " + _path.string());
  struct stat st{};
  if (::fstat(fd, &st) != 0) {
    const auto saved = errno;
    ::close(fd);
    throw std::runtime_error("cannot stat " + std::string(what) + ": " + std::strerror(saved));
  }
  const auto file_size = static_cast<uint64_t>(st.st_size);
  Walk walk;
  try {
    walk_frames({_read, fd, *_key, _aad, max_read_frame, file_size, synced == Synced::several, apply,
                 [&](uint64_t from, uint64_t to, const std::string& why, bool) {
                   _logger.warn(std::string(what) + " goes past a damaged part path=" + _path.string() + " offset=" + std::to_string(from) +
                                " bytes=" + std::to_string(to - from) + " reason=" + why);
                 }},
                walk);
  } catch (const ReadFailed& error) {
    // This file's, or one `apply` reads: a trie's nodes.
    ::close(fd);
    throw std::runtime_error(std::string(what) + " " + _path.string() + " cannot be replayed past offset " + std::to_string(walk.offset) + ": " + error.what() +
                             "; nothing was changed");
  } catch (...) {
    ::close(fd);
    throw;
  }
  if (walk.end == Walk::End::refused) {
    ::close(fd);
    throw Refused(std::string(what) + " " + _path.string() + " " + refusal(walk) + "; nothing was changed");
  }
  const auto offset = walk.offset;
  _frames = walk.frames;
  if (offset != file_size) {
    _logger.warn(std::string(what) + " recovered path=" + _path.string() + " offset=" + std::to_string(offset) +
                 " dropped_bytes=" + std::to_string(file_size - offset) + " reason=" + walk.why);
    try {
      if (before_cut) before_cut();
      if (::ftruncate(fd, static_cast<off_t>(offset)) != 0) throw std::runtime_error("cannot truncate " + std::string(what) + ": " + std::strerror(errno));
      sync_file(fd);
    } catch (...) {
      ::close(fd);
      throw;
    }
  }
  if (::close(fd) != 0) throw std::runtime_error("cannot close " + std::string(what));
  _bytes = _durable_bytes = offset;
  _durable_frames = _frames;
  return _frames;
}

void SealedJournal::append(std::span<const uint8_t> plaintext) {
  (void)append_unsynced(plaintext);
  sync();
}

uint64_t SealedJournal::append_unsynced(std::span<const uint8_t> plaintext) {
  const auto frame = seal_frame(*_key, _aad, plaintext, _max_frame, _path);
  if (_cut_due || _reset_due) cut_back();
  _gave_up = false;
  const auto offset = _bytes;
  try {
    write_all(fd(), frame);
  } catch (const std::exception& error) {
    give_up_unsynced(error);
    throw;
  }
  ++_frames;
  _bytes += frame.size();
  return offset;
}

void SealedJournal::sync() {
  if (_gave_up) throw std::runtime_error("journal " + _path.string() + " has nothing to sync: the frames appended to it were given up when the disk failed");
  if (_fd < 0) return;
  try {
    sync_file(_fd);
  } catch (const std::exception& error) {
    give_up_unsynced(error);
    throw;
  }
  if (_failing) _logger.info("journal " + _path.string() + " takes writes again");
  _failing = false;
  _durable_frames = _frames;
  _durable_bytes = _bytes;
}

void SealedJournal::note_failed(const std::exception& why) noexcept {
  if (!_failing) _logger.warn("journal " + _path.string() + " takes no writes: " + why.what());
  _failing = true;
}

void SealedJournal::give_up_unsynced(const std::exception& why) noexcept {
  note_failed(why);
  _frames = _durable_frames;
  _bytes = _durable_bytes;
  _gave_up = true;
  _cut_due = true;
  try {
    cut_back();
  } catch (const std::exception&) {
    // Tried again before the next append, which says why if it still fails.
  }
}

void SealedJournal::cut_back() {
  const auto refused = [this](const std::string& why) {
    return std::runtime_error("journal " + _path.string() +
                              " takes nothing until its disk does: an earlier write failed and what it left cannot be cut off: " + why);
  };
  if (_reset_due) {
    try {
      reset();
    } catch (const std::exception& error) {
      throw refused(error.what());
    }
    return;
  }
  try {
    struct stat st{};
    if (::fstat(fd(), &st) != 0) throw std::runtime_error(std::string("cannot stat it: ") + std::strerror(errno));
    // Never made longer: what was synced is gone, and not by this journal.
    if (static_cast<uint64_t>(st.st_size) < _durable_bytes)
      throw std::runtime_error("it holds " + std::to_string(st.st_size) + " bytes of the " + std::to_string(_durable_bytes) + " that were synced");
    if (::ftruncate(fd(), static_cast<off_t>(_durable_bytes)) != 0) throw std::runtime_error(std::strerror(errno));
    sync_file(fd());
  } catch (const std::exception& error) {
    throw refused(error.what());
  }
  _cut_due = false;
}

Bytes SealedJournal::read_at(uint64_t offset) const { return read_frame(fd(), *_key, _aad, _max_frame, _bytes, offset, _read); }

SealedJournal::FrameReader::FrameReader(int fd, std::shared_ptr<const domain::StorageKey> key, std::array<uint8_t, 8> aad, uint32_t max_frame, uint64_t limit)
    : _fd(fd), _key(std::move(key)), _aad(aad), _max_frame(max_frame), _limit(limit) {}

SealedJournal::FrameReader::~FrameReader() { ::close(_fd); }

Bytes SealedJournal::FrameReader::read_at(uint64_t offset) const { return read_frame(_fd, *_key, _aad, _max_frame, _limit, offset); }

std::shared_ptr<const SealedJournal::FrameReader> SealedJournal::reader() const {
  const int copy = ::fcntl(fd(), F_DUPFD_CLOEXEC, 0);
  if (copy < 0) throw std::runtime_error("cannot duplicate journal " + _path.string() + ": " + std::strerror(errno));
  return std::shared_ptr<const FrameReader>(new FrameReader(copy, _key, _aad, _max_frame, _bytes));
}

std::optional<bool> SealedJournal::probe(const std::filesystem::path& path, const domain::StorageKey& key, std::array<uint8_t, 8> aad, uint32_t max_read_frame,
                                         uint64_t offset) {
  std::error_code ec;
  const auto size = std::filesystem::file_size(path, ec);
  if (ec || size == 0) return std::nullopt;
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) throw std::runtime_error("cannot open journal " + path.string() + ": " + std::strerror(errno));
  try {
    (void)read_frame(fd, key, aad, max_read_frame, size, offset);
  } catch (const std::exception&) {
    ::close(fd);
    return false;
  }
  ::close(fd);
  return true;
}

bool SealedJournal::holds_only_a_torn_frame(const std::filesystem::path& path, uint32_t max_read_frame) {
  std::error_code ec;
  const auto size = std::filesystem::file_size(path, ec);
  if (ec || size == 0) return false;
  if (size < frame_header) return true;
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) throw std::runtime_error("cannot open journal " + path.string() + ": " + std::strerror(errno));
  std::array<uint8_t, 4> length_bytes{};
  bool read = false;
  try {
    read = pread_all(read_journal_file, fd, length_bytes, 0);
  } catch (const ReadFailed& error) {
    ::close(fd);
    throw std::runtime_error("cannot read journal " + path.string() + ": " + error.what());
  }
  ::close(fd);
  if (!read) throw std::runtime_error("cannot read journal " + path.string());
  const uint32_t length = read_be32(length_bytes.data());
  return length <= max_read_frame && frame_header + length > size;
}

SealedJournal::Rekeyed SealedJournal::rekey(const std::filesystem::path& path, const domain::StorageKey& from, const domain::StorageKey& to,
                                            std::array<uint8_t, 8> aad, uint32_t max_read_frame, const JournalRead& read) {
  Rekeyed out;
  std::error_code ec;
  const auto size = std::filesystem::file_size(path, ec);
  if (ec || size == 0) return out;
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) throw std::runtime_error("cannot open journal " + path.string() + ": " + std::strerror(errno));
  std::string rewritten;
  Walk walk;
  try {
    walk_frames({read, fd, from, aad, max_read_frame, size, false,
                 [&](uint64_t, std::span<const uint8_t> plain) {
                   const auto frame = seal_frame(to, aad, plain, std::numeric_limits<uint32_t>::max(), path);
                   rewritten.append(reinterpret_cast<const char*>(frame.data()), frame.size());
                 },
                 [&](uint64_t begin, uint64_t end, const std::string&, bool visited) {
                   if (visited) return;
                   Bytes part(static_cast<size_t>(end - begin));
                   if (!pread_all(read, fd, part, begin)) throw std::runtime_error("cannot read journal " + path.string());
                   rewritten.append(reinterpret_cast<const char*>(part.data()), part.size());
                 }},
                walk);
  } catch (const ReadFailed& error) {
    ::close(fd);
    throw std::runtime_error("journal " + path.string() + " cannot be rekeyed past offset " + std::to_string(walk.offset) + ": " + error.what() +
                             "; nothing was changed");
  } catch (...) {
    ::close(fd);
    throw;
  }
  ::close(fd);
  if (walk.end == Walk::End::refused || walk.frames == 0)
    throw std::runtime_error("journal " + path.string() + " cannot be rekeyed: it " + refusal(walk) + "; nothing was changed");
  out.frames = walk.frames;
  out.dropped_bytes = size - walk.offset;
  dannan::identity::durable_replace_file(path, rewritten);
  return out;
}

SealedJournal::ReadOnlyScan SealedJournal::read_only(const std::filesystem::path& path, const domain::StorageKey& key, std::array<uint8_t, 8> aad,
                                                     uint32_t max_read_frame, const std::function<void(std::span<const uint8_t>)>& visit) {
  ReadOnlyScan out;
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    if (errno == ENOENT) return out;
    throw std::runtime_error("cannot open journal " + path.string() + ": " + std::strerror(errno));
  }
  struct stat st{};
  if (::fstat(fd, &st) != 0 || st.st_size < 0) {
    const auto saved = errno;
    ::close(fd);
    throw std::runtime_error("cannot stat journal " + path.string() + ": " + std::strerror(saved));
  }
  const auto size = static_cast<uint64_t>(st.st_size);
  Walk walk;
  try {
    const JournalRead read = read_journal_file;
    walk_frames({read, fd, key, aad, max_read_frame, size, false, [&](uint64_t, std::span<const uint8_t> plain) { visit(plain); },
                 [&](uint64_t, uint64_t, const std::string&, bool visited) { ++(visited ? out.damaged_lengths : out.parts_passed); }},
                walk);
  } catch (const ReadFailed& error) {
    ::close(fd);
    throw std::runtime_error("cannot read journal " + path.string() + ": " + error.what());
  } catch (...) {
    ::close(fd);
    throw;
  }
  ::close(fd);
  out.frames = walk.frames;
  out.tail_bytes = size - walk.offset;
  out.stopped_at_a_whole_frame = walk.end == Walk::End::refused || (walk.end == Walk::End::torn && walk.frames == 0 && walk.fits);
  return out;
}

Bytes SealedJournal::read_only_frame(int fd, const domain::StorageKey& key, std::array<uint8_t, 8> aad, uint32_t max_read_frame, uint64_t size,
                                     uint64_t offset) {
  return read_frame(fd, key, aad, max_read_frame, size, offset);
}

void SealedJournal::reset() {
  close_fd();
  _reset_due = true;
  try {
    dannan::identity::durable_replace_file(_path, {});
  } catch (const std::exception& error) {
    note_failed(error);
    throw;
  }
  _frames = _durable_frames = 0;
  _bytes = _durable_bytes = 0;
  _cut_due = _reset_due = false;
}

}  // namespace dagda::ledger
