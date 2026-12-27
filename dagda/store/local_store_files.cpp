//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/local_store_files.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <string>
#include <system_error>

#include "dagda/store/write_behind.h"

namespace dagda::store {
namespace {

void write_all(int fd, std::span<const uint8_t> bytes) {
  size_t done = 0;
  while (done < bytes.size()) {
    const auto n = ::write(fd, bytes.data() + done, bytes.size() - done);
    if (n < 0) {
      if (errno == EINTR) continue;
      throw std::runtime_error(std::strerror(errno));
    }
    done += static_cast<size_t>(n);
  }
}

}  // namespace

void PosixLocalStoreFiles::install(const std::filesystem::path& path, std::span<const uint8_t> head, std::span<const uint8_t> body) {
  std::filesystem::create_directories(path.parent_path());
  // Layout v18's temporary name: the store's start-up deletes whatever it
  // finds named ".tmp". The first number free: one may be another write's, or
  // left by a process that had this pid.
  const std::string stem = path.string() + ".tmp." + std::to_string(::getpid()) + ".";
  std::string temp;
  int fd = -1;
  for (uint64_t number = 0; fd < 0; ++number) {
    temp = stem + std::to_string(number);
    fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0 && errno != EEXIST) throw std::runtime_error(std::strerror(errno));
  }
  try {
    write_all(fd, head);
    write_all(fd, body);
    // Durability is the domain's barrier, never an fsync here; nothing written
    // should sit dirty behind a control commit either.
    start_writeback(fd);
    const int close_rc = ::close(fd);
    fd = -1;
    if (close_rc != 0) throw std::runtime_error(std::strerror(errno));
    if (::rename(temp.c_str(), path.c_str()) != 0) throw std::runtime_error(std::strerror(errno));
  } catch (...) {
    if (fd >= 0) ::close(fd);
    std::error_code ignored;
    std::filesystem::remove(temp, ignored);
    throw;
  }
}

Bytes PosixLocalStoreFiles::read(const std::filesystem::path& path) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) throw std::runtime_error("cannot open object: " + std::string(std::strerror(errno)));
  struct stat st{};
  if (::fstat(fd, &st) != 0 || st.st_size < 0) {
    const auto error = std::string(std::strerror(errno));
    ::close(fd);
    throw std::runtime_error("cannot stat object: " + error);
  }
  Bytes out(static_cast<size_t>(st.st_size));
  size_t done = 0;
  while (done < out.size()) {
    const auto n = ::read(fd, out.data() + done, out.size() - done);
    if (n < 0) {
      if (errno == EINTR) continue;
      const auto error = std::string(std::strerror(errno));
      ::close(fd);
      throw std::runtime_error("cannot read object: " + error);
    }
    if (n == 0) {
      ::close(fd);
      throw std::runtime_error("short object read");
    }
    done += static_cast<size_t>(n);
  }
  if (::close(fd) != 0) throw std::runtime_error("cannot close object: " + std::string(std::strerror(errno)));
  return out;
}

bool LocalStoreFiles::read_at_into(const std::filesystem::path& path, uint64_t offset, std::span<uint8_t> into) {
  const auto read = read_at(path, offset, into.size());
  if (!read) return false;
  std::copy(read->begin(), read->end(), into.begin());
  return true;
}

std::optional<Bytes> PosixLocalStoreFiles::read_at(const std::filesystem::path& path, uint64_t offset, size_t size) {
  std::optional<Bytes> out(std::in_place, size);
  if (!read_at_into(path, offset, *out)) out.reset();
  return out;
}

bool PosixLocalStoreFiles::read_at_into(const std::filesystem::path& path, uint64_t offset, std::span<uint8_t> into) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) throw std::runtime_error("cannot open pack: " + std::string(std::strerror(errno)));
  bool whole = true;
  size_t done = 0;
  while (done < into.size()) {
    const auto n = ::pread(fd, into.data() + done, into.size() - done, static_cast<off_t>(offset + done));
    if (n < 0) {
      if (errno == EINTR) continue;
      const auto error = std::string(std::strerror(errno));
      ::close(fd);
      throw std::runtime_error("cannot read pack: " + error);
    }
    if (n == 0) {
      whole = false;
      break;
    }
    done += static_cast<size_t>(n);
  }
  if (::close(fd) != 0) throw std::runtime_error("cannot close pack: " + std::string(std::strerror(errno)));
  return whole;
}

void PosixLocalStoreFiles::append(const std::filesystem::path& path, std::span<const uint8_t> head, std::span<const uint8_t> body) {
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
  if (fd < 0) throw std::runtime_error("cannot open pack: " + std::string(std::strerror(errno)));
  try {
    write_all(fd, head);
    write_all(fd, body);
  } catch (...) {
    ::close(fd);
    throw;
  }
  if (::close(fd) != 0) throw std::runtime_error("cannot close pack: " + std::string(std::strerror(errno)));
}

bool PosixLocalStoreFiles::truncate(const std::filesystem::path& path, uint64_t size) {
  const int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
  if (fd < 0) return false;
  const bool cut = ::ftruncate(fd, static_cast<off_t>(size)) == 0;
  ::close(fd);
  return cut;
}

bool PosixLocalStoreFiles::set_time(const std::filesystem::path& path, std::filesystem::file_time_type time) {
  std::error_code error;
  std::filesystem::last_write_time(path, time, error);
  return !error;
}

std::vector<std::pair<std::filesystem::path, uint64_t>> PosixLocalStoreFiles::list(const std::filesystem::path& dir) {
  std::vector<std::pair<std::filesystem::path, uint64_t>> files;
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator(dir, error)) {
    if (error) break;
    if (!entry.is_regular_file()) continue;
    std::error_code size_error;
    const auto size = entry.file_size(size_error);
    if (size_error) throw std::runtime_error("cannot size " + entry.path().string() + ": " + size_error.message());
    files.push_back({entry.path(), size});
  }
  if (error) throw std::runtime_error("cannot list " + dir.string() + ": " + error.message());
  return files;
}

}  // namespace dagda::store
