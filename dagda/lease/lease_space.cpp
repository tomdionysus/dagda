//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/lease/lease_space.h"

#include <algorithm>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

#include "dagda/heads/sealed_file.h"

namespace dagda::lease {

using dannan::net::DecodeError;
using dannan::net::Reader;
using dannan::net::Writer;
using heads::Bytes;
using heads::HeadClock;
using heads::Magic;
using heads::State;

namespace {

constexpr Magic head_magic{'D', 'G', 'L', 'S', 'H', 'E', 'D', '1'};
constexpr Magic delta_magic{'D', 'G', 'L', 'S', 'D', 'L', 'T', '1'};
constexpr Magic genesis_payload{'D', 'G', 'L', 'S', 'G', 'E', 'N', '1'};
constexpr Magic lease_seed_magic{'D', 'G', 'L', 'S', 'S', 'E', 'E', 'D'};

const heads::ReplicaMagics& lease_magics() {
  static const heads::ReplicaMagics magics{{'D', 'G', 'L', 'S', 'C', 'H', 'K', '1'}, {'D', 'G', 'L', 'S', 'J', 'N', 'L', '1'},
                                           {'D', 'G', 'L', 'S', 'H', 'S', 'T', '1'}, {'D', 'G', 'L', 'S', 'A', 'C', 'C', '1'},
                                           {'D', 'G', 'L', 'S', 'A', 'U', 'T', '1'}, {'D', 'G', 'L', 'S', 'S', 'A', 'S', '1'}};
  return magics;
}

const LeaseHead& head_cast(const State& state) { return *std::static_pointer_cast<const LeaseHead>(state); }

bool is_magic(Reader& in, const Magic& magic) {
  const auto found = in.view(magic.size());
  return std::equal(found.begin(), found.end(), magic.begin());
}

Bytes encode_head(const LeaseHead& head) {
  if (head.floor == 0) return Bytes(genesis_payload.begin(), genesis_payload.end());
  Writer out;
  out.raw(head_magic);
  out.u32(head.floor);
  heads::encode_clock(out, head.clock);
  heads::encode_merge_parents(out, head.merge_parents);
  head.table.encode(out);
  return out.take();
}

LeaseHead decode_head(std::span<const uint8_t> payload) {
  LeaseHead head;
  if (std::equal(payload.begin(), payload.end(), genesis_payload.begin(), genesis_payload.end())) {
    head.floor = 0;
    return head;
  }
  Reader in(payload);
  if (!is_magic(in, head_magic)) throw DecodeError("bad lease space head");
  head.floor = in.u32();
  if (head.floor == 0) throw DecodeError("bad lease space floor");
  head.clock = heads::decode_clock(in);
  head.merge_parents = heads::decode_merge_parents(in);
  head.table = LeaseTable::decode(in);
  in.finish();
  return head;
}

// What a delta says: the clock's entries that moved, the parents replaced, and the
// records written or erased. A floor never changes in one.
struct LeaseDelta {
  HeadClock clock;
  std::optional<std::vector<heads::Hash256>> merge_parents;
  LeaseTable::Delta table;
};

Bytes encode_delta_bytes(const LeaseDelta& delta) {
  Writer out;
  out.raw(delta_magic);
  heads::encode_clock(out, delta.clock);
  out.u8(delta.merge_parents ? 1 : 0);
  if (delta.merge_parents) heads::encode_merge_parents(out, *delta.merge_parents);
  LeaseTable::encode(out, delta.table);
  return out.take();
}

LeaseDelta decode_delta_bytes(std::span<const uint8_t> bytes) {
  Reader in(bytes);
  if (!is_magic(in, delta_magic)) throw DecodeError("bad lease space delta");
  LeaseDelta delta;
  delta.clock = heads::decode_clock(in);
  const auto parents = in.u8();
  if (parents > 1) throw DecodeError("bad lease space delta parents flag");
  if (parents) delta.merge_parents = heads::decode_merge_parents(in);
  delta.table = LeaseTable::decode_delta(in);
  in.finish();
  return delta;
}

// The delta from `before` to `after`; nothing if a clock goes back or the floor changes.
std::optional<LeaseDelta> head_delta(const LeaseHead& before, const LeaseHead& after) {
  if (before.floor != after.floor) return std::nullopt;
  LeaseDelta delta;
  for (const auto& [author, sequence] : before.clock) {
    const auto found = after.clock.find(author);
    if (found == after.clock.end() || found->second < sequence) return std::nullopt;
  }
  for (const auto& [author, sequence] : after.clock) {
    const auto found = before.clock.find(author);
    if (found == before.clock.end() || found->second != sequence) delta.clock[author] = sequence;
  }
  if (before.merge_parents != after.merge_parents) delta.merge_parents = after.merge_parents;
  delta.table = LeaseTable::diff(before.table, after.table);
  return delta;
}

HeadClock joined_clock(const HeadClock& left, const HeadClock& right) {
  auto out = left;
  for (const auto& [author, sequence] : right) {
    auto& current = out[author];
    current = std::max(current, sequence);
  }
  return out;
}

// ---- The codec --------------------------------------------------------------

class LeaseCodec final : public heads::Codec {
 public:
  Bytes genesis() const override { return Bytes(genesis_payload.begin(), genesis_payload.end()); }
  State decode_full(std::span<const uint8_t> payload) const override { return std::make_shared<const LeaseHead>(decode_head(payload)); }
  Bytes encode_full(const State& state) const override { return encode_head(head_cast(state)); }

  std::optional<Bytes> encode_delta(const State& before, const State& after) const override {
    const auto delta = head_delta(head_cast(before), head_cast(after));
    if (!delta) return std::nullopt;
    return encode_delta_bytes(*delta);
  }

  void check_delta(std::span<const uint8_t> delta) const override { (void)decode_delta_bytes(delta); }

  State apply_delta(const State& parent, std::span<const uint8_t> bytes, heads::TreeNodeStore* tree) const override {
    (void)tree;
    const auto delta = decode_delta_bytes(bytes);
    auto next = std::make_shared<LeaseHead>(head_cast(parent));
    for (const auto& [author, sequence] : delta.clock) next->clock[author] = sequence;
    if (delta.merge_parents) next->merge_parents = *delta.merge_parents;
    next->table.apply(delta.table);
    return next;
  }

  Bytes encode_after_delta(std::span<const uint8_t> delta, const State& state) const override {
    if (heads::form_version(delta, "DGLSDLT") != 1) throw DecodeError("bad lease space delta");
    return encode_head(head_cast(state));
  }

  heads::HeadFields head_fields(const State& state) const override {
    const auto& head = head_cast(state);
    return heads::HeadFields{head.clock, head.merge_parents, head.floor, std::nullopt, {}};
  }

  uint64_t resident_bytes(const State& state) const override {
    const auto& head = head_cast(state);
    uint64_t names = 0;
    for (const auto& [name, entry] : head.table.records()) names += name.size() * 2;
    return sizeof(LeaseHead) + head.clock.size() * 64 + head.merge_parents.size() * 32 + head.table.size() * sizeof(LeaseEntry) * 2 + names;
  }
};

// ---- The merge --------------------------------------------------------------

// Per name, lease::merge of the two entries, and nothing else: no base, no clock of this
// node's, so every reconciler of a pair mints one commit (H8). An absent base is an empty
// one, so a name on one side is kept.
class LeaseMerge final : public heads::Merge {
 public:
  Result merge(const std::optional<State>& base, const heads::MergeHeads& pair) const override {
    (void)base;
    const auto& primary = head_cast(pair.primary_state);
    const auto& secondary = head_cast(pair.secondary_state);
    auto merged = std::make_shared<LeaseHead>();
    merged->floor = std::max(primary.floor, secondary.floor);
    merged->clock = joined_clock(primary.clock, secondary.clock);
    merged->merge_parents = {pair.secondary.hash};
    merged->table = LeaseTable::merge(static_cast<const LeaseTable*>(nullptr), primary.table, secondary.table);
    Result out;
    if (const auto delta = head_delta(primary, *merged)) out.delta = encode_delta_bytes(*delta);
    out.state = std::move(merged);
    return out;
  }
};

// ---- The mutation -----------------------------------------------------------

class LeaseMutation final : public heads::Mutation {
 public:
  LeaseMutation(const State& parent, std::shared_ptr<const LeaseEntry> entry, std::shared_ptr<LeaseJoin> joined)
      : _parent(head_cast(parent)), _next(std::make_shared<LeaseHead>(_parent)), _entry(std::move(entry)), _joined(std::move(joined)) {}

  // The join against this node's parent, before anything is written.
  void edit(const heads::MutationContext& context) override {
    (void)context;
    _next->merge_parents.clear();
    if (!_parent.merge_parents.empty()) _delta.merge_parents = _next->merge_parents;
    const auto* held = _parent.table.find(_entry->name);
    const auto result = held ? LeaseTable::merge(*held, *_entry) : *_entry;
    if (_joined) _joined->entry = result;
    if (held && result == *held) throw JoinChangesNothing("lease " + _entry->name + " already stands at or above the proposal");
    (void)_next->table.join(*_entry);
  }

  // A lease carries its own order: nothing to stamp.
  void stamp(const heads::MutationContext& context) override { (void)context; }

  void advance_clock(const heads::MutationContext& context) override {
    _next->clock[context.dot.author] = context.dot.sequence;
    _delta.clock[context.dot.author] = context.dot.sequence;
    if (context.identity) {
      _next->clock[context.identity->origin] = context.identity->sequence;
      _delta.clock[context.identity->origin] = context.identity->sequence;
    }
  }

  // Tombstones past the retention window, dropped: the merge never drops one.
  void apply(const heads::MutationContext& context) override {
    const auto now_ms = context.now_ns > 0 ? static_cast<uint64_t>(context.now_ns / 1000000) : 0;
    for (const auto& name : _next->table.expired(now_ms))
      if (name != _entry->name) (void)_next->table.erase(name);
    _delta.table = LeaseTable::diff(_parent.table, _next->table);
  }

  State state() const override { return _next; }
  Bytes delta() const override { return encode_delta_bytes(_delta); }

  // A lease names no object.
  heads::Introduced introduced(const heads::MutationContext& context) const override {
    (void)context;
    return {};
  }

 private:
  const LeaseHead _parent;
  std::shared_ptr<LeaseHead> _next;
  const std::shared_ptr<const LeaseEntry> _entry;
  const std::shared_ptr<LeaseJoin> _joined;
  LeaseDelta _delta;
};

}  // namespace

std::optional<Lease> standing_lease(const LeaseEntry& entry) {
  if (!entry.lease) return std::nullopt;
  if (entry.removed_unix_ms != 0 && entry.removed_unix_ms >= entry.lease->since_unix_ms) return std::nullopt;
  return entry.lease;
}

const std::shared_ptr<const heads::Codec>& LeaseSpace::codec() {
  static const std::shared_ptr<const heads::Codec> codec = std::make_shared<const LeaseCodec>();
  return codec;
}

const std::shared_ptr<const heads::Merge>& LeaseSpace::merge() {
  static const std::shared_ptr<const heads::Merge> merge = std::make_shared<const LeaseMerge>();
  return merge;
}

heads::SpaceSpec LeaseSpace::spec(std::string name, heads::Policy policy) {
  heads::SpaceSpec spec;
  spec.name = std::move(name);
  spec.codec = codec();
  spec.merge = merge();
  spec.policy = policy;
  spec.magics = lease_magics();
  spec.seed_magic = lease_seed_magic;
  spec.tree = nullptr;
  // A claim is acknowledged once a majority hold it, so it outlives its holder and the next
  // taker raises its epoch (the maintainer, 2026-11-29).
  spec.majority = true;
  // Of the agreed members, so two sides of a split are never both granted one (the maintainer, 2026-12-21).
  spec.majority_of_members = true;
  // An empty table: every founder builds one commit.
  spec.founding = [](heads::TreeNodeStore& nodes) -> State {
    (void)nodes;
    return std::make_shared<const LeaseHead>();
  };
  return spec;
}

heads::MutationFactory LeaseSpace::join(LeaseEntry entry, std::shared_ptr<LeaseJoin> joined) {
  if (entry.name.empty()) throw std::invalid_argument("a lease name is never empty");
  if (entry.name.size() > max_lease_name) throw std::invalid_argument("lease name past " + std::to_string(max_lease_name) + " bytes");
  auto shared = std::make_shared<const LeaseEntry>(std::move(entry));
  return [shared, joined](const State& parent) -> std::unique_ptr<heads::Mutation> { return std::make_unique<LeaseMutation>(parent, shared, joined); };
}

const LeaseHead& LeaseSpace::head_of(const State& state) { return head_cast(state); }

}  // namespace dagda::lease
