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
#include "dagda/heads/replica.h"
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
// nodes of its tree (CONTROL). Answers who wrote its registers. Throws when a node or a list
// cannot be read.
RegisterWriters refer(const Space& space, const RegisterMap& map, const SpaceView& view, const TreeNodeStore& nodes, const std::function<void()>& pause,
                      contract::Reachability& out) {
  RegisterWriters writers;
  const auto named = map.named_objects(view, nodes, pause, &writers);
  out.data.insert(out.data.end(), named.begin(), named.end());
  if (!space.spec().tree) return writers;
  if (const auto root = space.fields(view).root) space.spec().tree->collect_nodes(*root, nodes, out.control, pause);
  return writers;
}

// The open spaces' stamp, as generation() answers it.
uint64_t stamp(const RegisterSpaces& registers, const Spaces* spaces) {
  if (!spaces) return 0;
  bool any = false;
  Sha256Hasher hash;
  hash_text(hash, "dagda.register-reachability.generation");
  for (const auto& [id, map] : registers.snapshot()) {
    const auto* space = map ? spaces->find(id) : nullptr;
    if (!space) continue;
    any = true;
    stamp_space(hash, id, space->current_generation(), space->current_revision(), space->usable_head_identities());
  }
  return any ? as_generation(hash.finish()) : 0;
}

}  // namespace

std::optional<std::string> registers_behind(const RegisterSpaces& registers, const Spaces* spaces, uint64_t generation) {
  if (spaces)
    for (const auto& [id, map] : registers.snapshot()) {
      const auto* space = map ? spaces->find(id) : nullptr;
      const auto* exchange = space ? spaces->exchange(id) : nullptr;
      // No view counts as genesis, which is what the exchange answers for a space nobody is known to have founded.
      if (exchange && exchange->known_generation() > std::max<uint64_t>(space->current_generation(), 1))
        return "a register space has a newer generation than its view";
    }
  if (stamp(registers, spaces) != generation) return "a register space has moved since the inventory was published";
  return std::nullopt;
}

size_t open_register_spaces(const RegisterSpaces& registers, const Spaces* spaces) {
  if (!spaces) return 0;
  size_t open = 0;
  for (const auto& [id, map] : registers.snapshot()) open += map && spaces->find(id) ? 1 : 0;
  return open;
}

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

size_t RegisterReachability::open_spaces() const { return open_register_spaces(_registers, _spaces); }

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

void RegisterReachability::prove(const Open& entry, Space& space, const Record& head, const SpaceView& view, const RegisterWriters& writers,
                                 const std::function<void()>& pause) {
  if (head.generation < 2 || writers.newest.empty()) return;
  const auto here = space.replica().own_authors().own;
  const auto clock = space.fields(view).clock;
  // An author known for a node's stays withheld whatever is proven.
  const auto settled = [&](const NodeId& author) {
    return _proven.contains(author) || _known_nodes.contains(author) || std::find(here.begin(), here.end(), author) != here.end();
  };
  if (std::all_of(clock.begin(), clock.end(), [&](const auto& at) { return settled(at.first); })) return;
  std::optional<NodeId> author;
  try {
    const auto parent = space.replica().history_contains(head.previous) ? std::optional(space.view_of(HeadIdentity{head.generation - 1, head.previous}))
                                                                        : missed_parent(entry.id, space, head, pause);
    if (parent) author = entry.map->sole_author(*parent, view);
  } catch (const contract::MaintenanceStopping&) {
    throw;
  } catch (const std::exception&) {
    return;  // A parent that cannot be read proves nothing.
  }
  // Every register it wrote bears its stamp, above any its parent carried, and names the node
  // that wrote it. Where that is the author itself, the space wrote under the node's id.
  if (author && !writers.newest.contains(*author)) _proven.insert(*author);
}

std::optional<SpaceView> RegisterReachability::missed_parent(const SpaceId& id, const Space& space, const Record& head, const std::function<void()>& pause) {
  // A parent already read for this head has told what it can.
  if (const auto read = _parents_read.find(id); read != _parents_read.end() && read->second == head.hash) return std::nullopt;
  auto* exchange = _spaces->exchange(id);
  if (!exchange) return std::nullopt;
  const auto parent = exchange->fetch_record(head.previous, dannan::sched::FrameType::speculative, pause);
  if (!parent || parent->generation + 1 != head.generation) return std::nullopt;
  _parents_read[id] = head.hash;
  return SpaceView{parent->generation, 0, parent->hash, space.spec().codec->decode_full(parent->payload), {}};
}

void RegisterReachability::recall(const std::vector<Open>& spaces) {
  std::set<SpaceId> recalled;
  for (const auto& entry : spaces) {
    if (!_recalled.contains(entry.id)) {
      auto* space = _spaces->find(entry.id);
      if (!space) continue;
      const auto kept = space->replica().author_proofs();
      _proven.insert(kept.own.begin(), kept.own.end());
      _known_nodes.insert(kept.nodes.begin(), kept.nodes.end());
    }
    recalled.insert(entry.id);
  }
  _recalled = std::move(recalled);
  std::erase_if(_parents_read, [&](const auto& read) { return !_recalled.contains(read.first); });
}

void RegisterReachability::remember(const std::vector<Open>& spaces) {
  for (const auto& node : _nodes()) _known_nodes.insert(node);
  for (const auto& entry : spaces) {
    auto* space = _spaces->find(entry.id);
    if (!space) continue;
    try {
      const auto heads = space->usable_head_identities();
      if (heads.empty()) throw std::runtime_error("no usable head");
      // Only what the clock lists can be released under, so the file grows no further than the clock.
      Replica::AuthorProofs kept;
      for (const auto& at : heads)
        for (const auto& [author, sequence] : space->fields(space->view_of(at)).clock) {
          if (_proven.contains(author)) kept.own.insert(author);
          if (_known_nodes.contains(author)) kept.nodes.insert(author);
        }
      space->replica().keep_author_proofs(kept);
    } catch (const contract::MaintenanceStopping&) {
      throw;
    } catch (const std::exception&) {
      // Its clock cannot be read now, but a proof its file holds must not outlive what contradicts it.
      auto kept = space->replica().author_proofs();
      for (const auto& author : kept.own)
        if (_known_nodes.contains(author)) kept.nodes.insert(author);
      space->replica().keep_author_proofs(kept);
    }
  }
}

uint64_t RegisterReachability::generation() { return stamp(_registers, _spaces); }

uint64_t RegisterReachability::known_generation() {
  constexpr auto behind = std::numeric_limits<uint64_t>::max();
  if (!_last_stamp || registers_behind(_registers, _spaces, *_last_stamp)) return behind;
  return *_last_stamp;
}

contract::Reachability RegisterReachability::inventory(const std::function<void()>& pause) {
  contract::Reachability out;
  out.complete = true;
  const auto spaces = open();
  recall(spaces);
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
        const auto read = [&](const SpaceView& at, const Record* head) {
          const auto writers = refer(*space, *entry.map, at, *nodes, pause, out);
          _known_nodes.insert(writers.all.begin(), writers.all.end());
          _proven.insert(writers.spaces_own.begin(), writers.spaces_own.end());
          if (head) prove(entry, *space, *head, at, writers, pause);
        };
        const auto viewed = std::find_if(heads.begin(), heads.end(), [&](const Record& head) { return head.hash == view->hash; });
        read(*view, viewed == heads.end() ? nullptr : &*viewed);
        // What every other usable head names stays too, whichever a merge keeps.
        for (const auto& head : heads)
          if (head.hash != view->hash) read(space->view_of(HeadIdentity{head.generation, head.hash}), &head);
      } else if (heads.size() != 1 || heads.front().generation > 1 || space->replica().recovery_required()) {
        // Genesis alone names nothing: a space nobody is known to have founded holds no sweep back. One a
        // peer founded is seen by registers_behind() once heard of, and its objects are kept by their claims.
        // A replica that lost its heads shows genesis too, and what it held is unknown until it has recovered.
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
  remember(spaces);
  return out;
}

std::optional<contract::Hash256> RegisterReachability::release_head() {
  const auto spaces = open();
  if (spaces.empty()) return std::nullopt;
  recall(spaces);
  const auto known = _known_nodes.size();
  std::vector<HeldSpace> held;
  auto spaces_own = _proven;
  Sha256Hasher hash;
  hash_text(hash, "dagda.register-reachability.release");
  for (const auto& entry : spaces) {
    auto* space = _spaces->find(entry.id);
    if (!space) return std::nullopt;
    const auto authors = space->replica().own_authors();
    spaces_own.insert(authors.own.begin(), authors.own.end());
    if (authors.node) _known_nodes.insert(*authors.node);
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
  if (_known_nodes.size() != known) remember(spaces);
  std::set<NodeId> elsewhere;
  try {
    elsewhere = listed_elsewhere();
  } catch (const contract::MaintenanceStopping&) {
    throw;
  } catch (const std::exception&) {
    return std::nullopt;
  }
  // In the digest, so a release answered before an author was withheld is not used after, and
  // one newly known to be a space's own brings another.
  for (const auto* authors : {&_known_nodes, &elsewhere, &spaces_own}) {
    hash_u64(hash, authors->size());
    for (const auto& author : *authors) hash.update(author.bytes);
  }
  const Hash256 digest = hash.finish();
  const auto found = std::find_if(_releases.begin(), _releases.end(), [&](const auto& kept) { return kept.head == digest; });
  if (found == _releases.end()) {
    _releases.push_back(Release{digest, std::move(held), std::move(elsewhere), std::move(spaces_own)});
    if (_releases.size() > releases_kept) _releases.erase(_releases.begin());
  }
  return digest;
}

contract::Reachability RegisterReachability::release(const contract::Hash256& head) {
  const auto found = std::find_if(_releases.begin(), _releases.end(), [&](const auto& kept) { return kept.head == head; });
  if (found == _releases.end()) throw std::invalid_argument("not a release head the register spaces answered");
  const auto known = _known_nodes.size();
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
        const auto writers = refer(*space, *map, view, *nodes, {}, out);
        _known_nodes.insert(writers.all.begin(), writers.all.end());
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
    if (found->elsewhere.contains(author) || !found->spaces_own.contains(author)) sequence = 0;
  // All known now: the heads just read may name a writer no inventory has.
  for (const auto& node : _known_nodes) out.clock[node] = 0;
  if (_known_nodes.size() != known) remember(open());
  return out;
}

std::optional<contract::ControlEpoch> RegisterReachability::control_epoch() { return std::nullopt; }

bool RegisterReachability::within_control_epoch(uint64_t, const std::function<void()>&) { return false; }

void RegisterReachability::collect_garbage(const contract::GarbageCollection&) {}

}  // namespace dagda::heads
