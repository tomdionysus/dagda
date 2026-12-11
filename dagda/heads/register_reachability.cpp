//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/heads/register_reachability.h"

#include <algorithm>
#include <array>
#include <limits>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "dagda/contract/stopping.h"
#include "dagda/heads/exchange.h"
#include "dagda/heads/space.h"
#include "dagda/heads/spaces.h"
#include "dannan/identity/crypto.h"

namespace dagda::heads {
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

// A digest as a generation: never zero (none open) nor UINT64_MAX (behind).
uint64_t as_generation(const Hash256& digest) {
  uint64_t out = 0;
  for (size_t i = 0; i < 8; ++i) out = (out << 8) | digest.bytes[i];
  if (out == 0) return 1;
  if (out == std::numeric_limits<uint64_t>::max()) return out - 1;
  return out;
}

// One space's part of the stamp: its view, and which heads are usable here. The heads are part
// of it because one can stand beside another, or go, with the view and its generation unmoved.
void stamp_space(Sha256Hasher& hash, const SpaceId& id, uint64_t generation, uint64_t revision, std::span<const HeadIdentity> heads) {
  hash.update(id.bytes);
  hash_u64(hash, generation);
  hash_u64(hash, revision);
  hash_u64(hash, heads.size());
  for (const auto& head : heads) {
    hash_u64(hash, head.generation);
    hash.update(head.hash.bytes);
  }
}

// What one view of a register space refers to: the objects its registers name (DATA) and the
// nodes of its tree (CONTROL). Throws when a node or a list cannot be read.
void refer(const Space& space, const RegisterMap& map, const SpaceView& view, const TreeNodeStore& nodes, const std::function<void()>& pause,
           contract::Reachability& out) {
  const auto named = map.named_objects(view, nodes, pause);
  out.data.insert(out.data.end(), named.begin(), named.end());
  if (!space.spec().tree) return;
  if (const auto root = space.fields(view).root) space.spec().tree->collect_nodes(*root, nodes, out.control, pause);
}

}  // namespace

RegisterReachability::RegisterReachability(RegisterSpaces& registers, Spaces* spaces, std::function<std::vector<NodeId>()> nodes)
    : _registers(registers), _spaces(spaces), _nodes(std::move(nodes)) {
  if (!_nodes) throw std::invalid_argument("the register spaces' reachability needs the nodes known");
}

std::vector<RegisterReachability::Open> RegisterReachability::open() const {
  std::vector<Open> out;
  if (!_spaces) return out;
  for (auto& [id, map] : _registers.snapshot())
    if (map && _spaces->find(id)) out.push_back(Open{id, std::move(map)});
  return out;
}

size_t RegisterReachability::open_spaces() const { return open().size(); }

std::set<NodeId> RegisterReachability::listed_elsewhere() const {
  std::set<NodeId> out;
  for (const auto* exchange : _spaces->exchanges()) {
    if (_registers.find(exchange->space_id())) continue;
    const auto* space = _spaces->find(exchange->space_id());
    if (!space) continue;
    for (const auto& head : space->usable_heads())
      for (const auto& [author, sequence] : space->fields(space->view_of(HeadIdentity{head.generation, head.hash})).clock) out.insert(author);
  }
  return out;
}

uint64_t RegisterReachability::generation() {
  const auto spaces = open();
  if (spaces.empty()) return 0;
  Sha256Hasher hash;
  hash_text(hash, "dagda.register-reachability.generation");
  for (const auto& entry : spaces) {
    const auto* space = _spaces->find(entry.id);
    if (space)
      stamp_space(hash, entry.id, space->current_generation(), space->current_revision(), space->usable_head_identities());
    else
      stamp_space(hash, entry.id, 0, 0, {});
  }
  return as_generation(hash.finish());
}

uint64_t RegisterReachability::known_generation() {
  constexpr auto behind = std::numeric_limits<uint64_t>::max();
  for (const auto& entry : open()) {
    const auto* space = _spaces->find(entry.id);
    const auto* exchange = _spaces->exchange(entry.id);
    if (space && exchange && exchange->known_generation() > space->current_generation()) return behind;
  }
  if (!_last_stamp || generation() != *_last_stamp) return behind;
  return *_last_stamp;
}

contract::Reachability RegisterReachability::inventory(const std::function<void()>& pause) {
  contract::Reachability out;
  out.complete = true;
  const auto spaces = open();
  Sha256Hasher stamp;
  hash_text(stamp, "dagda.register-reachability.generation");
  for (const auto& entry : spaces) {
    auto* space = _spaces->find(entry.id);
    if (!space) {
      out.complete = false;
      stamp_space(stamp, entry.id, 0, 0, {});
      continue;
    }
    // Which heads are usable, read before the heads themselves: one that arrives while they
    // are read is not in the stamp, so generation() moves past this inventory.
    std::vector<HeadIdentity> identities;
    uint64_t generation = 0;
    uint64_t revision = 0;
    try {
      identities = space->usable_head_identities();
      // A sole head held here and not yet read: the view moves to it, as a read would, so the
      // collector is not held behind a space no host has read since.
      const auto heads = space->usable_heads();
      // One accepted and not among those read cannot be read here: what it refers to is unknown.
      for (const auto& at : identities)
        if (std::none_of(heads.begin(), heads.end(), [&](const Record& head) { return head.hash == at.hash; })) out.complete = false;
      if (heads.size() == 1) space->follow(HeadIdentity{heads.front().generation, heads.front().hash});
      const auto view = space->current();
      if (view) {
        generation = view->generation;
        revision = view->revision;
        const auto nodes = space->reader();
        refer(*space, *entry.map, *view, *nodes, pause, out);
        // What every other usable head names stays too, whichever a merge keeps.
        for (const auto& head : heads)
          if (head.hash != view->hash) refer(*space, *entry.map, space->view_of(HeadIdentity{head.generation, head.hash}), *nodes, pause, out);
      } else {
        out.complete = false;
      }
    } catch (const contract::MaintenanceStopping&) {
      throw;
    } catch (const std::exception&) {
      out.complete = false;
    }
    stamp_space(stamp, entry.id, generation, revision, identities);
  }
  out.generation = spaces.empty() ? 0 : as_generation(stamp.finish());
  _last_stamp = out.generation;
  return out;
}

std::optional<contract::Hash256> RegisterReachability::release_head() {
  const auto spaces = open();
  if (spaces.empty()) return std::nullopt;
  std::vector<HeldSpace> held;
  Sha256Hasher hash;
  hash_text(hash, "dagda.register-reachability.release");
  for (const auto& entry : spaces) {
    const auto* space = _spaces->find(entry.id);
    if (!space) return std::nullopt;
    HeldSpace one{entry.id, {}};
    for (const auto& head : space->usable_heads()) one.heads.push_back(HeadIdentity{head.generation, head.hash});
    if (one.heads.empty()) return std::nullopt;
    std::sort(one.heads.begin(), one.heads.end(), [](const HeadIdentity& a, const HeadIdentity& b) { return a.hash < b.hash; });
    hash.update(one.id.bytes);
    hash_u64(hash, one.heads.size());
    for (const auto& head : one.heads) {
      hash_u64(hash, head.generation);
      hash.update(head.hash.bytes);
    }
    held.push_back(std::move(one));
  }
  for (const auto& node : _nodes()) _known_nodes.insert(node);
  std::set<NodeId> elsewhere;
  try {
    elsewhere = listed_elsewhere();
  } catch (const contract::MaintenanceStopping&) {
    throw;
  } catch (const std::exception&) {
    return std::nullopt;
  }
  // In the digest, so a release answered before an author was withheld is not used after.
  for (const auto* withheld : {&_known_nodes, &elsewhere}) {
    hash_u64(hash, withheld->size());
    for (const auto& author : *withheld) hash.update(author.bytes);
  }
  const Hash256 digest = hash.finish();
  const auto found = std::find_if(_releases.begin(), _releases.end(), [&](const auto& kept) { return kept.head == digest; });
  if (found == _releases.end()) {
    _releases.push_back(Release{digest, std::move(held), _known_nodes, std::move(elsewhere)});
    if (_releases.size() > releases_kept) _releases.erase(_releases.begin());
  }
  return digest;
}

contract::Reachability RegisterReachability::release(const contract::Hash256& head) {
  const auto found = std::find_if(_releases.begin(), _releases.end(), [&](const auto& kept) { return kept.head == head; });
  if (found == _releases.end()) throw std::invalid_argument("not a release head the register spaces answered");
  contract::Reachability out;
  out.complete = true;
  out.head = head;
  // Each author at the lowest clock any space gives it.
  const auto lower = [&](const NodeId& author, uint64_t sequence) {
    const auto [at, inserted] = out.clock.try_emplace(author, sequence);
    if (!inserted) at->second = std::min(at->second, sequence);
  };
  for (const auto& held : found->spaces) {
    auto* space = _spaces ? _spaces->find(held.id) : nullptr;
    const auto map = _registers.find(held.id);
    if (!space || !map) {
      out.complete = false;
      continue;
    }
    try {
      const auto nodes = space->reader();
      for (const auto& at : held.heads) {
        const auto view = space->view_of(at);
        refer(*space, *map, view, *nodes, {}, out);
        // A sole head gives its clock; with several the space abstains: every author any of
        // them lists is clocked at zero, so no claim it wrote is released.
        for (const auto& [author, sequence] : space->fields(view).clock) lower(author, held.heads.size() == 1 ? sequence : 0);
      }
    } catch (const contract::MaintenanceStopping&) {
      throw;
    } catch (const std::exception&) {
      out.complete = false;
    }
  }
  for (auto& [author, sequence] : out.clock)
    if (found->elsewhere.contains(author)) sequence = 0;
  for (const auto& node : found->nodes) out.clock[node] = 0;
  return out;
}

std::optional<contract::ControlEpoch> RegisterReachability::control_epoch() { return std::nullopt; }

bool RegisterReachability::within_control_epoch(uint64_t, const std::function<void()>&) { return false; }

void RegisterReachability::collect_garbage(const contract::GarbageCollection&) {}

}  // namespace dagda::heads
