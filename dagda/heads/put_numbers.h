//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <compare>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>

#include "dagda/export.h"
#include "dagda/heads/record.h"
#include "dannan/contract/thread_safety.h"

/// The numbers a node's holds put objects under, and which of them are closed.
namespace dagda::heads {

/// What one hold's puts are claimed under: the author, and a number that author gives once.
struct PutNumber {
  NodeId author{};      ///< Who puts.
  uint64_t number = 0;  ///< From 1.
  /// Ordered by author, then number.
  auto operator<=>(const PutNumber&) const = default;
};

/// Which numbers of this node's authors are open. In memory only: the replica keeps on the disk how far
/// each author may have given them, and a restart closes them all. Thread-safe; waits on nothing.
class DAGDA_EXPORT PutNumbers {
 public:
  /// The mark of an author that gives no more numbers and has none open: every put of it is closed.
  static constexpr uint64_t every = std::numeric_limits<uint64_t>::max();

  /// As a restart finds `author`: any number up to `given` may have been given, and none is open.
  void resume(const NodeId& author, uint64_t given) DANNAN_EXCLUDES(_mutex);
  /// The highest number `author` has given, or may have; 0 for none.
  uint64_t given(const NodeId& author) const DANNAN_EXCLUDES(_mutex);
  /// Opens `put`, whose number is above all its author gave; what lies between is closed.
  void open(const PutNumber& put) DANNAN_EXCLUDES(_mutex);
  /// Closes `put`; one that is not open is nothing.
  void close(const PutNumber& put) noexcept DANNAN_EXCLUDES(_mutex);
  /// `author` gives no more: once its last open number closes, every put of it is closed.
  void leave(const NodeId& author) DANNAN_EXCLUDES(_mutex);
  /// Drops what is known of `author`, one left, as soon as none of its numbers is open.
  void forget(const NodeId& author) DANNAN_EXCLUDES(_mutex);
  /// Per author that gave any, the highest number at or below which every one is closed; `besides` is
  /// taken as closed. An author whose first number is still open has no entry.
  HeadClock closed(const std::optional<PutNumber>& besides = {}) const DANNAN_EXCLUDES(_mutex);

 private:
  struct Author {
    uint64_t given = 0;
    bool left = false;
    bool forgotten = false;
    std::set<uint64_t> open;
  };
  mutable dannan::contract::Mutex _mutex;
  std::map<NodeId, Author> _authors DANNAN_GUARDED_BY(_mutex);
};

/// One number, open until this goes. Single owner; it may go on any thread, and after the replica that gave it.
class DAGDA_EXPORT OpenPut {
 public:
  /// Takes `put`, open in `numbers`.
  OpenPut(std::shared_ptr<PutNumbers> numbers, const PutNumber& put) : _numbers(std::move(numbers)), _put(put) {}
  /// Closes it.
  ~OpenPut() { _numbers->close(_put); }
  /// Not copied: share it.
  OpenPut(const OpenPut&) = delete;
  /// Not assigned.
  OpenPut& operator=(const OpenPut&) = delete;
  /// Its author and number.
  const PutNumber& put() const noexcept { return _put; }

 private:
  const std::shared_ptr<PutNumbers> _numbers;
  const PutNumber _put;
};

}  // namespace dagda::heads
