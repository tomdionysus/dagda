//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/ledger/claim_debts.h"

#include <algorithm>
#include <string>
#include <system_error>
#include <utility>

#include "dannan/identity/durable_file.h"

namespace dagda::ledger {
namespace {

using contract::RetentionClass;
using dannan::contract::Lock;

constexpr uint8_t op_mark = 1;
constexpr uint8_t op_clear = 2;
constexpr uint8_t op_elsewhere = 3;
constexpr uint8_t op_begun = 4;
// The op, the member, whether it is walked, whether it is marked again, the cursor's stage and id.
constexpr size_t mark_bytes = 1 + 16 + 1 + 1 + 1 + 32;
constexpr size_t clear_bytes = 1 + 16;
// The op, the class, the id, the dot's origin and sequence.
constexpr size_t elsewhere_bytes = 1 + 1 + 32 + 16 + 8;
constexpr size_t begun_bytes = 1;
constexpr uint32_t max_frame = 128;
// Compacted once the frames pass twice what is held and this floor.
constexpr size_t compact_floor = 1024;

template <typename Id>
void put(std::span<uint8_t> out, size_t at, const Id& id) {
  std::copy(id.bytes.begin(), id.bytes.end(), out.begin() + static_cast<std::ptrdiff_t>(at));
}

template <typename Id>
Id get(std::span<const uint8_t> in, size_t at) {
  Id id{};
  const auto from = in.subspan(at, id.bytes.size());
  std::copy(from.begin(), from.end(), id.bytes.begin());
  return id;
}

std::array<uint8_t, elsewhere_bytes> encode(const ElsewhereClaim& claim) {
  std::array<uint8_t, elsewhere_bytes> out{};
  out[0] = op_elsewhere;
  out[1] = static_cast<uint8_t>(claim.object_class);
  put(out, 2, claim.id);
  put(out, 34, claim.dot.origin);
  for (size_t i = 0; i < 8; ++i) out[50 + i] = static_cast<uint8_t>(claim.dot.sequence >> (8 * i));
  return out;
}

ElsewhereClaim decode_elsewhere(std::span<const uint8_t> frame) {
  ElsewhereClaim claim;
  if (frame[1] != static_cast<uint8_t>(RetentionClass::data) && frame[1] != static_cast<uint8_t>(RetentionClass::control))
    throw SealedJournal::Refused("a claim-debt class " + std::to_string(frame[1]));
  claim.object_class = static_cast<RetentionClass>(frame[1]);
  claim.id = get<store::ObjectId>(frame, 2);
  claim.dot.origin = get<NodeId>(frame, 34);
  for (size_t i = 0; i < 8; ++i) claim.dot.sequence |= static_cast<uint64_t>(frame[50 + i]) << (8 * i);
  return claim;
}

std::array<uint8_t, mark_bytes> encode(const NodeId& member, bool walking, bool again, const WalkCursor& cursor) {
  std::array<uint8_t, mark_bytes> out{};
  out[0] = op_mark;
  put(out, 1, member);
  out[17] = walking ? 1 : 0;
  out[18] = again ? 1 : 0;
  out[19] = static_cast<uint8_t>(cursor.stage);
  put(out, 20, cursor.after);
  return out;
}

}  // namespace

ClaimDebts::ClaimDebts(std::filesystem::path path, std::shared_ptr<const domain::StorageKey> key, dannan::status::ScopedLogger logger,
                       dannan::storage::FileSystem& files, size_t elsewhere_max, JournalRead read)
    : _path(std::move(path)), _key(std::move(key)), _logger(std::move(logger)), _files(files), _elsewhere_max(elsewhere_max), _read(std::move(read)) {
  if (!_key) throw std::invalid_argument("the claim debts need the node-local key");
  Lock lock(_mutex);
  // A compaction that crashed before its rename left a file nobody reads.
  std::error_code ignored;
  std::filesystem::remove(_path.string() + ".next", ignored);
  _journal = std::make_unique<SealedJournal>(_path, _key, aad, max_frame, _logger, _files, _read);
  _frames = _journal->replay([this](std::span<const uint8_t> frame) DANNAN_REQUIRES(_mutex) { apply(frame); }, max_frame, "claim debts");
  // What was outstanding then is not known to have landed. A walk not marked again covers all there was.
  for (const auto& [member, mark] : _marks) {
    auto& attempts = _attempts[member];
    if (mark.walking) attempts.walked_for = 0;
    if (!mark.walking || mark.again) attempts.miss(0);
  }
  if (!_marks.empty()) _logger.info("claim debts: " + std::to_string(_marks.size()) + " members may lack claims made here");
}

void ClaimDebts::apply(std::span<const uint8_t> frame) {
  if (frame.empty()) throw SealedJournal::Refused("an empty claim-debt frame");
  const uint8_t op = frame[0];
  const size_t expected = op == op_mark ? mark_bytes : op == op_clear ? clear_bytes : op == op_elsewhere ? elsewhere_bytes : op == op_begun ? begun_bytes : 0;
  if (expected == 0) throw SealedJournal::Refused("a claim-debt operation " + std::to_string(op));
  if (frame.size() != expected) throw SealedJournal::Refused("a claim-debt frame of " + std::to_string(frame.size()) + " bytes");
  if (op == op_begun) {
    _begun = true;
    return;
  }
  if (op == op_elsewhere) {
    _elsewhere.emplace(decode_elsewhere(frame), 0);
    return;
  }
  const auto member = get<NodeId>(frame, 1);
  if (op == op_clear) {
    forget(member);
    return;
  }
  const uint8_t stage = frame[19];
  if (frame[17] > 1 || frame[18] > 1 || stage < static_cast<uint8_t>(WalkCursor::Stage::data) || stage > static_cast<uint8_t>(WalkCursor::Stage::elsewhere))
    throw SealedJournal::Refused("a claim-debt mark that is none");
  _marks[member] = Mark{frame[17] == 1, frame[18] == 1, WalkCursor{static_cast<WalkCursor::Stage>(stage), get<store::ObjectId>(frame, 20)}};
}

// The claims kept by object go with the last mark, on a replay as when it was cleared.
void ClaimDebts::forget(const NodeId& member) {
  _marks.erase(member);
  _attempts.erase(member);
  if (_marks.empty()) _elsewhere.clear();
}

void ClaimDebts::write(const NodeId& member, const Mark& mark) {
  _journal->append(encode(member, mark.walking, mark.again, mark.cursor));
  ++_frames;
  _marks[member] = mark;
  compact_if_due();
}

void ClaimDebts::clear(const NodeId& member) {
  std::array<uint8_t, clear_bytes> frame{};
  frame[0] = op_clear;
  put(frame, 1, member);
  _journal->append(frame);
  ++_frames;
  forget(member);
  compact_if_due();
}

bool ClaimDebts::begin(const std::vector<NodeId>& members) {
  Lock lock(_mutex);
  if (_begun) return false;
  std::set<NodeId> fresh;
  for (const auto& member : members)
    if (!_marks.contains(member)) fresh.insert(member);
  // Begun last: torn before it, the next open marks them all again.
  for (const auto& member : fresh) (void)_journal->append_unsynced(encode(member, false, false, {}));
  (void)_journal->append_unsynced(std::array<uint8_t, begun_bytes>{op_begun});
  _journal->sync();
  _frames += fresh.size() + 1;
  _begun = true;
  for (const auto& member : fresh) _marks[member] = Mark{};
  // Walked whatever its attempts come to; a walk already begun covers all there was.
  for (const auto& member : members)
    if (!_marks[member].walking) _attempts[member].miss(0);
  return true;
}

ClaimDebts::Ticket ClaimDebts::owe(const std::vector<NodeId>& members, const std::vector<ElsewhereClaim>& elsewhere) {
  Lock lock(_mutex);
  if (members.empty()) return 0;
  std::map<NodeId, Mark> marks;
  for (const auto& member : members) {
    const auto found = _marks.find(member);
    if (found == _marks.end()) {
      marks.emplace(member, Mark{});
    } else if (found->second.walking && !found->second.again) {
      auto mark = found->second;
      mark.again = true;
      marks.emplace(member, mark);
    }
  }
  std::set<ElsewhereClaim> fresh;
  for (const auto& claim : elsewhere)
    if (!_elsewhere.contains(claim)) fresh.insert(claim);
  if (_elsewhere.size() + fresh.size() > _elsewhere_max && !fresh.empty())
    throw ClaimDebtsFull("the claims owed on objects not held here are at their bound of " + std::to_string(_elsewhere_max) + ": " +
                         std::to_string(_elsewhere.size()) + " kept, until every member marked behind is back or retired");
  if (!marks.empty() || !fresh.empty()) {
    // The marks first: a claim with none would be dropped with the next mark cleared.
    for (const auto& [member, mark] : marks) (void)_journal->append_unsynced(encode(member, mark.walking, mark.again, mark.cursor));
    for (const auto& claim : fresh) (void)_journal->append_unsynced(encode(claim));
    _journal->sync();
    _frames += marks.size() + fresh.size();
    for (const auto& [member, mark] : marks) _marks[member] = mark;
  }
  const auto ticket = ++_last_ticket;
  for (const auto& claim : elsewhere) _elsewhere[claim] = ticket;
  for (const auto& member : members) _attempts[member].outstanding.insert(ticket);
  compact_if_due();
  return ticket;
}

void ClaimDebts::landed(const NodeId& member, Ticket ticket) {
  Lock lock(_mutex);
  if (const auto found = _attempts.find(member); found != _attempts.end()) found->second.outstanding.erase(ticket);
}

void ClaimDebts::failed(const NodeId& member, Ticket ticket) {
  Lock lock(_mutex);
  if (const auto found = _attempts.find(member); found != _attempts.end() && found->second.outstanding.erase(ticket) != 0) found->second.miss(ticket);
}

void ClaimDebts::failed(Ticket ticket) {
  Lock lock(_mutex);
  for (auto& [member, attempts] : _attempts)
    if (attempts.outstanding.erase(ticket) != 0) attempts.miss(ticket);
}

std::optional<WalkCursor> ClaimDebts::next(const NodeId& member) {
  Lock lock(_mutex);
  const auto found = _marks.find(member);
  if (found == _marks.end()) return std::nullopt;
  if (found->second.walking) return found->second.cursor;
  auto& attempts = _attempts[member];
  if (!attempts.missed) {
    if (attempts.outstanding.empty()) clear(member);
    return std::nullopt;
  }
  // Every commit marked so far has its claims in this node's ledger, so the walk covers them all.
  const auto first = attempts.first_lacking();
  write(member, Mark{true, false, {}});
  attempts = Attempts{{}, {}, first};
  return WalkCursor{};
}

void ClaimDebts::advanced(const NodeId& member, const WalkCursor& cursor) {
  Lock lock(_mutex);
  const auto found = _marks.find(member);
  if (found == _marks.end() || !found->second.walking || found->second.cursor == cursor) return;
  auto mark = found->second;
  mark.cursor = cursor;
  write(member, mark);
}

void ClaimDebts::finished(const NodeId& member) {
  Lock lock(_mutex);
  const auto found = _marks.find(member);
  if (found == _marks.end() || !found->second.walking) return;
  auto& attempts = _attempts[member];
  if (!attempts.missed && attempts.outstanding.empty()) return clear(member);
  write(member, Mark{});
  attempts.walked_for.reset();
}

bool ClaimDebts::retired(const NodeId& member) {
  Lock lock(_mutex);
  if (!_marks.contains(member)) return false;
  clear(member);
  return true;
}

std::optional<ClaimDebts::Ticket> ClaimDebts::Attempts::first_lacking() const {
  auto first = missed;
  if (walked_for) first = std::min(first.value_or(*walked_for), *walked_for);
  if (!outstanding.empty()) first = std::min(first.value_or(*outstanding.begin()), *outstanding.begin());
  return first;
}

size_t ClaimDebts::drop_covered(const std::set<NodeId>& apart) {
  Lock lock(_mutex);
  std::optional<Ticket> first;
  for (const auto& [member, attempts] : _attempts) {
    if (apart.contains(member)) continue;
    if (const auto lacking = attempts.first_lacking()) first = std::min(first.value_or(*lacking), *lacking);
  }
  const auto went = std::erase_if(_elsewhere, [&](const auto& kept) { return !first || kept.second < *first; });
  if (went != 0) compact_if_due();
  return went;
}

std::vector<NodeId> ClaimDebts::behind() const {
  Lock lock(_mutex);
  std::vector<NodeId> out;
  out.reserve(_marks.size());
  for (const auto& [member, mark] : _marks) out.push_back(member);
  return out;
}

std::vector<NodeId> ClaimDebts::lacking() const {
  Lock lock(_mutex);
  std::vector<NodeId> out;
  for (const auto& [member, mark] : _marks)
    if (const auto found = _attempts.find(member); mark.walking || (found != _attempts.end() && found->second.missed)) out.push_back(member);
  return out;
}

std::vector<ElsewhereClaim> ClaimDebts::elsewhere() const {
  Lock lock(_mutex);
  std::vector<ElsewhereClaim> out;
  out.reserve(_elsewhere.size());
  for (const auto& [claim, ticket] : _elsewhere) out.push_back(claim);
  return out;
}

size_t ClaimDebts::elsewhere_size() const {
  Lock lock(_mutex);
  return _elsewhere.size();
}

size_t ClaimDebts::frames() const {
  Lock lock(_mutex);
  return _frames;
}

void ClaimDebts::compact_if_due() {
  if (_frames > compact_floor && _frames > 2 * held()) compact();
}

// What is held, written to a fresh file and renamed over the journal: a crash leaves the old
// record or the new, never a mixture. A failure keeps the old journal, which is still right.
void ClaimDebts::compact() {
  const std::filesystem::path next = _path.string() + ".next";
  try {
    if (held() == 0) {
      // A journal makes its file at its first frame, so there would be none to rename.
      _journal->reset();
      _frames = 0;
      return;
    }
    {
      std::error_code ignored;
      std::filesystem::remove(next, ignored);
      SealedJournal fresh(next, _key, aad, max_frame, _logger, _files);
      for (const auto& [member, mark] : _marks) (void)fresh.append_unsynced(encode(member, mark.walking, mark.again, mark.cursor));
      for (const auto& [claim, ticket] : _elsewhere) (void)fresh.append_unsynced(encode(claim));
      if (_begun) (void)fresh.append_unsynced(std::array<uint8_t, begun_bytes>{op_begun});
      fresh.sync();
    }
    _journal.reset();
    std::filesystem::rename(next, _path);
    dannan::identity::durable_sync_directory(_path.parent_path(), _files);
  } catch (const std::exception& error) {
    _logger.warn("claim debts: compaction failed, the journal kept: " + std::string(error.what()));
  }
  // Replayed, so its appends follow the frames it holds.
  _journal = std::make_unique<SealedJournal>(_path, _key, aad, max_frame, _logger, _files, _read);
  _frames = _journal->replay([](std::span<const uint8_t>) {}, max_frame, "claim debts");
}

}  // namespace dagda::ledger
