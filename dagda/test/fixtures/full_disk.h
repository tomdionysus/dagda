//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <sys/resource.h>

#include <csignal>
#include <cstdint>
#include <filesystem>
#include <stdexcept>

namespace dagda::test {

// A disk that fills part of the way through a write: while this lives, no file of the process grows past
// `path`'s size and `spare` bytes more. The write that meets the bound is cut short and the next one fails,
// as on a full disk, but with EFBIG.
class FullAt {
 public:
  FullAt(const std::filesystem::path& path, uint64_t spare) {
    if (::getrlimit(RLIMIT_FSIZE, &_before) != 0) throw std::runtime_error("cannot read the file size limit");
    auto limit = _before;
    limit.rlim_cur = static_cast<rlim_t>(std::filesystem::file_size(path) + spare);
    _before_signal = std::signal(SIGXFSZ, SIG_IGN);
    if (::setrlimit(RLIMIT_FSIZE, &limit) != 0) throw std::runtime_error("cannot set the file size limit");
  }
  ~FullAt() {
    (void)::setrlimit(RLIMIT_FSIZE, &_before);
    (void)std::signal(SIGXFSZ, _before_signal);
  }
  FullAt(const FullAt&) = delete;
  FullAt& operator=(const FullAt&) = delete;

 private:
  rlimit _before{};
  void (*_before_signal)(int) = SIG_DFL;
};

// While this lives the process can open no file.
class NoMoreFiles {
 public:
  NoMoreFiles() {
    if (::getrlimit(RLIMIT_NOFILE, &_before) != 0) throw std::runtime_error("cannot read the open file limit");
    auto limit = _before;
    limit.rlim_cur = 0;
    if (::setrlimit(RLIMIT_NOFILE, &limit) != 0) throw std::runtime_error("cannot set the open file limit");
  }
  ~NoMoreFiles() { (void)::setrlimit(RLIMIT_NOFILE, &_before); }
  NoMoreFiles(const NoMoreFiles&) = delete;
  NoMoreFiles& operator=(const NoMoreFiles&) = delete;

 private:
  rlimit _before{};
};

}  // namespace dagda::test
