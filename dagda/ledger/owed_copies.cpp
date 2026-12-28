//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/ledger/owed_copies.h"

#include <algorithm>
#include <limits>
#include <set>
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
constexpr uint8_t op_owe_control = 3;
constexpr uint8_t op_paid_control = 4;
constexpr uint32_t frame_bytes = 1 + 32;
// A debt under a put's claim, DATA or an offer's: the op, the id, the class, the space, the author, the number.
constexpr uint8_t op_owe_claimed = 5;
constexpr uint8_t op_paid_claimed = 6;
constexpr size_t claimed_bytes = 1 + 32 + 1 + 32 + 16 + 8;
// A CONTROL debt's key: the op, the id, the kind, the dot's origin and sequence. An owed one
// follows it with the sought count, the writer's length and the writer.
constexpr size_t control_key_bytes = 1 + 32 + 1 + 16 + 8;
constexpr size_t control_owe_bytes = control_key_bytes + 4 + 4;
// The bound given the journal, on a frame as written and as read back: the longest CONTROL
// debt, with room over it.
constexpr uint32_t max_frame = 9216;
static_assert(control_owe_bytes + OwedCopies::max_writer <= max_frame);

void put_le(std::span<uint8_t> out, size_t at, uint64_t value, size_t bytes) {
  for (size_t i = 0; i < bytes; ++i) out[at + i] = static_cast<uint8_t>(value >> (8 * i));
}

uint64_t get_le(std::span<const uint8_t> in, size_t at, size_t bytes) {
  uint64_t value = 0;
  for (size_t i = 0; i < bytes; ++i) value |= static_cast<uint64_t>(in[at + i]) << (8 * i);
  return value;
}

bool whole(const contract::PutClaim& claim) { return claim.space != contract::SpaceId{} && claim.author != contract::NodeId{} && claim.number != 0; }

std::vector<uint8_t> claimed_frame(bool owe, const store::ObjectId& id, contract::RetentionClass object_class, const contract::PutClaim& claim) {
  std::vector<uint8_t> out(claimed_bytes);
  out[0] = owe ? op_owe_claimed : op_paid_claimed;
  std::copy(id.bytes.begin(), id.bytes.end(), out.begin() + 1);
  out[33] = static_cast<uint8_t>(object_class);
  std::copy(claim.space.bytes.begin(), claim.space.bytes.end(), out.begin() + 34);
  std::copy(claim.author.bytes.begin(), claim.author.bytes.end(), out.begin() + 66);
  put_le(out, 82, claim.number, 8);
  return out;
}

std::vector<uint8_t> data_frame(bool owe, const DataDebt& debt) {
  if (debt.claim) return claimed_frame(owe, debt.id, contract::RetentionClass::data, *debt.claim);
  std::vector<uint8_t> out(frame_bytes);
  out[0] = owe ? op_owe : op_paid;
  std::copy(debt.id.bytes.begin(), debt.id.bytes.end(), out.begin() + 1);
  return out;
}

std::vector<uint8_t> control_frame(uint8_t op, const ControlDebt& debt) {
  if (debt.put) return claimed_frame(op == op_owe_control, debt.id, contract::RetentionClass::control, *debt.put);
  // Sized once and written in place.
  std::vector<uint8_t> out(op == op_owe_control ? control_owe_bytes + debt.writer.size() : control_key_bytes);
  out[0] = op;
  std::copy(debt.id.bytes.begin(), debt.id.bytes.end(), out.begin() + 1);
  out[33] = static_cast<uint8_t>(debt.kind);
  std::copy(debt.dot.origin.bytes.begin(), debt.dot.origin.bytes.end(), out.begin() + 34);
  put_le(out, 50, debt.dot.sequence, 8);
  if (op == op_owe_control) {
    put_le(out, control_key_bytes, debt.sought, 4);
    put_le(out, control_key_bytes + 4, debt.writer.size(), 4);
    std::copy(debt.writer.begin(), debt.writer.end(), out.begin() + static_cast<std::ptrdiff_t>(control_owe_bytes));
  }
  return out;
}

ControlDebt parse_control(std::span<const uint8_t> frame) {
  if (frame.size() < control_key_bytes) throw SealedJournal::Refused("a CONTROL owed-copies frame of " + std::to_string(frame.size()) + " bytes");
  ControlDebt debt;
  std::copy(frame.begin() + 1, frame.begin() + 33, debt.id.bytes.begin());
  const uint8_t kind = frame[33];
  if (kind != static_cast<uint8_t>(ControlDebt::Kind::offer) && kind != static_cast<uint8_t>(ControlDebt::Kind::claim))
    throw SealedJournal::Refused("a CONTROL owed-copies kind " + std::to_string(kind));
  debt.kind = static_cast<ControlDebt::Kind>(kind);
  std::copy(frame.begin() + 34, frame.begin() + 50, debt.dot.origin.bytes.begin());
  debt.dot.sequence = get_le(frame, 50, 8);
  if (frame[0] == op_paid_control) {
    if (frame.size() != control_key_bytes) throw SealedJournal::Refused("a paid CONTROL owed-copies frame of " + std::to_string(frame.size()) + " bytes");
    return debt;
  }
  if (frame.size() < control_owe_bytes) throw SealedJournal::Refused("a CONTROL owed-copies frame of " + std::to_string(frame.size()) + " bytes");
  debt.sought = static_cast<uint32_t>(get_le(frame, control_key_bytes, 4));
  const auto writer = get_le(frame, control_key_bytes + 4, 4);
  if (writer > OwedCopies::max_writer || frame.size() != control_owe_bytes + writer)
    throw SealedJournal::Refused("a CONTROL owed-copies writer of " + std::to_string(writer) + " bytes in a frame of " + std::to_string(frame.size()));
  debt.writer.assign(frame.begin() + control_owe_bytes, frame.end());
  return debt;
}
// Compacted once the frames pass twice what is held and this floor: a debt costs two frames
// at most between compactions, and a small record is never rewritten.
constexpr size_t compact_floor = 1024;

}  // namespace

OwedCopies::OwedCopies(std::filesystem::path path, std::shared_ptr<const domain::StorageKey> key, dannan::status::ScopedLogger logger,
                       dannan::storage::FileSystem& files, JournalRead read)
    : _path(std::move(path)), _key(std::move(key)), _logger(std::move(logger)), _files(files), _read(std::move(read)) {
  if (!_key) throw std::invalid_argument("the owed-copies record needs the node-local key");
  Lock lock(_mutex);
  // A compaction that crashed before its rename left a file nobody reads.
  std::error_code ignored;
  std::filesystem::remove(_path.string() + ".next", ignored);
  _journal = std::make_unique<SealedJournal>(_path, _key, aad, max_frame, _logger, _files, _read);
  _frames = _journal->replay([this](std::span<const uint8_t> frame) DANNAN_REQUIRES(_mutex) { apply(frame); }, max_frame, "owed copies");
  if (!_owed.empty()) _logger.info("owed copies: " + std::to_string(_owed.size()) + " objects still owe copies");
  if (!_control.empty()) _logger.info("owed copies: " + std::to_string(_control.size()) + " CONTROL debts still owed");
  // Whatever its length: it has just been read whole.
  if (_control_frames && _control.empty()) compact();
}

void OwedCopies::apply(std::span<const uint8_t> frame) {
  if (frame.empty()) throw SealedJournal::Refused("an empty owed-copies frame");
  const uint8_t op = frame[0];
  if (op == op_owe || op == op_paid) {
    if (frame.size() != frame_bytes) throw SealedJournal::Refused("an owed-copies frame of " + std::to_string(frame.size()) + " bytes");
    store::ObjectId id;
    std::copy(frame.begin() + 1, frame.end(), id.bytes.begin());
    if (op == op_owe)
      add({id, std::nullopt});
    else
      remove({id, std::nullopt});
    return;
  }
  if (op == op_owe_claimed || op == op_paid_claimed) {
    if (frame.size() != claimed_bytes) throw SealedJournal::Refused("a claimed owed-copies frame of " + std::to_string(frame.size()) + " bytes");
    store::ObjectId id;
    std::copy(frame.begin() + 1, frame.begin() + 33, id.bytes.begin());
    contract::PutClaim claim;
    std::copy(frame.begin() + 34, frame.begin() + 66, claim.space.bytes.begin());
    std::copy(frame.begin() + 66, frame.begin() + 82, claim.author.bytes.begin());
    claim.number = get_le(frame, 82, 8);
    if (!whole(claim)) throw SealedJournal::Refused("a claimed owed-copies frame whose claim is not whole");
    if (frame[33] == static_cast<uint8_t>(contract::RetentionClass::data)) {
      if (op == op_owe_claimed)
        add({id, claim});
      else
        remove({id, claim});
      return;
    }
    if (frame[33] != static_cast<uint8_t>(contract::RetentionClass::control))
      throw SealedJournal::Refused("a claimed owed-copies class " + std::to_string(frame[33]));
    ControlDebt debt;
    debt.id = id;
    debt.put = claim;
    _control_frames = true;
    if (op == op_owe_claimed)
      _control.insert_or_assign(key_of(debt), HeldControl{std::move(debt), _mark});
    else
      _control.erase(key_of(debt));
    return;
  }
  if (op != op_owe_control && op != op_paid_control) throw SealedJournal::Refused("an owed-copies operation " + std::to_string(op));
  auto debt = parse_control(frame);
  _control_frames = true;
  if (op == op_owe_control)
    _control.insert_or_assign(key_of(debt), HeldControl{std::move(debt), _mark});
  else
    _control.erase(key_of(debt));
}

size_t OwedCopies::owe_control(const std::vector<ControlDebt>& debts) {
  for (const auto& debt : debts) {
    if (debt.writer.size() > max_writer) throw std::invalid_argument("a CONTROL debt's writer of " + std::to_string(debt.writer.size()) + " bytes");
    if (debt.put && (debt.kind != ControlDebt::Kind::offer || !whole(*debt.put)))
      throw std::invalid_argument("a CONTROL debt's put is an offer's, and names its space, author and number");
  }
  Lock lock(_mutex);
  std::vector<const ControlDebt*> fresh;
  std::set<ControlKey> seen;
  ++_mark;
  for (const auto& debt : debts) {
    const auto held = _control.find(key_of(debt));
    if (held != _control.end())
      held->second.recorded = _mark;
    else if (seen.insert(key_of(debt)).second)
      fresh.push_back(&debt);
  }
  if (fresh.empty()) return 0;
  for (const auto* debt : fresh) (void)_journal->append_unsynced(control_frame(op_owe_control, *debt));
  _journal->sync();
  _control_frames = true;
  _frames += fresh.size();
  for (const auto* debt : fresh) _control.insert_or_assign(key_of(*debt), HeldControl{*debt, _mark});
  return fresh.size();
}

bool OwedCopies::paid_control(const ControlDebt& debt) { return paid_control(debt, std::numeric_limits<uint64_t>::max()); }

bool OwedCopies::paid_control(const ControlDebt& debt, uint64_t since) {
  Lock lock(_mutex);
  const auto found = _control.find(key_of(debt));
  if (found == _control.end() || found->second.recorded > since) return false;
  _journal->append(control_frame(op_paid_control, debt));
  ++_frames;
  _control.erase(found);
  compact_if_due();
  return true;
}

size_t OwedCopies::forget_control(const std::vector<store::ObjectId>& ids, const std::function<bool(const store::ObjectId&)>& gone) {
  Lock lock(_mutex);
  std::set<ControlKey> voided;
  for (const auto& id : ids) {
    auto found = _control.lower_bound(ControlKey{id, ControlDebt::Kind::offer, contract::RetentionDot{}, std::nullopt});
    if (found == _control.end() || std::get<0>(found->first) != id || !gone(id)) continue;
    for (; found != _control.end() && std::get<0>(found->first) == id; ++found) voided.insert(found->first);
  }
  if (voided.empty()) return 0;
  for (const auto& key : voided) (void)_journal->append_unsynced(control_frame(op_paid_control, _control.at(key).debt));
  _journal->sync();
  _frames += voided.size();
  for (const auto& key : voided) _control.erase(key);
  compact_if_due();
  return voided.size();
}

std::vector<ControlDebt> OwedCopies::owed_control() const {
  Lock lock(_mutex);
  std::vector<ControlDebt> out;
  out.reserve(_control.size());
  for (const auto& [key, held] : _control) out.push_back(held.debt);
  return out;
}

bool OwedCopies::control_contains(const store::ObjectId& id) const {
  Lock lock(_mutex);
  const auto found = _control.lower_bound(ControlKey{id, ControlDebt::Kind::offer, contract::RetentionDot{}, std::nullopt});
  return found != _control.end() && std::get<0>(found->first) == id;
}

size_t OwedCopies::control_size() const {
  Lock lock(_mutex);
  return _control.size();
}

void OwedCopies::add(const DataDebt& debt) {
  if (_owed[debt.id].insert_or_assign(debt.claim, _mark).second) ++_data_debts;
}

void OwedCopies::remove(const DataDebt& debt) {
  const auto found = _owed.find(debt.id);
  if (found == _owed.end()) return;
  _data_debts -= found->second.erase(debt.claim);
  if (found->second.empty()) _owed.erase(found);
}

bool OwedCopies::holds(const DataDebt& debt) const {
  const auto found = _owed.find(debt.id);
  return found != _owed.end() && found->second.contains(debt.claim);
}

bool OwedCopies::owe(const store::ObjectId& id, const std::optional<contract::PutClaim>& claim) {
  if (claim && !whole(*claim)) throw std::invalid_argument("a claimed debt names its space, author and number");
  const DataDebt debt{id, claim};
  Lock lock(_mutex);
  ++_mark;
  const bool fresh = !holds(debt);
  if (fresh) append(data_frame(true, debt));
  add(debt);
  return fresh;
}

uint64_t OwedCopies::mark() const {
  Lock lock(_mutex);
  return _mark;
}

bool OwedCopies::paid(const store::ObjectId& id, const std::optional<contract::PutClaim>& claim) {
  return paid(id, claim, std::numeric_limits<uint64_t>::max());
}

bool OwedCopies::paid(const store::ObjectId& id, const std::optional<contract::PutClaim>& claim, uint64_t since) {
  const DataDebt debt{id, claim};
  Lock lock(_mutex);
  if (!holds(debt) || _owed.at(id).at(claim) > since) return false;
  append(data_frame(false, debt));
  remove(debt);
  compact_if_due();
  return true;
}

std::vector<DataDebt> OwedCopies::debts() const {
  Lock lock(_mutex);
  std::vector<DataDebt> out;
  out.reserve(_data_debts);
  for (const auto& [id, claims] : _owed)
    for (const auto& [claim, recorded] : claims) out.push_back({id, claim});
  return out;
}

std::vector<store::ObjectId> OwedCopies::owed() const {
  Lock lock(_mutex);
  std::vector<store::ObjectId> out;
  out.reserve(_owed.size());
  for (const auto& [id, claims] : _owed) out.push_back(id);
  return out;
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

void OwedCopies::append(std::span<const uint8_t> frame) {
  _journal->append(frame);
  ++_frames;
}

// A version before CONTROL debts refuses a journal with a frame of one, paid or not, so they go
// with the last debt. Not while the DATA debts are many, or each such payment would rewrite them
// all: then a later payment does it, or the next open.
void OwedCopies::compact_if_due() {
  const bool outgrown = _frames > compact_floor && _frames > 2 * held();
  const bool only_paid_control = _control_frames && _control.empty() && held() <= compact_floor;
  if (outgrown || only_paid_control) compact();
}

// What is held, written to a fresh file and renamed over the journal: a crash leaves the old
// record or the new, never a mixture. A failure keeps the old journal, which is still right.
void OwedCopies::compact() {
  const std::filesystem::path next = _path.string() + ".next";
  try {
    if (held() == 0) {
      // A journal makes its file at its first frame, so there would be none to rename.
      _journal->reset();
      _frames = 0;
      _control_frames = false;
      return;
    }
    {
      std::error_code ignored;
      std::filesystem::remove(next, ignored);
      SealedJournal fresh(next, _key, aad, max_frame, _logger, _files);
      for (const auto& [id, claims] : _owed)
        for (const auto& [claim, recorded] : claims) (void)fresh.append_unsynced(data_frame(true, {id, claim}));
      for (const auto& [key, held] : _control) (void)fresh.append_unsynced(control_frame(op_owe_control, held.debt));
      fresh.sync();
    }
    _journal.reset();
    std::filesystem::rename(next, _path);
    dannan::identity::durable_sync_directory(_path.parent_path(), _files);
    _frames = held();
    _control_frames = !_control.empty();
  } catch (const std::exception& error) {
    _logger.warn("owed copies: compaction failed, the journal kept: " + std::string(error.what()));
  }
  // Replayed, so its appends follow the frames it holds.
  _journal = std::make_unique<SealedJournal>(_path, _key, aad, max_frame, _logger, _files, _read);
  _frames = _journal->replay([](std::span<const uint8_t>) {}, max_frame, "owed copies");
}

}  // namespace dagda::ledger
