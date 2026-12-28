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
#include "dagda/heads/control_node_store.h"
#include "dagda/heads/exchange.h"
#include "dagda/heads/replica.h"
#include "dagda/heads/space.h"
#include "dagda/heads/spaces.h"
#include "dagda/heads/tree.h"
#include "dannan/identity/crypto.h"

namespace dagda::heads {
namespace {

using dannan::identity::Sha256Hasher;

// The release heads kept for release(): the collector asks for the one it was last answered.
constexpr size_t releases_kept = 8;
// The commits one look for a space's authors goes through, its heads and those its merges joined.
constexpr size_t commits_looked_at = 32;
// The declared heads whose values were judged that are remembered; past them the judging starts again.
constexpr size_t heads_judged_kept = 256;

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
void stamp_space(Sha256Hasher& hash, const SpaceId& id, uint64_t generation, uint64_t revision, std::span<const HeadIdentity> heads,
                 std::span<const SpaceView> held) {
  hash.update(id.bytes);
  hash_u64(hash, generation);
  hash_u64(hash, revision);
  hash_u64(hash, heads.size());
  for (const auto& head : heads) {
    hash_u64(hash, head.generation);
    hash.update(head.hash.bytes);
  }
  // Only those replaced: a hold on a head that stands moves nothing, and the end of one on a head that
  // does not lets a quiet space's sweep see what it kept.
  hash_u64(hash, held.size());
  for (const auto& view : held) hash.update(view.hash.bytes);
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

// What one view of a declared space refers to: what its head names beside the tree, each node of the
// tree (CONTROL), and what the values name, of either kind. Throws when a node cannot be read.
void refer(const Space& space, const SpaceView& view, const TreeNodeStore& nodes, const std::function<void()>& pause, contract::Reachability& out) {
  const auto fields = space.fields(view);
  out.data.insert(out.data.end(), fields.named_data.begin(), fields.named_data.end());
  out.control.insert(out.control.end(), fields.named_control.begin(), fields.named_control.end());
  const auto& root = fields.root;
  if (!root) return;
  std::vector<ObjectId> held;
  space.spec().tree->collect_nodes(*root, nodes, held, pause);
  for (const auto& id : held) {
    if (pause) pause();
    const auto bytes = nodes.get(id);
    if (!bytes) throw std::runtime_error("a tree node a declared space's head reaches cannot be read");
    for (const auto& child : space.spec().tree->node_children(*bytes)) {
      if (child.data)
        out.data.push_back(child.id);
      else if (child.named)
        out.control.push_back(child.id);
    }
  }
  out.control.insert(out.control.end(), held.begin(), held.end());
}

// A commit's head, by its record alone: it may be one this node does not hold.
SpaceView viewed(const Space& space, const Record& record) {
  return SpaceView{record.generation, 0, record.hash, space.spec().codec->decode_full(record.payload), {}};
}

// Whether every usable head of a tree space says its values name all they reference. A head that
// cannot be read says nothing.
bool declared(const Space& space) {
  if (!space.spec().tree) return false;
  try {
    const auto heads = space.usable_heads();
    return !heads.empty() &&
           std::all_of(heads.begin(), heads.end(), [&](const Record& head) { return space.fields(viewed(space, head)).values_say_references; });
  } catch (const std::exception&) {
    return false;
  }
}

// The open spaces answered for, in id order: the register spaces with their maps, the declared ones with none.
std::vector<RegisterSpaces::Entry> answered(const RegisterSpaces& registers, const Spaces* spaces) {
  std::vector<RegisterSpaces::Entry> out;
  if (!spaces) return out;
  std::set<SpaceId> mapped;
  for (auto& [id, map] : registers.snapshot()) {
    mapped.insert(id);
    if (map && spaces->find(id)) out.emplace_back(id, std::move(map));
  }
  for (const auto* exchange : spaces->exchanges()) {
    const auto id = exchange->space_id();
    if (mapped.contains(id)) continue;
    const auto* space = spaces->find(id);
    if (space && declared(*space)) out.emplace_back(id, nullptr);
  }
  std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  return out;
}

// The open spaces' stamp, as generation() answers it.
uint64_t stamp(const RegisterSpaces& registers, const Spaces* spaces) {
  if (!spaces) return 0;
  bool any = false;
  Sha256Hasher hash;
  hash_text(hash, "dagda.register-reachability.generation");
  for (const auto& [id, map] : answered(registers, spaces)) {
    const auto* space = spaces->find(id);
    if (!space) continue;
    any = true;
    // Heads that would not stay still are in no inventory: with none in the stamp it matches none.
    const auto kept = space->kept().value_or(Space::Kept{});
    stamp_space(hash, id, space->current_generation(), space->current_revision(), kept.heads, kept.held);
  }
  return any ? as_generation(hash.finish()) : 0;
}

// Adds the nodes under `root` and the CONTROL objects their values name to `out`, passing over the nodes in `seen`.
// A node that cannot be read is added and does not stop the rest. Whether every node was read.
bool collect_readable(const TreeShape& tree, const ObjectId& root, const TreeNodeStore& nodes, const std::function<void()>& pause, std::set<ObjectId>& seen,
                      std::vector<ObjectId>& out) {
  bool whole = true;
  std::vector<ObjectId> left{root};
  while (!left.empty()) {
    if (pause) pause();
    const auto id = left.back();
    left.pop_back();
    if (!seen.insert(id).second) continue;
    out.push_back(id);
    try {
      const auto bytes = nodes.get(id);
      if (!bytes) {
        whole = false;
        continue;
      }
      for (const auto& child : tree.node_children(*bytes)) {
        if (child.data) continue;
        (child.named ? out : left).push_back(child.id);
      }
    } catch (const contract::MaintenanceStopping&) {
      throw;
    } catch (const std::exception&) {
      whole = false;
    }
  }
  return whole;
}

}  // namespace

std::optional<std::string> registers_behind(const RegisterSpaces& registers, const Spaces* spaces, uint64_t generation) {
  if (spaces)
    for (const auto& [id, map] : answered(registers, spaces)) {
      const auto* space = spaces->find(id);
      const auto* exchange = space ? spaces->exchange(id) : nullptr;
      // No view counts as genesis, which is what the exchange answers for a space nobody is known to have founded.
      if (exchange && exchange->known_generation() > std::max<uint64_t>(space->current_generation(), 1))
        return "a register space has a newer generation than its view";
    }
  if (stamp(registers, spaces) != generation) return "a register space has moved since the inventory was published";
  return std::nullopt;
}

size_t open_register_spaces(const RegisterSpaces& registers, const Spaces* spaces) { return answered(registers, spaces).size(); }

std::optional<contract::SpaceHeads> space_heads(const RegisterSpaces& registers, const Spaces* spaces, const SpaceId& id) {
  const auto* space = spaces ? spaces->find(id) : nullptr;
  if (!space) return std::nullopt;
  const auto heads = space->usable_heads();
  contract::SpaceHeads out;
  bool says = space->spec().tree && !heads.empty();
  for (const auto& head : heads) {
    const auto fields = space->fields(viewed(*space, head));
    if (!fields.values_say_references) says = false;
    for (const auto& [author, sequence] : fields.clock) {
      auto& highest = out.commits[author];
      highest = std::max(highest, sequence);
    }
  }
  out.listed = says || registers.find(id) != nullptr;
  return out;
}

RegisterReachability::RegisterReachability(RegisterSpaces& registers, Spaces* spaces, std::function<std::vector<NodeId>()> nodes,
                                           const dannan::contract::TimeSource* time, std::chrono::milliseconds epoch_window)
    : _registers(registers), _spaces(spaces), _nodes(std::move(nodes)), _time(time), _epoch_window(epoch_window) {
  if (!_nodes) throw std::invalid_argument("the register spaces' reachability needs the nodes known");
}

std::vector<RegisterReachability::Open> RegisterReachability::open() const {
  std::vector<Open> out;
  for (auto& [id, map] : answered(_registers, _spaces)) out.push_back(Open{id, std::move(map)});
  return out;
}

std::vector<std::string> RegisterReachability::merges_past_bound() const {
  std::vector<std::string> names;
  for (const auto& id : _past_bound)
    if (const auto* space = _spaces->find(id)) names.push_back(space->spec().name);
  std::sort(names.begin(), names.end());
  return names;
}

std::vector<std::string> RegisterReachability::values_unsaid() const {
  std::vector<std::string> named;
  for (const auto& [id, key] : _unsaid)
    if (const auto* space = _spaces->find(id)) named.push_back(space->spec().name + ":" + key);
  std::sort(named.begin(), named.end());
  return named;
}

size_t RegisterReachability::open_spaces() const { return open_register_spaces(_registers, _spaces); }

std::set<NodeId> RegisterReachability::listed_elsewhere() const {
  std::set<NodeId> out;
  for (const auto* exchange : _spaces->exchanges()) {
    if (_registers.find(exchange->space_id())) continue;
    const auto* space = _spaces->find(exchange->space_id());
    if (!space || declared(*space)) continue;
    for (const auto& head : space->usable_heads())
      for (const auto& [author, sequence] : space->fields(space->view_of(HeadIdentity{head.generation, head.hash})).clock) out.insert(author);
  }
  return out;
}

std::optional<std::string> RegisterReachability::unsaid_key(const Space& space, const SpaceView& head, const TreeNodeStore& nodes,
                                                            const std::function<void()>& pause) {
  const auto kept = _judged.find(head.hash);
  if (kept != _judged.end()) return kept->second;
  std::optional<std::string> key;
  if (const auto root = space.fields(head).root) key = space.spec().tree->first_unsaid(std::nullopt, *root, nodes, pause);
  if (_judged.size() >= heads_judged_kept) _judged.clear();
  _judged.emplace(head.hash, key);
  return key;
}

void RegisterReachability::ask_authors(const SpaceId& id, Space& space, const std::function<void()>& pause) {
  bool unread = false;
  std::set<NodeId> listed;
  for (const auto& head : space.usable_heads()) {
    if (head.generation < 2) continue;
    try {
      for (const auto& [author, sequence] : space.fields(viewed(space, head)).clock) listed.insert(author);
    } catch (const contract::MaintenanceStopping&) {
      throw;
    } catch (const std::exception&) {
      unread = true;
    }
  }
  for (const auto& author : space.replica().own_authors().own) listed.erase(author);
  const auto unknown = [&] {
    return std::any_of(listed.begin(), listed.end(), [&](const NodeId& author) { return !_proven.contains(author) && !_known_nodes.contains(author); });
  };
  auto* exchange = _spaces->exchange(id);
  if (exchange && unknown())
    for (const auto& answer : exchange->peer_authors(dannan::sched::FrameType::speculative, pause)) {
      // Of what a peer says, only the authors listed here are of use, so the set grows no further than the clocks.
      for (const auto& author : answer.authors.own)
        if (listed.contains(author)) _proven.insert(author);
      if (answer.authors.node) _known_nodes.insert(*answer.authors.node);
    }
  if (unread || unknown()) {
    _unread.insert(id);
  } else {
    _unread.erase(id);
  }
}

void RegisterReachability::prove(const Open& entry, Space& space, const std::function<void()>& pause) {
  // A declared space's values are an owner's own and name no writer, so its authors' makers are asked.
  if (!entry.map) return ask_authors(entry.id, space, pause);
  const auto here = space.replica().own_authors().own;
  const auto nodes = space.reader();
  // An author known for a node's stays withheld whatever is proven.
  const auto settled = [&](const SpaceView& at) {
    const auto clock = space.fields(at).clock;
    return std::all_of(clock.begin(), clock.end(), [&](const auto& listed) {
      const auto& author = listed.first;
      return _proven.contains(author) || _known_nodes.contains(author) || std::find(here.begin(), here.end(), author) != here.end();
    });
  };
  auto& told = _told[entry.id];
  std::set<Hash256> told_now;
  bool unread = false;
  bool past_bound = false;
  // The heads, and through a merge its parents: a merge raises more than one author's clock, so it is no
  // commit's own word, and the commits it joined are.
  auto commits = space.usable_heads();
  const size_t heads = commits.size();
  std::set<Hash256> seen;
  for (const auto& head : commits) seen.insert(head.hash);
  for (size_t next = 0; next < commits.size(); ++next) {
    if (pause) pause();
    const Record commit = commits[next];
    if (commit.generation < 2) continue;
    if (told.contains(commit.hash)) {
      told_now.insert(commit.hash);
      continue;
    }
    try {
      const auto view = viewed(space, commit);
      if (settled(view)) continue;
      const auto joined = space.fields(view).merge_parents;
      if (!joined.empty()) {
        auto parents = joined;
        parents.insert(parents.begin(), commit.previous);
        bool all = true;
        for (const auto& hash : parents) {
          if (seen.contains(hash)) continue;
          if (seen.size() >= commits_looked_at) {
            past_bound = true;  // Not looked at, so it proves nothing.
            break;
          }
          if (auto parent = commit_of(entry.id, space, hash, pause)) {
            seen.insert(hash);
            commits.push_back(std::move(*parent));
          } else {
            all = false;
          }
        }
        unread = unread || !all;
        continue;
      }
      const auto parent = commit_of(entry.id, space, commit.previous, pause);
      if (!parent) {
        unread = true;
        continue;
      }
      const auto author = parent->generation + 1 == commit.generation ? entry.map->sole_author(viewed(space, *parent), view) : std::nullopt;
      if (author) {
        // Every register it wrote bears its stamp, above any its parent carried, and names the node
        // that wrote it. Where that is the author itself, the space wrote under the node's id.
        RegisterWriters writers;
        entry.map->named_objects(view, *nodes, pause, &writers);
        _known_nodes.insert(writers.all.begin(), writers.all.end());
        if (!writers.newest.empty() && !writers.newest.contains(*author)) _proven.insert(*author);
      }
      told_now.insert(commit.hash);
    } catch (const contract::MaintenanceStopping&) {
      throw;
    } catch (const std::exception&) {
      unread = true;  // What cannot be read proves nothing, now.
    }
  }
  told = std::move(told_now);
  // Named only while an author its heads list is still not known.
  past_bound = past_bound && !std::all_of(commits.begin(), commits.begin() + static_cast<std::ptrdiff_t>(heads), [&](const Record& head) {
                 try {
                   return head.generation < 2 || settled(viewed(space, head));
                 } catch (const contract::MaintenanceStopping&) {
                   throw;
                 } catch (const std::exception&) {
                   return false;
                 }
               });
  if (past_bound) {
    _past_bound.insert(entry.id);
  } else {
    _past_bound.erase(entry.id);
  }
  if (unread) {
    _unread.insert(entry.id);
  } else {
    _unread.erase(entry.id);
  }
}

std::optional<Record> RegisterReachability::commit_of(const SpaceId& id, Space& space, const Hash256& hash, const std::function<void()>& pause) const {
  if (auto held = space.replica().historical(hash)) return held;
  auto* exchange = _spaces->exchange(id);
  return exchange ? exchange->fetch_record(hash, dannan::sched::FrameType::speculative, pause) : std::nullopt;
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
  std::erase_if(_told, [&](const auto& told) { return !_recalled.contains(told.first); });
  std::erase_if(_unread, [&](const auto& id) { return !_recalled.contains(id); });
  std::erase_if(_past_bound, [&](const auto& id) { return !_recalled.contains(id); });
  std::erase_if(_unsaid, [&](const auto& unsaid) { return !_recalled.contains(unsaid.first); });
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
    space->replica().keep_facts();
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
      stamp_space(stamp, entry.id, 0, 0, {}, {});
      continue;
    }
    // Which heads are usable, read before the heads themselves: one that arrives while they
    // are read is not in the stamp, so generation() moves past this inventory.
    std::vector<HeadIdentity> identities;
    std::vector<SpaceView> held;
    uint64_t generation = 0;
    uint64_t revision = 0;
    try {
      auto kept = space->kept();
      if (!kept) throw std::runtime_error("the heads moved at every look");
      identities = std::move(kept->heads);
      held = std::move(kept->held);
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
        const auto read = [&](const SpaceView& at) {
          if (!entry.map) return refer(*space, at, *nodes, pause, out);
          const auto writers = refer(*space, *entry.map, at, *nodes, pause, out);
          _known_nodes.insert(writers.all.begin(), writers.all.end());
          _proven.insert(writers.spaces_own.begin(), writers.spaces_own.end());
        };
        read(*view);
        // What every other usable head names stays too, whichever a merge keeps.
        for (const auto& head : heads)
          if (head.hash != view->hash) read(space->view_of(HeadIdentity{head.generation, head.hash}));
        for (const auto& at : held) read(at);
        prove(entry, *space, pause);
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
    stamp_space(stamp, entry.id, generation, revision, identities, held);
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
  const auto proven = _proven.size();
  // A space that is quiet has no other inventory to try again in.
  for (const auto& entry : spaces)
    if (auto* space = _unread.contains(entry.id) ? _spaces->find(entry.id) : nullptr) prove(entry, *space, {});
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
    HeldSpace one{entry.id, {}, {}};
    auto kept = space->kept();
    if (!kept || kept->heads.empty()) return std::nullopt;
    one.heads = std::move(kept->heads);
    one.held = std::move(kept->held);
    std::sort(one.heads.begin(), one.heads.end(), [](const HeadIdentity& a, const HeadIdentity& b) { return a.hash < b.hash; });
    hash.update(one.id.bytes);
    hash_u64(hash, one.heads.size());
    for (const auto& head : one.heads) {
      hash_u64(hash, head.generation);
      hash.update(head.hash.bytes);
    }
    hash_u64(hash, one.held.size());
    for (const auto& view : one.held) hash.update(view.hash.bytes);
    held.push_back(std::move(one));
  }
  for (const auto& node : _nodes()) _known_nodes.insert(node);
  if (_known_nodes.size() != known || _proven.size() != proven) remember(spaces);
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
    if (!space || (!map && !declared(*space))) {
      out.complete = false;
      continue;
    }
    try {
      const auto nodes = space->reader();
      std::optional<std::string> unsaid;
      contract::SpaceCoverage covered;
      for (const auto& at : held.heads) {
        const auto view = space->view_of(at);
        bool says = true;
        if (map) {
          const auto writers = refer(*space, *map, view, *nodes, {}, out);
          _known_nodes.insert(writers.all.begin(), writers.all.end());
        } else {
          refer(*space, view, *nodes, {}, out);
          const auto key = unsaid_key(*space, view, *nodes, {});
          says = !key;
          if (key && (!unsaid || *key < *unsaid)) unsaid = key;
        }
        // A sole head gives its clock; with several the space abstains: every author any of
        // them lists is clocked at zero, so no claim it wrote is released. So does a head holding a
        // value that cannot say all it references, which a merge may bring.
        for (const auto& [author, sequence] : space->fields(view).clock) {
          lower(author, held.heads.size() == 1 && says ? sequence : 0);
          auto& commits = covered.commits[author];
          commits = std::max(commits, sequence);
        }
      }
      for (const auto& view : held.held) {
        if (map) {
          const auto writers = refer(*space, *map, view, *nodes, {}, out);
          _known_nodes.insert(writers.all.begin(), writers.all.end());
          continue;
        }
        refer(*space, view, *nodes, {}, out);
        // One from before the declaration, or with a value that cannot say all, may name what is not
        // listed here: nothing the space claims goes while it is held.
        const auto fields = space->fields(view);
        const auto key = unsaid_key(*space, view, *nodes, {});
        if (key && (!unsaid || *key < *unsaid)) unsaid = key;
        if (key || !fields.values_say_references) covered.says = false;
        if (key || !fields.values_say_references)
          for (const auto& at : held.heads)
            for (const auto& [author, sequence] : space->fields(space->view_of(at)).clock) lower(author, 0);
      }
      if (unsaid)
        _unsaid[held.id] = *unsaid;
      else
        _unsaid.erase(held.id);
      covered.says = covered.says && !unsaid;
      out.spaces.insert_or_assign(held.id, std::move(covered));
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
  for (auto& [id, covered] : out.spaces)
    for (const auto& [author, sequence] : covered.commits)
      if (found->spaces_own.contains(author) && !found->elsewhere.contains(author) && !_known_nodes.contains(author)) covered.own.insert(author);
  if (_known_nodes.size() != known) remember(open());
  return out;
}

std::optional<contract::ControlEpoch> RegisterReachability::control_epoch() {
  const auto stamped = _time ? generation() : 0;
  if (!stamped) return std::nullopt;
  const auto now = _time->now();
  // Moved by time too: a space that is quiet would otherwise keep what it let go for ever.
  if (!_epoch || _epoch_stamp != stamped || now - _epoch->since >= _epoch_window) {
    _epoch = contract::ControlEpoch{_epoch ? _epoch->sequence + 1 : 1, now};
    _epoch_stamp = stamped;
  }
  return _epoch;
}

bool RegisterReachability::within_control_epoch(uint64_t sequence, const std::function<void()>& removal) {
  if (!_epoch || _epoch->sequence != sequence) return false;
  removal();
  return true;
}

void RegisterReachability::collect_garbage(const contract::GarbageCollection&) {}

HeadsControl::HeadsControl(const RegisterSpaces& registers, const Spaces* spaces, store::LocalStore& control)
    : _registers(registers), _spaces(spaces), _control(control), _last(std::make_shared<const contract::NamedControl>()) {}

std::shared_ptr<const contract::NamedControl> HeadsControl::named(bool answered_too, const std::function<void()>& pause) {
  std::vector<std::pair<SpaceId, Space*>> open;
  if (_spaces)
    for (const auto* exchange : _spaces->exchanges()) {
      const auto id = exchange->space_id();
      auto* space = _spaces->find(id);
      if (!space || !space->spec().tree) continue;
      if (answered_too || (!_registers.find(id) && !declared(*space))) open.emplace_back(id, space);
    }
  // Which heads are usable, taken before they are read: one that comes meanwhile is read at the next look.
  Sha256Hasher hash;
  std::vector<std::vector<HeadIdentity>> identities;
  for (const auto& [id, space] : open) {
    hash.update(id.bytes);
    identities.push_back(space->usable_head_identities());
    hash_u64(hash, identities.back().size());
    for (const auto& head : identities.back()) hash.update(head.hash.bytes);
  }
  const Hash256 heads = hash.finish();
  if (_whole && heads == _heads) return _last;

  const LocalTreeNodeStore nodes(_control);
  contract::NamedControl out;
  bool whole = true;
  // The same heads name what they named, whatever has since gone from here.
  if (heads == _heads) out.objects = _last->objects;
  for (size_t at = 0; at < open.size(); ++at) {
    auto& space = *open[at].second;
    // Genesis names nothing, unless it stands for heads this replica has lost.
    bool names = space.replica().recovery_required();
    std::set<ObjectId> seen;
    std::set<Hash256> read;
    try {
      for (const auto& head : space.usable_heads()) {
        read.insert(head.hash);
        if (head.generation < 2) continue;
        names = true;
        const auto fields = space.fields(viewed(space, head));
        out.objects.insert(out.objects.end(), fields.named_control.begin(), fields.named_control.end());
        if (fields.root) whole = collect_readable(*space.spec().tree, *fields.root, nodes, pause, seen, out.objects) && whole;
      }
    } catch (const contract::MaintenanceStopping&) {
      throw;
    } catch (const std::exception&) {
      names = true;
      whole = false;
    }
    if (std::any_of(identities[at].begin(), identities[at].end(), [&](const HeadIdentity& head) { return !read.contains(head.hash); })) {
      names = true;
      whole = false;
    }
    if (names) ++out.spaces;
  }
  std::sort(out.objects.begin(), out.objects.end());
  out.objects.erase(std::unique(out.objects.begin(), out.objects.end()), out.objects.end());
  if (out.objects != _last->objects || out.spaces != _last->spaces) _last = std::make_shared<const contract::NamedControl>(std::move(out));
  _heads = heads;
  _whole = whole;
  return _last;
}

}  // namespace dagda::heads
