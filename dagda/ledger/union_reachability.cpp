//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/ledger/union_reachability.h"

#include <algorithm>
#include <array>
#include <limits>
#include <string_view>

#include "dannan/identity/crypto.h"

namespace dagda::ledger {
namespace {

using dannan::identity::Sha256Hasher;

// The release heads kept for release(): the collector asks for the one it was last answered.
constexpr size_t releases_kept = 8;

void hash_u64(Sha256Hasher& hash, uint64_t value) {
  std::array<uint8_t, 8> encoded{};
  for (int shift = 56, i = 0; shift >= 0; shift -= 8, ++i) encoded[static_cast<size_t>(i)] = static_cast<uint8_t>(value >> shift);
  hash.update(encoded);
}

void hash_text(Sha256Hasher& hash, std::string_view text) { hash.update(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size())); }

// A digest as a generation: never zero (no generation) nor UINT64_MAX (behind).
uint64_t as_generation(const contract::Hash256& digest) {
  uint64_t out = 0;
  for (size_t i = 0; i < 8; ++i) out = (out << 8) | digest.bytes[i];
  if (out == 0) return 1;
  if (out == std::numeric_limits<uint64_t>::max()) return out - 1;
  return out;
}

uint64_t both_generations(uint64_t owner, uint64_t spaces) {
  Sha256Hasher hash;
  hash_text(hash, "dagda.union-reachability.generation");
  hash_u64(hash, owner);
  hash_u64(hash, spaces);
  return as_generation(hash.finish());
}

// Each author at the lowest clock either side gives it.
void lower_into(contract::RetentionClock& out, const contract::RetentionClock& clock) {
  for (const auto& [author, sequence] : clock) {
    const auto [at, inserted] = out.try_emplace(author, sequence);
    if (!inserted) at->second = std::min(at->second, sequence);
  }
}

}  // namespace

UnionReachability::UnionReachability(contract::ReachabilityProvider& spaces) : _spaces(spaces) {}

void UnionReachability::set_owner(contract::ReachabilityProvider* owner) noexcept {
  _owner = owner;
  _releases.clear();
  _last_stamp.reset();
}

contract::ReachabilityProvider* UnionReachability::sole() {
  if (!_owner) return &_spaces;
  if (_spaces.generation() == 0) return _owner;
  return nullptr;
}

uint64_t UnionReachability::generation() {
  if (auto* one = sole()) return one->generation();
  return both_generations(_owner->generation(), _spaces.generation());
}

uint64_t UnionReachability::known_generation() {
  if (auto* one = sole()) return one->known_generation();
  constexpr auto behind = std::numeric_limits<uint64_t>::max();
  const auto owner = _owner->generation();
  const auto spaces = _spaces.generation();
  if (_owner->known_generation() > owner || _spaces.known_generation() > spaces) return behind;
  if (!_last_stamp || both_generations(owner, spaces) != *_last_stamp) return behind;
  return *_last_stamp;
}

contract::Reachability UnionReachability::inventory(const std::function<void()>& pause) {
  if (auto* one = sole()) return one->inventory(pause);
  auto out = _owner->inventory(pause);
  auto spaces = _spaces.inventory(pause);
  out.data.insert(out.data.end(), spaces.data.begin(), spaces.data.end());
  out.control.insert(out.control.end(), spaces.control.begin(), spaces.control.end());
  out.complete = out.complete && spaces.complete;
  out.entries += spaces.entries;
  out.extents += spaces.extents;
  out.generation = both_generations(out.generation, spaces.generation);
  _last_stamp = out.generation;
  return out;
}

std::optional<contract::Hash256> UnionReachability::release_head() {
  if (auto* one = sole()) return one->release_head();
  const auto owner = _owner->release_head();
  const auto spaces = _spaces.release_head();
  if (!owner || !spaces) return std::nullopt;
  Sha256Hasher hash;
  hash_text(hash, "dagda.union-reachability.release");
  hash.update(owner->bytes);
  hash.update(spaces->bytes);
  const contract::Hash256 digest = hash.finish();
  const auto found = std::find_if(_releases.begin(), _releases.end(), [&](const auto& kept) { return kept.first == digest; });
  if (found == _releases.end()) {
    _releases.emplace_back(digest, std::make_pair(*owner, *spaces));
    if (_releases.size() > releases_kept) _releases.erase(_releases.begin());
  }
  return digest;
}

contract::Reachability UnionReachability::release(const contract::Hash256& head) {
  const auto found = std::find_if(_releases.begin(), _releases.end(), [&](const auto& kept) { return kept.first == head; });
  if (found == _releases.end() || !_owner) return _owner ? _owner->release(head) : _spaces.release(head);
  const auto [owner_head, spaces_head] = found->second;
  auto out = _owner->release(owner_head);
  auto spaces = _spaces.release(spaces_head);
  out.data.insert(out.data.end(), spaces.data.begin(), spaces.data.end());
  out.control.insert(out.control.end(), spaces.control.begin(), spaces.control.end());
  out.complete = out.complete && spaces.complete;
  // An author the owner answers for too speaks for no one space.
  for (auto& [id, covered] : spaces.spaces) {
    std::erase_if(covered.own, [&](const auto& author) { return out.clock.contains(author); });
    out.spaces.insert_or_assign(id, std::move(covered));
  }
  lower_into(out.clock, spaces.clock);
  out.head = head;
  return out;
}

std::optional<contract::ControlEpoch> UnionReachability::control_epoch() { return _owner ? _owner->control_epoch() : _spaces.control_epoch(); }

bool UnionReachability::within_control_epoch(uint64_t sequence, const std::function<void()>& removal) {
  return _owner ? _owner->within_control_epoch(sequence, removal) : _spaces.within_control_epoch(sequence, removal);
}

void UnionReachability::collect_garbage(const contract::GarbageCollection& collection) {
  if (_owner) _owner->collect_garbage(collection);
}

}  // namespace dagda::ledger
