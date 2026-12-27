//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/ledger/retention.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>

#include "dannan/identity/durable_file.h"
#include "dannan/net/codec.h"

namespace dagda::ledger {
// The checkpoint forms Macha read once, before the tries held the claims:
// reserved names, never read here.
bool retention_holds_unmoved_checkpoint(const std::filesystem::path& root) {
  return std::filesystem::exists(root / "claims.current") || std::filesystem::exists(root / "claims.meta");
}

namespace {

using dannan::contract::Lock;
using dannan::net::DecodeError;
using dannan::net::Reader;
using dannan::net::Writer;
using retention_format::add_claim;
using retention_format::add_named_claim;
using retention_format::Claiming;
using retention_format::NamedEntry;
using retention_format::ObjectState;

constexpr uint64_t journal_compact_bytes = 64ULL * 1024ULL * 1024ULL;
constexpr size_t retain_ids_per_frame = 65536;
constexpr size_t mark_entries_per_frame = 32768;
// A checkpoint is due once the tries hold this many changed objects unsaved,
// or the journal this many bytes: what a start replays stays small.
constexpr uint64_t checkpoint_changed = 8192;
constexpr uint64_t checkpoint_journal_bytes = 4ULL * 1024 * 1024;
constexpr size_t scan_page = 256;
// What `retention/ledger` holds, and held before claims named a space.
constexpr const char* ledger_marker = "2\n";
constexpr const char* ledger_marker_no_spaces = "1\n";

bool valid_class(uint8_t value) { return value == static_cast<uint8_t>(RetentionClass::data) || value == static_cast<uint8_t>(RetentionClass::control); }

bool valid_kind(uint8_t value) { return value == static_cast<uint8_t>(contract::ClaimKind::commit) || value == static_cast<uint8_t>(contract::ClaimKind::put); }

// How the entries of a named claims record are ordered.
auto order_of(const NamedEntry& entry) { return std::tie(entry.id, entry.claim.space, entry.claim.kind, entry.claim.author); }

void remove_reserved_checkpoint_files(const std::filesystem::path& root, const dannan::status::ScopedLogger& logger) {
  std::error_code error;
  std::filesystem::remove(root / "claims.current", error);
  std::filesystem::remove(root / "claims.meta", error);
  std::filesystem::remove_all(root / "checkpoints", error);
  if (error) logger.debug("cannot remove retention checkpoint files: " + error.message());
}

std::vector<ObjectId> sorted_unique(std::vector<ObjectId> ids) {
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  return ids;
}

// A release clock as it is journalled: entries with no node or no sequence
// say nothing and are left out.
RetentionClock journalled_clock(const RetentionClock& observed) {
  RetentionClock out;
  for (const auto& [node, sequence] : observed)
    if (node != NodeId{} && sequence) out[node] = sequence;
  return out;
}

}  // namespace

namespace retention_format {

Bytes encode_state(const ObjectState& state) {
  Writer writer;
  for (const auto* side : {&state.adds, &state.removed}) {
    if (side->size() > UINT16_MAX) throw std::runtime_error("too many retention clocks for one object");
    writer.u16(static_cast<uint16_t>(side->size()));
    for (const auto& [origin, sequence] : *side) {
      writer.fixed(origin.bytes);
      writer.u64(sequence);
    }
  }
  if (state.put_again_ms) writer.u64(state.put_again_ms);
  auto record = writer.take();
  if (record.size() > ObjectTrie::value_max) throw std::runtime_error("too many retention clocks for one object");
  return record;
}

ObjectState decode_state(std::span<const uint8_t> bytes) {
  ObjectState state;
  Reader reader(bytes);
  for (auto* side : {&state.adds, &state.removed}) {
    const auto count = reader.u16();
    for (uint16_t i = 0; i < count; ++i) {
      NodeId origin{reader.fixed<16>()};
      const auto sequence = reader.u64();
      if (origin == NodeId{} || !sequence || !side->emplace(origin, sequence).second) throw DecodeError("bad retention record clock");
    }
  }
  if (reader.remaining()) {
    state.put_again_ms = reader.u64();
    if (!state.put_again_ms) throw DecodeError("bad retention record put again time");
  }
  reader.finish();
  return state;
}

bool claimed(std::span<const uint8_t> record) noexcept { return record.size() >= 2 && (record[0] != 0 || record[1] != 0); }

Bytes encode_add(RetentionClass type, const RetentionDot& dot, std::span<const ObjectId> ids) {
  Writer writer;
  writer.u8(op_add);
  writer.u8(static_cast<uint8_t>(type));
  writer.fixed(dot.origin.bytes);
  writer.u64(dot.sequence);
  writer.u32(static_cast<uint32_t>(ids.size()));
  for (const auto& id : ids) writer.fixed(id.bytes);
  return writer.take();
}

Bytes encode_release(RetentionClass type, const RetentionClock& clock, std::span<const ObjectId> ids) {
  Writer writer;
  writer.u8(op_release);
  writer.u8(static_cast<uint8_t>(type));
  writer.u32(static_cast<uint32_t>(clock.size()));
  for (const auto& [node, sequence] : clock) {
    writer.fixed(node.bytes);
    writer.u64(sequence);
  }
  writer.u32(static_cast<uint32_t>(ids.size()));
  for (const auto& id : ids) writer.fixed(id.bytes);
  return writer.take();
}

Bytes encode_prune(RetentionClass type, std::span<const ObjectId> ids) {
  Writer writer;
  writer.u8(op_prune);
  writer.u8(static_cast<uint8_t>(type));
  writer.u32(static_cast<uint32_t>(ids.size()));
  for (const auto& id : ids) writer.fixed(id.bytes);
  return writer.take();
}

Bytes encode_put_again(RetentionClass type, uint64_t unix_ms, std::span<const ObjectId> ids) {
  Writer writer;
  writer.u8(op_put_again);
  writer.u8(static_cast<uint8_t>(type));
  writer.u64(unix_ms);
  writer.u32(static_cast<uint32_t>(ids.size()));
  for (const auto& id : ids) writer.fixed(id.bytes);
  return writer.take();
}

ObjectId named_key(const ObjectId& id, const contract::SpaceId& space, contract::ClaimKind kind, const NodeId& author) {
  Writer who;
  who.u8(static_cast<uint8_t>(kind));
  who.fixed(author.bytes);
  const auto by_space = dannan::identity::sha256(space.bytes);
  const auto by_author = dannan::identity::sha256(who.data());
  ObjectId key{};
  std::copy_n(id.bytes.begin(), named_object_bytes, key.bytes.begin());
  std::copy_n(by_space.bytes.begin(), 8, key.bytes.begin() + named_object_bytes);
  std::copy_n(by_author.bytes.begin(), 8, key.bytes.begin() + named_space_bytes);
  return key;
}

Bytes encode_named(std::span<const NamedEntry> entries) {
  Writer writer;
  for (const auto& [id, claim] : entries) {
    std::array<uint8_t, 16> rest{};
    std::copy_n(id.bytes.begin() + named_object_bytes, rest.size(), rest.begin());
    writer.fixed(rest);
    writer.fixed(claim.space.bytes);
    writer.u8(static_cast<uint8_t>(claim.kind));
    writer.fixed(claim.author.bytes);
    writer.u64(claim.claimed);
    writer.u64(claim.released);
  }
  auto record = writer.take();
  if (record.size() > ObjectTrie::value_max) throw std::runtime_error("too many claims under one key");
  return record;
}

std::vector<NamedEntry> decode_named(const ObjectId& key, std::span<const uint8_t> bytes) {
  std::vector<NamedEntry> entries;
  Reader reader(bytes);
  do {
    NamedEntry entry;
    entry.id = key;
    const auto rest = reader.fixed<16>();
    std::copy(rest.begin(), rest.end(), entry.id.bytes.begin() + named_object_bytes);
    entry.claim.space.bytes = reader.fixed<32>();
    const auto kind = reader.u8();
    if (!valid_kind(kind)) throw DecodeError("bad kind of retention claim");
    entry.claim.kind = static_cast<contract::ClaimKind>(kind);
    entry.claim.author.bytes = reader.fixed<16>();
    entry.claim.claimed = reader.u64();
    entry.claim.released = reader.u64();
    if (entry.claim.space == contract::SpaceId{} || entry.claim.author == NodeId{} || (!entry.claim.claimed && !entry.claim.released))
      throw DecodeError("bad named retention claim");
    if (!entries.empty() && !(order_of(entries.back()) < order_of(entry))) throw DecodeError("named retention claims out of order");
    entries.push_back(entry);
  } while (reader.remaining());
  reader.finish();
  return entries;
}

Bytes encode_claim_named(RetentionClass type, const contract::NamedClaim& claim, std::span<const ObjectId> ids) {
  Writer writer;
  writer.u8(op_claim_named);
  writer.u8(static_cast<uint8_t>(type));
  writer.fixed(claim.space.bytes);
  writer.u8(static_cast<uint8_t>(claim.kind));
  writer.fixed(claim.author.bytes);
  writer.u64(claim.sequence);
  writer.u32(static_cast<uint32_t>(ids.size()));
  for (const auto& id : ids) writer.fixed(id.bytes);
  return writer.take();
}

Bytes encode_release_named(RetentionClass type, const contract::SpaceMark& mark, std::span<const ObjectId> ids) {
  Writer writer;
  writer.u8(op_release_named);
  writer.u8(static_cast<uint8_t>(type));
  writer.fixed(mark.space.bytes);
  for (const auto* clock : {&mark.commits, &mark.closed_puts}) {
    writer.u32(static_cast<uint32_t>(clock->size()));
    for (const auto& [author, sequence] : *clock) {
      writer.fixed(author.bytes);
      writer.u64(sequence);
    }
  }
  writer.u32(static_cast<uint32_t>(ids.size()));
  for (const auto& id : ids) writer.fixed(id.bytes);
  return writer.take();
}

JournalFrame decode_frame(std::span<const uint8_t> plaintext) {
  Reader reader(plaintext);
  JournalFrame frame;
  frame.op = reader.u8();
  const auto raw_class = reader.u8();
  if (!valid_class(raw_class)) throw DecodeError("bad retention object class");
  frame.type = static_cast<RetentionClass>(raw_class);
  const auto read_ids = [&](const char* what) {
    const auto count = reader.u32();
    if (count > 1'000'000) throw DecodeError(std::string("too many retention ") + what + " objects");
    std::vector<ObjectId> ids;
    ids.reserve(count);
    for (uint32_t i = 0; i < count; ++i) ids.push_back(ObjectId{reader.fixed<32>()});
    reader.finish();
    frame.ids = sorted_unique(std::move(ids));
  };
  const auto read_clock = [&] {
    const auto count = reader.u32();
    if (count > 1'000'000) throw DecodeError("too many retention release clocks");
    RetentionClock clock;
    for (uint32_t i = 0; i < count; ++i) {
      NodeId node{reader.fixed<16>()};
      const auto sequence = reader.u64();
      if (node == NodeId{} || !sequence || !clock.emplace(node, sequence).second) throw DecodeError("bad retention release clock");
    }
    return clock;
  };
  switch (frame.op) {
    case op_add:
      frame.dot.origin.bytes = reader.fixed<16>();
      frame.dot.sequence = reader.u64();
      if (frame.dot.origin == NodeId{} || !frame.dot.sequence) throw DecodeError("invalid retention mutation dot");
      read_ids("add");
      break;
    case op_release:
      frame.observed = read_clock();
      read_ids("release");
      break;
    case op_prune:
      read_ids("prune");
      break;
    case op_put_again:
      frame.unix_ms = reader.u64();
      if (!frame.unix_ms) throw DecodeError("bad retention put again time");
      read_ids("put again");
      break;
    case op_claim_named: {
      frame.claim.space.bytes = reader.fixed<32>();
      const auto kind = reader.u8();
      frame.claim.kind = static_cast<contract::ClaimKind>(kind);
      frame.claim.author.bytes = reader.fixed<16>();
      frame.claim.sequence = reader.u64();
      if (frame.claim.space == contract::SpaceId{} || !valid_kind(kind) || frame.claim.author == NodeId{} || !frame.claim.sequence)
        throw DecodeError("bad named retention claim");
      read_ids("claim");
      break;
    }
    case op_release_named:
      frame.mark.space.bytes = reader.fixed<32>();
      if (frame.mark.space == contract::SpaceId{}) throw DecodeError("bad named retention release");
      frame.mark.commits = read_clock();
      frame.mark.closed_puts = read_clock();
      read_ids("release");
      break;
    default:
      throw DecodeError("unknown retention journal operation " + std::to_string(frame.op));
  }
  return frame;
}

bool add_claim(ObjectState& object, const RetentionDot& dot) {
  const auto removed = object.removed.find(dot.origin);
  if (removed != object.removed.end() && removed->second >= dot.sequence) return false;
  auto& current = object.adds[dot.origin];
  if (current >= dot.sequence) return false;
  current = dot.sequence;
  return true;
}

bool release_claims(ObjectState& object, const RetentionClock& observed) {
  bool changed = false;
  // Only an add the clock dominates goes: a later one, or one from an
  // origin the clock has not seen, stays. The record remembers the clock for
  // those origins alone: the clock names every author the space ever had, and
  // a record that kept them all would grow with them until it fitted nowhere.
  for (auto add = object.adds.begin(); add != object.adds.end();) {
    const auto seen = observed.find(add->first);
    if (seen == observed.end() || seen->second < add->second) {
      ++add;
      continue;
    }
    object.removed[add->first] = seen->second;
    add = object.adds.erase(add);
    changed = true;
  }
  for (auto& [origin, sequence] : object.removed) {
    const auto seen = observed.find(origin);
    if (seen == observed.end() || seen->second <= sequence) continue;
    sequence = seen->second;
    changed = true;
  }
  return changed;
}

Claiming add_named_claim(std::vector<NamedEntry>& entries, const ObjectId& id, const contract::NamedClaim& claim) {
  NamedEntry wanted{id, {claim.space, claim.kind, claim.author, 0, 0}};
  auto at = std::lower_bound(entries.begin(), entries.end(), wanted, [](const auto& a, const auto& b) { return order_of(a) < order_of(b); });
  if (at == entries.end() || order_of(*at) != order_of(wanted)) at = entries.insert(at, wanted);
  if (at->claim.released >= claim.sequence) return Claiming::refused;
  if (at->claim.claimed >= claim.sequence) return Claiming::held;
  at->claim.claimed = claim.sequence;
  return Claiming::made;
}

std::optional<uint64_t> release_named_claim(contract::NamedClaimState& claim, const contract::SpaceMark& mark) {
  if (claim.space != mark.space) return {};
  const auto& clock = claim.kind == contract::ClaimKind::commit ? mark.commits : mark.closed_puts;
  const auto seen = clock.find(claim.author);
  if (seen == clock.end()) return {};
  const bool takes = claim.claimed && claim.claimed <= seen->second;
  // Remembered only of an author whose claim a release took: the mark names every author of the space.
  if (!takes && (!claim.released || claim.released >= seen->second)) return {};
  if (takes) claim.claimed = 0;
  claim.released = std::max(claim.released, seen->second);
  return seen->second;
}

}  // namespace retention_format

namespace {

// The records of a trie in key order from after a key, a page at a time: small first, for a caller
// that wants only a few.
class Pages {
 public:
  Pages(const ObjectTrie& trie, std::optional<ObjectId> after) : _trie(trie), _after(std::move(after)) {}
  // The record it stands at; none at the end. Stays until take().
  const ObjectTrie::Record* peek() {
    if (_at == _page.size()) {
      if (_done) return nullptr;
      _page = _trie.next(_after, _size);
      _done = _page.size() < _size;
      _size = std::min(_size * 2, scan_page);
      _at = 0;
      if (_page.empty()) return nullptr;
      _after = _page.back().first;
    }
    return &_page[_at];
  }
  void take() { ++_at; }

 private:
  const ObjectTrie& _trie;
  std::optional<ObjectId> _after;
  std::vector<ObjectTrie::Record> _page;
  size_t _at = 0;
  size_t _size = 16;
  bool _done = false;
};

ObjectTrie::Prefix prefix_of(const ObjectId& id, uint8_t length) {
  ObjectTrie::Prefix prefix;
  std::copy_n(id.bytes.begin(), length, prefix.bytes.begin());
  prefix.length = length;
  return prefix;
}

// The greatest key before every key the prefix covers; none when it covers the first.
std::optional<ObjectId> before(const ObjectTrie::Prefix& prefix) {
  ObjectId key{};
  key.bytes = prefix.bytes;
  for (size_t at = key.bytes.size(); at-- > 0;)
    if (key.bytes[at]-- != 0) return key;
  return {};
}

// Each record the prefix covers, in key order, until `visit` returns false.
void visit_named(const ObjectTrie& named, const ObjectTrie::Prefix& prefix, const std::function<bool(const ObjectId& key, std::vector<NamedEntry>)>& visit) {
  Pages pages(named, before(prefix));
  for (const auto* record = pages.peek(); record && prefix.covers(record->first); pages.take(), record = pages.peek())
    if (!visit(record->first, retention_format::decode_named(record->first, record->second))) return;
}

// Runs of ids whose first bytes, and so whose records, are the same. The ids are sorted.
void for_each_run(std::span<const ObjectId> ids, const std::function<void(std::span<const ObjectId>)>& visit) {
  for (size_t begin = 0; begin < ids.size();) {
    const auto prefix = prefix_of(ids[begin], retention_format::named_object_bytes);
    auto end = begin + 1;
    while (end < ids.size() && prefix.covers(ids[end])) ++end;
    visit(ids.subspan(begin, end - begin));
    begin = end;
  }
}

bool holds(std::span<const ObjectId> sorted, const ObjectId& id) { return std::binary_search(sorted.begin(), sorted.end(), id); }

ObjectTrie::Change change_to(const ObjectId& key, const std::vector<NamedEntry>& entries) {
  if (entries.empty()) return {key, std::nullopt};
  return {key, retention_format::encode_named(entries)};
}

// Every object with a record of either kind, once, in id order.
class ClaimWalk {
 public:
  struct Step {
    ObjectId id;
    bool claimed = false;
  };
  ClaimWalk(const ObjectTrie& plain, const ObjectTrie& named, const std::optional<ObjectId>& after)
      : _plain(plain, after), _named(named, after ? before(prefix_of(*after, retention_format::named_object_bytes)) : std::nullopt), _after(after) {}
  std::optional<Step> next() {
    fill();
    const auto* plain = _plain.peek();
    const bool named = _at < _run.size();
    if (!plain && !named) return {};
    Step step;
    step.id = !plain ? _run[_at].id : !named ? plain->first : std::min(plain->first, _run[_at].id);
    if (named && _run[_at].id == step.id) step.claimed = _run[_at++].claimed;
    if (plain && plain->first == step.id) {
      step.claimed = step.claimed || retention_format::claimed(plain->second);
      _plain.take();
    }
    return step;
  }

 private:
  // The next ids whose first bytes are the same: their records come in the order of their spaces, not of the ids.
  void fill() {
    while (_at == _run.size()) {
      _run.clear();
      _at = 0;
      const auto* record = _named.peek();
      if (!record) return;
      const auto prefix = prefix_of(record->first, retention_format::named_object_bytes);
      std::map<ObjectId, bool> found;
      for (; record && prefix.covers(record->first); _named.take(), record = _named.peek())
        for (const auto& entry : retention_format::decode_named(record->first, record->second)) {
          auto& claimed = found[entry.id];
          claimed = claimed || entry.claim.claimed != 0;
        }
      for (const auto& [id, claimed] : found)
        if (!_after || *_after < id) _run.push_back({id, claimed});
    }
  }

  Pages _plain;
  Pages _named;
  const std::optional<ObjectId> _after;
  std::vector<Step> _run;
  size_t _at = 0;
};

// A mark in parts whose frames each fit beside their ids.
std::vector<contract::SpaceMark> mark_parts(const contract::SpaceMark& mark) {
  std::vector<contract::SpaceMark> parts;
  size_t held = 0;
  const auto part = [&]() -> contract::SpaceMark& {
    if (parts.empty() || held == mark_entries_per_frame) {
      parts.push_back({mark.space, {}, {}});
      held = 0;
    }
    ++held;
    return parts.back();
  };
  for (const auto& [author, sequence] : mark.commits) part().commits.emplace(author, sequence);
  for (const auto& [author, sequence] : mark.closed_puts) part().closed_puts.emplace(author, sequence);
  return parts;
}

}  // namespace

RetentionStore::RetentionStore(const std::filesystem::path& state, std::shared_ptr<const domain::StorageKey> key, dannan::status::ScopedLogger logger,
                               dannan::storage::FileSystem& files, size_t cache_bytes, JournalRead read, JournalSync sync)
    : _root(state / "retention"),
      _key(std::move(key)),
      _logger(std::move(logger)),
      _files(files),
      _journal(_root / "claims.log", _key, retention_format::journal_aad, retention_format::max_journal_frame, _logger, _files, read, std::move(sync)) {
  if (!_key) throw std::invalid_argument("a retention store needs a key");
  std::filesystem::create_directories(_root);
  load(cache_bytes, read);
}

RetentionStore::ClassLedger& RetentionStore::class_for(RetentionClass type) { return type == RetentionClass::data ? _data : _control; }

const RetentionStore::ClassLedger& RetentionStore::class_for(RetentionClass type) const { return type == RetentionClass::data ? _data : _control; }

size_t RetentionStore::install_locked(RetentionClass type, const std::vector<ObjectTrie::Change>& changes) {
  _changed += changes.size();
  class_for(type).trie->install(changes);
  return changes.size();
}

std::vector<ObjectTrie::Change> RetentionStore::add_changes_locked(RetentionClass type, const RetentionDot& dot, std::vector<ObjectId> ids) const {
  if (dot.origin == NodeId{} || !dot.sequence) throw DecodeError("invalid retention mutation dot");
  const auto& trie = *class_for(type).trie;
  std::vector<ObjectTrie::Change> changes;
  for (const auto& id : sorted_unique(std::move(ids))) {
    const auto record = trie.get(id);
    auto object = record ? retention_format::decode_state(*record) : ObjectState{};
    if (add_claim(object, dot)) changes.push_back({id, retention_format::encode_state(object)});
  }
  return changes;
}

std::vector<ObjectTrie::Change> RetentionStore::release_changes_locked(RetentionClass type, const RetentionClock& observed, std::vector<ObjectId> ids) const {
  const auto& trie = *class_for(type).trie;
  std::vector<ObjectTrie::Change> changes;
  for (const auto& id : sorted_unique(std::move(ids))) {
    const auto record = trie.get(id);
    if (!record) continue;
    auto object = retention_format::decode_state(*record);
    if (retention_format::release_claims(object, observed)) changes.push_back({id, retention_format::encode_state(object)});
  }
  return changes;
}

std::vector<ObjectTrie::Change> RetentionStore::prune_changes_locked(RetentionClass type, std::vector<ObjectId> ids) const {
  const auto& trie = *class_for(type).trie;
  std::vector<ObjectTrie::Change> changes;
  for (const auto& id : sorted_unique(std::move(ids))) {
    const auto record = trie.get(id);
    if (record && !retention_format::claimed(*record)) changes.push_back({id, std::nullopt});
  }
  return changes;
}

std::vector<ObjectTrie::Change> RetentionStore::put_again_changes_locked(RetentionClass type, uint64_t unix_ms, std::vector<ObjectId> ids) const {
  const auto& trie = *class_for(type).trie;
  std::vector<ObjectTrie::Change> changes;
  for (const auto& id : sorted_unique(std::move(ids))) {
    const auto record = trie.get(id);
    auto object = record ? retention_format::decode_state(*record) : ObjectState{};
    if (object.put_again_ms >= unix_ms) continue;
    object.put_again_ms = unix_ms;
    changes.push_back({id, retention_format::encode_state(object)});
  }
  return changes;
}

RetentionStore::NamedRelease RetentionStore::release_named_changes_locked(RetentionClass type, const contract::SpaceMark& mark,
                                                                          std::span<const ObjectId> ids) const {
  NamedRelease out;
  out.used.space = mark.space;
  const auto& named = *class_for(type).named;
  for_each_run(ids, [&](std::span<const ObjectId> run) {
    std::set<ObjectId> changed;
    // Every kind and author gives the same first bytes, which are all the walk goes by.
    const auto key = retention_format::named_key(run.front(), mark.space, contract::ClaimKind::commit, NodeId{});
    visit_named(named, prefix_of(key, retention_format::named_space_bytes), [&](const ObjectId& at, std::vector<NamedEntry> entries) {
      bool any = false;
      for (auto& [id, claim] : entries) {
        if (!holds(run, id)) continue;
        const auto seen = retention_format::release_named_claim(claim, mark);
        if (!seen) continue;
        (claim.kind == contract::ClaimKind::commit ? out.used.commits : out.used.closed_puts)[claim.author] = *seen;
        changed.insert(id);
        any = true;
      }
      if (any) out.changes.push_back(change_to(at, entries));
      return true;
    });
    out.objects += changed.size();
  });
  return out;
}

std::vector<ObjectTrie::Change> RetentionStore::prune_named_changes_locked(RetentionClass type, std::span<const ObjectId> ids) const {
  std::vector<ObjectTrie::Change> changes;
  const auto& named = *class_for(type).named;
  for_each_run(ids, [&](std::span<const ObjectId> run) {
    visit_named(named, prefix_of(run.front(), retention_format::named_object_bytes), [&](const ObjectId& at, std::vector<NamedEntry> entries) {
      if (std::erase_if(entries, [&](const NamedEntry& entry) { return !entry.claim.claimed && holds(run, entry.id); }))
        changes.push_back(change_to(at, entries));
      return true;
    });
  });
  return changes;
}

bool RetentionStore::retained_locked(RetentionClass type, const ObjectId& id) const {
  const auto& ledger = class_for(type);
  const auto record = ledger.trie->get(id);
  if (record && retention_format::claimed(*record)) return true;
  bool found = false;
  visit_named(*ledger.named, prefix_of(id, retention_format::named_object_bytes), [&](const ObjectId&, const std::vector<NamedEntry>& entries) {
    found = std::any_of(entries.begin(), entries.end(), [&](const NamedEntry& entry) { return entry.id == id && entry.claim.claimed; });
    return !found;
  });
  return found;
}

void RetentionStore::install_named_locked(RetentionClass type, const std::vector<ObjectTrie::Change>& changes) {
  _changed += changes.size();
  class_for(type).named->install(changes);
}

void RetentionStore::checkpoint_locked() {
  _data.trie->checkpoint();
  _control.trie->checkpoint();
  _data.named->checkpoint();
  _control.named->checkpoint();
  _unsynced = false;
  // The tries are durable; replaying the old journal over them would be
  // idempotent had this not happened.
  _journal.reset();
  _changed = 0;
  remove_reserved_checkpoint_files(_root, _logger);
}

void RetentionStore::checkpoint_if_due_locked() {
  if (_changed >= checkpoint_changed || _journal.bytes() >= checkpoint_journal_bytes) checkpoint_locked();
}

void RetentionStore::scan_locked(const ObjectTrie& trie, std::optional<ObjectId>& cursor, size_t limit,
                                 const std::function<bool(const ObjectId&, std::span<const uint8_t>)>& visit) const {
  std::optional<ObjectId> start;
  std::optional<ObjectId> after = cursor;
  bool wrapped = false;
  size_t visited = 0;
  while (visited < limit) {
    const auto page = trie.next(after, std::min(scan_page, limit - visited));
    if (page.empty()) {
      if (wrapped || !after) return;
      wrapped = true;
      after.reset();
      continue;
    }
    for (const auto& [id, record] : page) {
      if (wrapped && start && !(id < *start)) return;
      if (!start) start = id;
      ++visited;
      cursor = id;
      after = id;
      if (!visit(id, record)) return;
    }
  }
}

void RetentionStore::create_locked() {
  // As Macha's first start of the tries, with nothing to move into them: the
  // tries begin empty and the journal written since is replayed over them.
  _data.trie->replace_all({});
  _control.trie->replace_all({});
  _data.named->replace_all({});
  _control.named->replace_all({});
  dannan::identity::durable_replace_file(_root / "ledger", ledger_marker, _files);
  // Macha's line (retention.cpp:398 at 98b816d), whose checkpoint here is always empty.
  _logger.info("retention claims moved into the ledger data=0 control=0");
}

void RetentionStore::load_journal_locked() {
  // A frame here has opened under the node-local key, so it is no crash's
  // tear: one this version cannot read refuses the open, since dropping it
  // and every later claim would let GC delete what is claimed (discipline 3).
  const auto apply = [&](std::span<const uint8_t> plaintext) DANNAN_REQUIRES(_mutex) {
    const auto frame = retention_format::decode_frame(plaintext);
    const auto type = frame.type;
    switch (frame.op) {
      case retention_format::op_add:
        (void)install_locked(type, add_changes_locked(type, frame.dot, frame.ids));
        break;
      case retention_format::op_release:
        (void)install_locked(type, release_changes_locked(type, frame.observed, frame.ids));
        break;
      case retention_format::op_prune:
        (void)install_locked(type, prune_changes_locked(type, frame.ids));
        install_named_locked(type, prune_named_changes_locked(type, frame.ids));
        break;
      case retention_format::op_put_again:
        (void)install_locked(type, put_again_changes_locked(type, frame.unix_ms, frame.ids));
        break;
      case retention_format::op_claim_named: {
        const auto& claim = frame.claim;
        std::map<ObjectId, std::vector<NamedEntry>> touched;
        for (const auto& id : frame.ids) {
          const auto key = retention_format::named_key(id, claim.space, claim.kind, claim.author);
          auto found = touched.find(key);
          if (found == touched.end()) {
            const auto record = class_for(type).named->get(key);
            found = touched.emplace(key, record ? retention_format::decode_named(key, *record) : std::vector<NamedEntry>{}).first;
          }
          (void)retention_format::add_named_claim(found->second, id, claim);
        }
        std::vector<ObjectTrie::Change> changes;
        for (const auto& [key, entries] : touched) changes.push_back(change_to(key, entries));
        install_named_locked(type, changes);
        break;
      }
      case retention_format::op_release_named:
        install_named_locked(type, release_named_changes_locked(type, frame.mark, frame.ids).changes);
        break;
      default:
        throw DecodeError("a retention journal operation is read and not applied");
    }
  };
  (void)_journal.replay(
      [&](std::span<const uint8_t> plaintext) DANNAN_REQUIRES(_mutex) {
        try {
          apply(plaintext);
        } catch (const std::exception& error) {
          throw SealedJournal::Refused(error.what());
        }
      },
      retention_format::max_read_frame, "retention journal");
}

void RetentionStore::load(size_t cache_bytes, const JournalRead& read) {
  Lock lock(_mutex);
  const bool marked = std::filesystem::exists(_root / "ledger");
  if (!marked && retention_holds_unmoved_checkpoint(_root))
    throw std::runtime_error("retention claims at " + _root.string() +
                             " are in a checkpoint from before the claims ledger (claims.meta or claims.current), which Dagda does not read");
  std::string marker;
  if (marked) {
    std::ifstream in(_root / "ledger", std::ios::binary);
    marker.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (marker != ledger_marker && marker != ledger_marker_no_spaces)
      throw std::runtime_error("the ledger marker at " + _root.string() + " is of no version Dagda knows");
    // An open makes a trie that is missing, and claims read as none would let a sweep take what they keep.
    std::vector<const char*> tries{"ledger-data", "ledger-control"};
    if (marker == ledger_marker) tries.insert(tries.end(), {"ledger-data-named", "ledger-control-named"});
    for (const auto* name : tries)
      if (!std::filesystem::is_directory(_root / name))
        throw std::runtime_error("retention claims at " + _root.string() + " have no " + name + "; Dagda will not read them as none");
  }
  // Three quarters to DATA's two, each class's shared evenly.
  ObjectTrie::Options data_options;
  data_options.cache_bytes = (cache_bytes - cache_bytes / 4) / 2;
  ObjectTrie::Options control_options;
  control_options.cache_bytes = cache_bytes / 8;
  _data.trie = std::make_unique<ObjectTrie>(_root / "ledger-data", _key, data_options, _logger, _files, read);
  _control.trie = std::make_unique<ObjectTrie>(_root / "ledger-control", _key, control_options, _logger, _files, read);
  _data.named = std::make_unique<ObjectTrie>(_root / "ledger-data-named", _key, data_options, _logger, _files, read);
  _control.named = std::make_unique<ObjectTrie>(_root / "ledger-control-named", _key, control_options, _logger, _files, read);
  const bool named_empty = _data.named->next(std::nullopt, 1).empty() && _control.named->next(std::nullopt, 1).empty();
  if (!marked) {
    // Tries holding claims under no marker: Macha rebuilt both empty and
    // replayed the journal, losing every checkpointed claim
    // (retention.cpp:383-400 at develop), and GC could then remove what
    // someone still needs. Refused instead (the maintainer, 2026-11-04; discipline 3):
    // the operator restores the marker or says the claims may go.
    if (!named_empty || !_data.trie->next(std::nullopt, 1).empty() || !_control.trie->next(std::nullopt, 1).empty())
      throw std::runtime_error("retention claims at " + _root.string() + " hold claims but no ledger marker; Dagda will not rebuild them empty");
    create_locked();
  } else if (marker == ledger_marker_no_spaces) {
    // The marker last: until then the open is made again from the start.
    if (!named_empty) throw std::runtime_error("retention claims at " + _root.string() + " name spaces under a marker from before they did");
    _data.named->replace_all({});
    _control.named->replace_all({});
    dannan::identity::durable_replace_file(_root / "ledger", ledger_marker, _files);
  }
  load_journal_locked();
  checkpoint_if_due_locked();
}

void RetentionStore::retain(RetentionClass type, const ObjectId& id, const RetentionDot& dot) { retain_batch(type, std::vector<ObjectId>{id}, dot); }

void RetentionStore::retain_batch(RetentionClass type, const std::vector<ObjectId>& input, const RetentionDot& dot) {
  if (input.empty()) return;
  if (dot.origin == NodeId{} || !dot.sequence) throw std::invalid_argument("invalid retention mutation dot");
  const auto ids = sorted_unique(input);

  Lock lock(_mutex);
  for (size_t begin = 0; begin < ids.size(); begin += retain_ids_per_frame) {
    const auto end = std::min(ids.size(), begin + retain_ids_per_frame);
    const std::span<const ObjectId> part(ids.data() + begin, end - begin);
    // Worked out before it is journalled: a frame that cannot be applied
    // would refuse the next open.
    const auto changes = add_changes_locked(type, dot, std::vector<ObjectId>(part.begin(), part.end()));
    _journal.append(retention_format::encode_add(type, dot, part));
    (void)install_locked(type, changes);
    checkpoint_if_due_locked();
  }
}

void RetentionStore::retain_dots(RetentionClass type, const std::map<RetentionDot, std::vector<ObjectId>>& by_dot) {
  struct Touched {
    ObjectState object;
    bool changed = false;
  };
  Lock lock(_mutex);
  const auto& trie = *class_for(type).trie;
  std::map<ObjectId, Touched> touched;
  std::vector<Bytes> frames;
  for (const auto& [dot, claimed] : by_dot) {
    if (dot.origin == NodeId{} || !dot.sequence) throw std::invalid_argument("invalid retention mutation dot");
    std::vector<ObjectId> fresh;
    for (const auto& id : sorted_unique(claimed)) {
      auto found = touched.find(id);
      if (found == touched.end()) {
        const auto record = trie.get(id);
        found = touched.emplace(id, Touched{record ? retention_format::decode_state(*record) : ObjectState{}}).first;
      }
      if (!add_claim(found->second.object, dot)) continue;
      found->second.changed = true;
      fresh.push_back(id);
    }
    for (size_t begin = 0; begin < fresh.size(); begin += retain_ids_per_frame) {
      const auto count = std::min<size_t>(fresh.size() - begin, retain_ids_per_frame);
      frames.push_back(retention_format::encode_add(type, dot, std::span<const ObjectId>(fresh).subspan(begin, count)));
    }
  }
  if (frames.empty()) return;
  // Worked out before any is journalled, as retain_batch's are.
  std::vector<ObjectTrie::Change> changes;
  for (const auto& [id, entry] : touched)
    if (entry.changed) changes.push_back({id, retention_format::encode_state(entry.object)});
  for (const auto& frame : frames) (void)_journal.append_unsynced(frame);
  _journal.sync();
  (void)install_locked(type, changes);
  checkpoint_if_due_locked();
}

bool RetentionStore::retained(RetentionClass type, const ObjectId& id) const {
  Lock lock(_mutex);
  return retained_locked(type, id);
}

bool RetentionStore::released(RetentionClass type, const ObjectId& id) const {
  Lock lock(_mutex);
  if (retained_locked(type, id)) return false;
  const auto& ledger = class_for(type);
  if (const auto record = ledger.trie->get(id); record && !retention_format::decode_state(*record).removed.empty()) return true;
  bool released = false;
  visit_named(*ledger.named, prefix_of(id, retention_format::named_object_bytes), [&](const ObjectId&, const std::vector<NamedEntry>& entries) {
    released = std::any_of(entries.begin(), entries.end(), [&](const NamedEntry& entry) { return entry.id == id && entry.claim.released; });
    return !released;
  });
  return released;
}

RetentionStore::Claims RetentionStore::claims(RetentionClass type, const ObjectId& id) const {
  Lock lock(_mutex);
  const auto record = class_for(type).trie->get(id);
  if (!record) return {};
  auto object = retention_format::decode_state(*record);
  return {std::move(object.adds), std::move(object.removed), object.put_again_ms};
}

bool RetentionStore::put_again(RetentionClass type, const ObjectId& id, uint64_t unix_ms) {
  if (!unix_ms) throw std::invalid_argument("a put again needs a time");
  Lock lock(_mutex);
  const auto& ledger = class_for(type);
  bool known = ledger.trie->get(id).has_value();
  if (!known)
    visit_named(*ledger.named, prefix_of(id, retention_format::named_object_bytes), [&](const ObjectId&, const std::vector<NamedEntry>& entries) {
      known = std::any_of(entries.begin(), entries.end(), [&](const NamedEntry& entry) { return entry.id == id; });
      return !known;
    });
  if (!known) return false;
  const auto changes = put_again_changes_locked(type, unix_ms, {id});
  if (changes.empty()) return false;
  _journal.append(retention_format::encode_put_again(type, unix_ms, std::span<const ObjectId>(&id, 1)));
  (void)install_locked(type, changes);
  checkpoint_if_due_locked();
  return true;
}

std::vector<ObjectId> RetentionStore::retained_ids(RetentionClass type) const {
  Lock lock(_mutex);
  std::vector<ObjectId> ids;
  const auto& ledger = class_for(type);
  ClaimWalk walk(*ledger.trie, *ledger.named, std::nullopt);
  while (const auto step = walk.next())
    if (step->claimed) ids.push_back(step->id);
  return ids;
}

std::optional<ObjectId> RetentionStore::next_retained(RetentionClass type, std::optional<ObjectId>& cursor, bool& complete) const {
  Lock lock(_mutex);
  const auto& ledger = class_for(type);
  ClaimWalk walk(*ledger.trie, *ledger.named, cursor);
  while (const auto step = walk.next()) {
    if (!step->claimed) continue;
    cursor = step->id;
    complete = false;
    return step->id;
  }
  complete = true;
  cursor.reset();
  return {};
}

size_t RetentionStore::release_unreferenced(RetentionClass type, const contract::IdLookup& live, const RetentionClock& observed, size_t operation_budget) {
  if (!operation_budget || observed.empty()) return 0;
  const auto encoded_clock = journalled_clock(observed);
  if (encoded_clock.empty()) return 0;

  Lock lock(_mutex);
  auto& ledger = class_for(type);
  if (ledger.trie->size() == 0) {
    ledger.release_after.reset();
    return 0;
  }
  // A bounded stretch of claims from where the last call stopped: commits
  // take this lock for their own claims, and nearly every claim is live, so
  // a call that looked at them all would hold it for the whole store.
  std::vector<ObjectId> candidates;
  candidates.reserve(operation_budget);
  scan_locked(*ledger.trie, ledger.release_after, std::max<size_t>(operation_budget * 128, 8192), [&](const ObjectId& id, std::span<const uint8_t> record) {
    if (retention_format::claimed(record) && !live.contains(id)) candidates.push_back(id);
    return candidates.size() < operation_budget;
  });
  if (candidates.empty()) return 0;

  // In frames, as release_observed: one frame holds at most 4 MiB, and a
  // budget is any size.
  size_t released = 0;
  for (size_t begin = 0; begin < candidates.size(); begin += retain_ids_per_frame) {
    const auto end = std::min(candidates.size(), begin + retain_ids_per_frame);
    std::vector<ObjectId> part(candidates.begin() + static_cast<std::ptrdiff_t>(begin), candidates.begin() + static_cast<std::ptrdiff_t>(end));
    const auto changes = release_changes_locked(type, encoded_clock, part);
    if (changes.empty()) continue;
    _journal.append(retention_format::encode_release(type, encoded_clock, part));
    released += install_locked(type, changes);
    checkpoint_if_due_locked();
  }
  return released;
}

size_t RetentionStore::release_observed(RetentionClass type, const std::vector<ObjectId>& input, const RetentionClock& observed) {
  const auto encoded_clock = journalled_clock(observed);
  if (encoded_clock.empty() || input.empty()) return 0;
  const auto ids = sorted_unique(input);
  // The collector's release, frame and rule, on the objects named rather
  // than on a walk's stretch.
  Lock lock(_mutex);
  size_t released = 0;
  for (size_t begin = 0; begin < ids.size(); begin += retain_ids_per_frame) {
    const auto end = std::min(ids.size(), begin + retain_ids_per_frame);
    std::vector<ObjectId> part(ids.begin() + static_cast<std::ptrdiff_t>(begin), ids.begin() + static_cast<std::ptrdiff_t>(end));
    const auto changes = release_changes_locked(type, encoded_clock, part);
    if (changes.empty()) continue;
    _journal.append(retention_format::encode_release(type, encoded_clock, part));
    released += install_locked(type, changes);
    checkpoint_if_due_locked();
  }
  return released;
}

std::vector<ObjectId> RetentionStore::retain_named(RetentionClass type, const std::map<contract::NamedClaim, std::vector<ObjectId>>& by_claim) {
  Lock lock(_mutex);
  return retain_named_locked(type, by_claim, false);
}

std::vector<ObjectId> RetentionStore::retain_named_deferred(RetentionClass type, const std::map<contract::NamedClaim, std::vector<ObjectId>>& by_claim) {
  Lock lock(_mutex);
  return retain_named_locked(type, by_claim, true);
}

void RetentionStore::sync_claims() {
  Lock lock(_mutex);
  settle_claims_locked();
}

bool RetentionStore::claims_synced() const {
  Lock lock(_mutex);
  return !_unsynced || (_journal.losses() == _noted_losses && !_journal.unsynced());
}

void RetentionStore::settle_claims_locked() {
  if (!_unsynced) return;
  // A claim whose frame was given up is in the tries alone: no sync of the log brings it back.
  if (_journal.losses() != _noted_losses)
    checkpoint_locked();
  else if (_journal.unsynced())
    _journal.sync();
  _unsynced = false;
}

std::vector<ObjectId> RetentionStore::retain_named_locked(RetentionClass type, const std::map<contract::NamedClaim, std::vector<ObjectId>>& by_claim,
                                                          bool deferred) {
  for (const auto& [claim, ids] : by_claim)
    if (claim.space == contract::SpaceId{} || claim.author == NodeId{} || !claim.sequence || !valid_kind(static_cast<uint8_t>(claim.kind)))
      throw std::invalid_argument("a claim that names its space needs a space, a kind, an author and a sequence");
  struct Touched {
    std::vector<NamedEntry> entries;
    bool changed = false;
  };
  const auto& named = *class_for(type).named;
  std::map<ObjectId, Touched> touched;
  std::vector<Bytes> frames;
  std::vector<ObjectId> refused;
  for (const auto& [claim, claimed] : by_claim) {
    std::vector<ObjectId> fresh;
    for (const auto& id : sorted_unique(claimed)) {
      const auto key = retention_format::named_key(id, claim.space, claim.kind, claim.author);
      auto found = touched.find(key);
      if (found == touched.end()) {
        const auto record = named.get(key);
        found = touched.emplace(key, Touched{record ? retention_format::decode_named(key, *record) : std::vector<NamedEntry>{}}).first;
      }
      switch (add_named_claim(found->second.entries, id, claim)) {
        case Claiming::refused:
          refused.push_back(id);
          break;
        case Claiming::held:
          break;
        case Claiming::made:
          found->second.changed = true;
          fresh.push_back(id);
          break;
      }
    }
    for (size_t begin = 0; begin < fresh.size(); begin += retain_ids_per_frame) {
      const auto count = std::min<size_t>(fresh.size() - begin, retain_ids_per_frame);
      frames.push_back(retention_format::encode_claim_named(type, claim, std::span<const ObjectId>(fresh).subspan(begin, count)));
    }
  }
  refused = sorted_unique(std::move(refused));
  if (frames.empty()) {
    // A claim held already may be one whose sync is still owed.
    if (!deferred) settle_claims_locked();
    return refused;
  }
  // Worked out before any is journalled, as retain_batch's are.
  std::vector<ObjectTrie::Change> changes;
  for (const auto& [key, record] : touched)
    if (record.changed) changes.push_back(change_to(key, record.entries));
  for (const auto& frame : frames) (void)_journal.append_unsynced(frame);
  if (!deferred) {
    _journal.sync();
  } else if (!_unsynced) {
    _unsynced = true;
    _noted_losses = _journal.losses();
  }
  install_named_locked(type, changes);
  if (!deferred) settle_claims_locked();
  checkpoint_if_due_locked();
  return refused;
}

std::vector<contract::NamedClaimState> RetentionStore::named_claims(RetentionClass type, const ObjectId& id) const {
  std::vector<contract::NamedClaimState> out;
  Lock lock(_mutex);
  visit_named(*class_for(type).named, prefix_of(id, retention_format::named_object_bytes), [&](const ObjectId&, const std::vector<NamedEntry>& entries) {
    for (const auto& entry : entries)
      if (entry.id == id) out.push_back(entry.claim);
    return true;
  });
  std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return std::tie(a.space, a.kind, a.author) < std::tie(b.space, b.kind, b.author); });
  return out;
}

size_t RetentionStore::release_named(RetentionClass type, const std::vector<ObjectId>& input, const contract::SpaceMark& observed) {
  if (observed.space == contract::SpaceId{}) throw std::invalid_argument("a release of a space's claims needs the space");
  const contract::SpaceMark mark{observed.space, journalled_clock(observed.commits), journalled_clock(observed.closed_puts)};
  const auto ids = sorted_unique(input);
  Lock lock(_mutex);
  size_t released = 0;
  for (size_t begin = 0; begin < ids.size(); begin += retain_ids_per_frame) {
    const auto part = std::span<const ObjectId>(ids).subspan(begin, std::min(ids.size() - begin, retain_ids_per_frame));
    const auto release = release_named_changes_locked(type, mark, part);
    if (release.changes.empty()) continue;
    // Only what of the mark took or raised something: the whole of it names every author of the space.
    for (const auto& used : mark_parts(release.used)) (void)_journal.append_unsynced(retention_format::encode_release_named(type, used, part));
    _journal.sync();
    install_named_locked(type, release.changes);
    released += release.objects;
    checkpoint_if_due_locked();
  }
  return released;
}

size_t RetentionStore::claim_objects(RetentionClass type) const { return retained_ids(type).size(); }

bool RetentionStore::compact_if_needed(size_t record_threshold) {
  Lock lock(_mutex);
  if (_journal.frames() < record_threshold && _journal.bytes() < journal_compact_bytes) return false;
  checkpoint_locked();
  return true;
}

size_t RetentionStore::prune_unclaimed(RetentionClass type, const std::function<bool(const ObjectId&)>& exists, size_t operation_budget) {
  if (!operation_budget || !exists) return 0;
  // Three steps, so `exists` (which may read a device) runs without the
  // lock: pick the unclaimed records under it, ask the store without it, then
  // journal and erase under it only what is still unclaimed.
  std::vector<ObjectId> unclaimed;
  {
    Lock lock(_mutex);
    auto& ledger = class_for(type);
    scan_locked(*ledger.trie, ledger.prune_after, operation_budget, [&](const ObjectId& id, std::span<const uint8_t> record) {
      if (!retention_format::claimed(record)) unclaimed.push_back(id);
      return true;
    });
    scan_locked(*ledger.named, ledger.named_prune_after, operation_budget, [&](const ObjectId& key, std::span<const uint8_t> record) {
      for (const auto& entry : retention_format::decode_named(key, record))
        if (!entry.claim.claimed) unclaimed.push_back(entry.id);
      return true;
    });
    // A record with no claim says nothing of the object's others.
    unclaimed = sorted_unique(std::move(unclaimed));
    std::erase_if(unclaimed, [&](const ObjectId& id) DANNAN_REQUIRES(_mutex) { return retained_locked(type, id); });
  }

  std::erase_if(unclaimed, [&](const ObjectId& id) { return exists(id); });
  if (unclaimed.empty()) return 0;

  Lock lock(_mutex);
  std::erase_if(unclaimed, [&](const ObjectId& id) DANNAN_REQUIRES(_mutex) { return retained_locked(type, id); });
  size_t removed = 0;
  for (size_t begin = 0; begin < unclaimed.size(); begin += retain_ids_per_frame) {
    const auto end = std::min(unclaimed.size(), begin + retain_ids_per_frame);
    const std::vector<ObjectId> part(unclaimed.begin() + static_cast<std::ptrdiff_t>(begin), unclaimed.begin() + static_cast<std::ptrdiff_t>(end));
    const auto plain = prune_changes_locked(type, part);
    const auto named = prune_named_changes_locked(type, part);
    if (plain.empty() && named.empty()) continue;
    _journal.append(retention_format::encode_prune(type, part));
    (void)install_locked(type, plain);
    install_named_locked(type, named);
    removed += part.size();
    checkpoint_if_due_locked();
  }
  return removed;
}

}  // namespace dagda::ledger
