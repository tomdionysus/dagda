//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/ledger/owed_copies.h"

#include <algorithm>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#include "dannan/identity/durable_file.h"

namespace dagda::ledger {
namespace {

using dannan::contract::Lock;

constexpr uint8_t op_owe = 1;
constexpr uint8_t op_paid = 2;
constexpr uint32_t frame_bytes = 1 + 32;
// The bound given the journal, on a frame as written and as read back: room over the one size.
constexpr uint32_t max_frame = 256;
// Compacted once the frames pass twice what is held and this floor: a debt costs two frames
// at most between compactions, and a small record is never rewritten.
constexpr size_t compact_floor = 1024;

}  // namespace

OwedCopies::OwedCopies(std::filesystem::path path, std::shared_ptr<const domain::StorageKey> key, dannan::status::ScopedLogger logger)
    : _path(std::move(path)), _key(std::move(key)), _logger(std::move(logger)) {
  if (!_key) throw std::invalid_argument("the owed-copies record needs the node-local key");
  Lock lock(_mutex);
  // A compaction that crashed before its rename left a file nobody reads.
  std::error_code ignored;
  std::filesystem::remove(_path.string() + ".next", ignored);
  _journal = std::make_unique<SealedJournal>(_path, _key, aad, max_frame, _logger);
  _frames = _journal->replay(
      [this](std::span<const uint8_t> frame) DANNAN_REQUIRES(_mutex) {
        if (frame.size() != frame_bytes) throw SealedJournal::Refused("an owed-copies frame of " + std::to_string(frame.size()) + " bytes");
        store::ObjectId id;
        std::copy(frame.begin() + 1, frame.end(), id.bytes.begin());
        if (frame[0] == op_owe)
          _owed.insert(id);
        else if (frame[0] == op_paid)
          _owed.erase(id);
        else
          throw SealedJournal::Refused("an owed-copies operation " + std::to_string(frame[0]));
      },
      max_frame, "owed copies");
  if (!_owed.empty()) _logger.info("owed copies: " + std::to_string(_owed.size()) + " objects still owe copies");
}

bool OwedCopies::owe(const store::ObjectId& id) {
  Lock lock(_mutex);
  if (_owed.contains(id)) return false;
  append(op_owe, id);
  _owed.insert(id);
  return true;
}

bool OwedCopies::paid(const store::ObjectId& id) {
  Lock lock(_mutex);
  if (!_owed.contains(id)) return false;
  append(op_paid, id);
  _owed.erase(id);
  if (_frames > compact_floor && _frames > 2 * _owed.size()) compact();
  return true;
}

std::vector<store::ObjectId> OwedCopies::owed() const {
  Lock lock(_mutex);
  return {_owed.begin(), _owed.end()};
}

bool OwedCopies::contains(const store::ObjectId& id) const {
  Lock lock(_mutex);
  return _owed.contains(id);
}

size_t OwedCopies::size() const {
  Lock lock(_mutex);
  return _owed.size();
}

size_t OwedCopies::frames() const {
  Lock lock(_mutex);
  return _frames;
}

void OwedCopies::append(uint8_t op, const store::ObjectId& id) {
  std::array<uint8_t, frame_bytes> frame{};
  frame[0] = op;
  std::copy(id.bytes.begin(), id.bytes.end(), frame.begin() + 1);
  _journal->append(frame);
  ++_frames;
}

// What is held, written to a fresh file and renamed over the journal: a crash leaves the old
// record or the new, never a mixture. A failure keeps the old journal, which is still right.
void OwedCopies::compact() {
  const std::filesystem::path next = _path.string() + ".next";
  try {
    {
      std::error_code ignored;
      std::filesystem::remove(next, ignored);
      SealedJournal fresh(next, _key, aad, max_frame, _logger);
      for (const auto& id : _owed) {
        std::array<uint8_t, frame_bytes> frame{};
        frame[0] = op_owe;
        std::copy(id.bytes.begin(), id.bytes.end(), frame.begin() + 1);
        (void)fresh.append_unsynced(frame);
      }
      fresh.sync();
    }
    _journal.reset();
    std::filesystem::rename(next, _path);
    dannan::identity::durable_sync_directory(_path.parent_path());
    _frames = _owed.size();
  } catch (const std::exception& error) {
    _logger.warn("owed copies: compaction failed, the journal kept: " + std::string(error.what()));
  }
  // Replayed, so its appends follow the frames it holds.
  _journal = std::make_unique<SealedJournal>(_path, _key, aad, max_frame, _logger);
  _frames = _journal->replay([](std::span<const uint8_t>) {}, max_frame, "owed copies");
}

}  // namespace dagda::ledger
