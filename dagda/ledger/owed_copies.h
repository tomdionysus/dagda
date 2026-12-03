//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <set>
#include <vector>

#include "dagda/domain/storage_key.h"
#include "dagda/ledger/sealed_journal.h"
#include "dagda/store/object_id.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/status/log.h"

namespace dagda::ledger {

/// The objects whose copies this node still owes: a DATA write that ended with a member of
/// its replication set holding no copy (dead, cut off, or failing its put) is recorded here
/// before the write answers, and stays until every member of the object's set holds it
/// (Ilmarinen's live cluster, the maintainer's decision, 2026-12-03). The record survives a
/// restart: it is a sealed journal under the node-local key, one frame per change, compacted
/// into a fresh file once its frames outnumber what it holds by far. Which nodes are owed is
/// not kept: they are the object's set when the debt is drained, so a set that changed since
/// is the one served.
///
/// Thread-safe. owe() and paid() wait on the state device when they change something;
/// owed(), contains() and size() wait on nothing.
class OwedCopies {
 public:
  /// The journal's associated data: what it is, and its version.
  static constexpr std::array<uint8_t, 8> aad{'o', 'w', 'e', 'd', 'c', 'p', 'y', '1'};

  /// Opens the record at `path`, replaying it; creates nothing until the first debt. Throws
  /// std::invalid_argument without a key, and std::runtime_error for a file that cannot be read
  /// or holds a frame this reader refuses.
  OwedCopies(std::filesystem::path path, std::shared_ptr<const domain::StorageKey> key, dannan::status::ScopedLogger logger);
  /// Not copyable.
  OwedCopies(const OwedCopies&) = delete;
  /// Not copyable.
  OwedCopies& operator=(const OwedCopies&) = delete;

  /// Records that `id` owes copies, durably before it returns. False when it already did,
  /// and nothing is written. Throws std::runtime_error when the write fails.
  bool owe(const store::ObjectId& id) DANNAN_EXCLUDES(_mutex);
  /// Its debt is paid, or it is gone: forgotten, durably. False when it owed nothing.
  /// Throws std::runtime_error when the write fails.
  bool paid(const store::ObjectId& id) DANNAN_EXCLUDES(_mutex);
  /// Every object that owes copies, in id order.
  std::vector<store::ObjectId> owed() const DANNAN_EXCLUDES(_mutex);
  /// Whether `id` owes copies.
  bool contains(const store::ObjectId& id) const DANNAN_EXCLUDES(_mutex);
  /// How many objects owe copies.
  size_t size() const DANNAN_EXCLUDES(_mutex);
  /// Frames in the journal now, for tests of its compaction.
  size_t frames() const DANNAN_EXCLUDES(_mutex);

 private:
  void append(uint8_t op, const store::ObjectId& id) DANNAN_REQUIRES(_mutex);
  void compact() DANNAN_REQUIRES(_mutex);

  const std::filesystem::path _path;
  const std::shared_ptr<const domain::StorageKey> _key;
  const dannan::status::ScopedLogger _logger;
  mutable dannan::contract::Mutex _mutex;
  std::unique_ptr<SealedJournal> _journal DANNAN_GUARDED_BY(_mutex);
  std::set<store::ObjectId> _owed DANNAN_GUARDED_BY(_mutex);
  size_t _frames DANNAN_GUARDED_BY(_mutex) = 0;
};

}  // namespace dagda::ledger
