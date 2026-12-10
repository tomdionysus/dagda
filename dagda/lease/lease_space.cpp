//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/lease/lease_space.h"

#include <algorithm>
#include <limits>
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

// The forms written now, and those read and written back as they were (LeaseHead::old_form).
constexpr Magic old_head_magic{'D', 'G', 'L', 'S', 'H', 'E', 'D', '1'};
constexpr Magic old_delta_magic{'D', 'G', 'L', 'S', 'D', 'L', 'T', '1'};
constexpr Magic head_magic{'D', 'G', 'L', 'S', 'H', 'E', 'D', '2'};
constexpr Magic delta_magic{'D', 'G', 'L', 'S', 'D', 'L', 'T', '2'};
constexpr Magic genesis_payload{'D', 'G', 'L', 'S', 'G', 'E', 'N', '1'};
constexpr Magic lease_seed_magic{'D', 'G', 'L', 'S', 'S', 'E', 'E', 'D'};

const heads::ReplicaMagics& lease_magics() {
  static const heads::ReplicaMagics magics{{'D', 'G', 'L', 'S', 'C', 'H', 'K', '1'}, {'D', 'G', 'L', 'S', 'J', 'N', 'L', '1'},
                                           {'D', 'G', 'L', 'S', 'H', 'S', 'T', '1'}, {'D', 'G', 'L', 'S', 'A', 'C', 'C', '1'},
                                           {'D', 'G', 'L', 'S', 'A', 'U', 'T', '1'}, {'D', 'G', 'L', 'S', 'S', 'A', 'S', '1'}};
  return magics;
}

const LeaseHead& head_cast(const State& state) { return *std::static_pointer_cast<const LeaseHead>(state); }

// Whether the form is the old one; throws for neither.
bool read_old_form(Reader& in, const Magic& now, const Magic& old, const char* what) {
  const auto found = in.view(now.size());
  if (std::equal(found.begin(), found.end(), now.begin())) return false;
  if (std::equal(found.begin(), found.end(), old.begin())) return true;
  throw DecodeError(what);
}

// The old form had no dots, so nothing it carries may have one.
template <class Map>
void check_old_entries(const Map& entries) {
  for (const auto& [name, entry] : entries)
    if (entry.dot || entry.passed != 0) throw DecodeError("a dotted lease entry in the form before dots");
}

Bytes encode_head(const LeaseHead& head) {
  if (head.floor == 0) return Bytes(genesis_payload.begin(), genesis_payload.end());
  Writer out;
  out.raw(head.old_form ? old_head_magic : head_magic);
  out.u32(head.floor);
  if (!head.old_form) out.u64(head.epoch_floor);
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
  head.old_form = read_old_form(in, head_magic, old_head_magic, "bad lease space head");
  head.floor = in.u32();
  if (head.floor == 0) throw DecodeError("bad lease space floor");
  if (!head.old_form) head.epoch_floor = in.u64();
  head.clock = heads::decode_clock(in);
  head.merge_parents = heads::decode_merge_parents(in);
  head.table = LeaseTable::decode(in);
  in.finish();
  if (head.old_form) check_old_entries(head.table.records());
  return head;
}

// What a delta says: the clock's entries that moved, the parents replaced, the epoch floor as it
// then is, and the records written or erased. The space's floor never changes in one. Its form is
// that of the head it makes.
struct LeaseDelta {
  bool old_form = false;
  uint64_t epoch_floor = 0;
  HeadClock clock;
  std::optional<std::vector<heads::Hash256>> merge_parents;
  LeaseTable::Delta table;
};

Bytes encode_delta_bytes(const LeaseDelta& delta) {
  Writer out;
  out.raw(delta.old_form ? old_delta_magic : delta_magic);
  if (!delta.old_form) out.u64(delta.epoch_floor);
  heads::encode_clock(out, delta.clock);
  out.u8(delta.merge_parents ? 1 : 0);
  if (delta.merge_parents) heads::encode_merge_parents(out, *delta.merge_parents);
  LeaseTable::encode(out, delta.table);
  return out.take();
}

LeaseDelta decode_delta_bytes(std::span<const uint8_t> bytes) {
  Reader in(bytes);
  LeaseDelta delta;
  delta.old_form = read_old_form(in, delta_magic, old_delta_magic, "bad lease space delta");
  if (!delta.old_form) delta.epoch_floor = in.u64();
  delta.clock = heads::decode_clock(in);
  const auto parents = in.u8();
  if (parents > 1) throw DecodeError("bad lease space delta parents flag");
  if (parents) delta.merge_parents = heads::decode_merge_parents(in);
  delta.table = LeaseTable::decode_delta(in);
  in.finish();
  if (delta.old_form) check_old_entries(delta.table.upserts);
  return delta;
}

// The delta from `before` to `after`; nothing if a clock, an epoch floor or the form goes back, or
// the space's floor changes.
std::optional<LeaseDelta> head_delta(const LeaseHead& before, const LeaseHead& after) {
  if (before.floor != after.floor || after.epoch_floor < before.epoch_floor) return std::nullopt;
  if (after.old_form && !before.old_form) return std::nullopt;
  LeaseDelta delta;
  delta.old_form = after.old_form;
  delta.epoch_floor = after.epoch_floor;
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

// ---- The rules --------------------------------------------------------------

// A lease someone holds: not a release, of either of the old form's two kinds.
bool held(const LeaseEntry& entry) {
  if (!entry.lease || released(*entry.lease)) return false;
  return entry.removed_unix_ms == 0 || entry.removed_unix_ms < entry.lease->since_unix_ms;
}

const LeaseEntry* held_or_null(const LeaseEntry* entry) { return entry && held(*entry) ? entry : nullptr; }

// The epoch a release kept in the old form ended at; zero for a lease that is held.
uint64_t released_epoch(const LeaseEntry* entry) { return entry && !held(*entry) && entry->lease ? entry->lease->epoch : 0; }

uint64_t past(uint64_t epoch) { return epoch == std::numeric_limits<uint64_t>::max() ? epoch : epoch + 1; }

// The highest epoch a side knows a name to have had: an entry there bounds that side's history of
// it, its mark with it; without one, the side's floor does.
uint64_t reached(const LeaseEntry* entry, uint64_t floor) { return entry ? std::max(entry->lease->epoch, entry->passed) : floor; }

struct FoldedEntry {
  std::optional<LeaseEntry> entry;
  // What the fold's epoch floor may not be below on this name's account.
  uint64_t floor = 0;
};

// One name of the fold. `in_a` and `in_b` are its entries, null for none. The same whichever side
// is given first.
FoldedEntry fold_entry(const LeaseHead& a, const LeaseEntry* in_a, const LeaseHead& b, const LeaseEntry* in_b) {
  FoldedEntry out;
  out.floor = std::max(released_epoch(in_a), released_epoch(in_b));
  // How far each side says the name may have gone where it holds none of it.
  const auto floor_a = std::max(a.epoch_floor, released_epoch(in_a));
  const auto floor_b = std::max(b.epoch_floor, released_epoch(in_b));
  in_a = held_or_null(in_a);
  in_b = held_or_null(in_b);
  if (in_a && in_b && *in_a->lease == *in_b->lease) {
    // One grant. A dot orders above none.
    out.entry = in_a->dot < in_b->dot ? *in_b : *in_a;
    out.entry->passed = std::max(in_a->passed, in_b->passed);
    return out;
  }
  const auto survives = [](const LeaseEntry* entry, const LeaseHead& other, uint64_t other_floor) {
    if (!entry) return false;
    return entry->dot ? !heads::clock_covers(other.clock, *entry->dot) : entry->lease->epoch > other_floor;
  };
  const bool keep_a = survives(in_a, b, floor_b);
  const bool keep_b = survives(in_b, a, floor_a);
  if (!keep_a && !keep_b) {
    // Each side let the other's go: the name stays past both.
    out.floor = std::max({out.floor, reached(in_a, 0), reached(in_b, 0)});
    return out;
  }
  const bool from_a = keep_a && (!keep_b || beats(*in_a->lease, *in_b->lease));
  out.entry = from_a ? *in_a : *in_b;
  // A receiver that admitted another holder at this epoch or past it refuses this one.
  const auto there = from_a ? reached(in_b, floor_b) : reached(in_a, floor_a);
  if (there >= out.entry->lease->epoch) out.entry->passed = std::max(out.entry->passed, there);
  return out;
}

std::optional<Lease> reads_as(const LeaseEntry* entry, uint64_t epoch_floor) {
  if (const auto* lease = held_or_null(entry)) return lease->lease;
  const auto floor = std::max(epoch_floor, released_epoch(entry));
  if (floor == 0) return std::nullopt;
  return Lease{NodeId{}, floor, 0};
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
    if (delta.old_form && !next->old_form) throw DecodeError("a lease space delta of the form before its parent's");
    if (delta.epoch_floor < next->epoch_floor) throw DecodeError("a lease space delta lowers the epoch floor");
    next->old_form = delta.old_form;
    next->epoch_floor = delta.epoch_floor;
    for (const auto& [author, sequence] : delta.clock) next->clock[author] = sequence;
    if (delta.merge_parents) next->merge_parents = *delta.merge_parents;
    next->table.apply(delta.table);
    return next;
  }

  Bytes encode_after_delta(std::span<const uint8_t> delta, const State& state) const override {
    const auto& head = head_cast(state);
    if (heads::form_version(delta, "DGLSDLT") != (head.old_form ? 1 : 2)) throw DecodeError("bad lease space delta");
    return encode_head(head);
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

// LeaseSpace::fold and nothing else: no base, no clock of this node's, so every reconciler of a
// pair mints one commit (H8).
class LeaseMerge final : public heads::Merge {
 public:
  Result merge(const std::optional<State>& base, const heads::MergeHeads& pair) const override {
    (void)base;
    const auto& primary = head_cast(pair.primary_state);
    const auto& secondary = head_cast(pair.secondary_state);
    auto merged = std::make_shared<LeaseHead>(LeaseSpace::fold(primary, secondary));
    merged->merge_parents = {pair.secondary.hash};
    Result out;
    if (const auto delta = head_delta(primary, *merged)) out.delta = encode_delta_bytes(*delta);
    out.state = std::move(merged);
    return out;
  }
};

// ---- The mutation -----------------------------------------------------------

class LeaseMutation final : public heads::Mutation {
 public:
  LeaseMutation(const State& parent, std::string name, const Lease& proposed, std::shared_ptr<LeaseJoin> joined)
      : _parent(std::static_pointer_cast<const LeaseHead>(parent)),
        _next(std::make_shared<LeaseHead>(*_parent)),
        _name(std::move(name)),
        _proposed(proposed),
        _joined(std::move(joined)) {}

  // Whether the proposal stands against this node's parent, before anything is written.
  void edit(const heads::MutationContext& context) override {
    (void)context;
    if (_joined) _joined->head = _parent;
    const auto* standing = held_or_null(_parent->table.find(_name));
    const bool below = standing && standing->lease->epoch >= _proposed.epoch;
    if (below || (released(_proposed) && !standing)) throw JoinChangesNothing("lease " + _name + " already stands at or above the proposal");
    _next->merge_parents.clear();
    if (!_parent->merge_parents.empty()) _delta.merge_parents = _next->merge_parents;
    drop_old_releases();
    if (!released(_proposed) && !standing && !LeaseSpace::has_room(_next->table, _name))
      throw LeaseTableFull("the cluster holds " + std::to_string(_next->table.size()) + " leases and has no room for a new name");
  }

  // The grant or the release, with the commit's dot. No wall clock: nothing a clock could add holds
  // when clocks are wrong, and an epoch is told apart by its holder where two sides grant the same.
  void stamp(const heads::MutationContext& context) override {
    const auto* standing = _next->table.find(_name);
    if (released(_proposed)) {
      _next->epoch_floor = std::max({_next->epoch_floor, _proposed.epoch, past(standing->lease->epoch), standing->passed});
      (void)_next->table.erase(_name);
      return;
    }
    LeaseEntry granted{_name, _proposed, 0, context.dot, 0};
    auto& epoch = granted.lease->epoch;
    epoch = std::max(epoch, past(_next->epoch_floor));
    if (standing) epoch = std::max({epoch, past(standing->lease->epoch), past(standing->passed)});
    LeaseTable::Delta write;
    write.upserts.emplace(_name, std::move(granted));
    _next->table.apply(write);
  }

  void advance_clock(const heads::MutationContext& context) override {
    _next->clock[context.dot.author] = context.dot.sequence;
    _delta.clock[context.dot.author] = context.dot.sequence;
    if (context.identity) {
      _next->clock[context.identity->origin] = context.identity->sequence;
      _delta.clock[context.identity->origin] = context.identity->sequence;
    }
  }

  void apply(const heads::MutationContext& context) override {
    (void)context;
    _delta.epoch_floor = _next->epoch_floor;
    _delta.table = LeaseTable::diff(_parent->table, _next->table);
    if (_joined) _joined->head = _next;
  }

  State state() const override { return _next; }
  Bytes delta() const override { return encode_delta_bytes(_delta); }

  // A lease names no object.
  heads::Introduced introduced(const heads::MutationContext& context) const override {
    (void)context;
    return {};
  }

 private:
  // A parent in the old form keeps its releases; the head made over it keeps what they say.
  void drop_old_releases() {
    if (!_next->old_form) return;
    _next->old_form = false;
    for (const auto& [name, entry] : _parent->table.records()) {
      if (held(entry)) continue;
      _next->epoch_floor = std::max(_next->epoch_floor, released_epoch(&entry));
      (void)_next->table.erase(name);
    }
  }

  const std::shared_ptr<const LeaseHead> _parent;
  const std::shared_ptr<LeaseHead> _next;
  const std::string _name;
  const Lease _proposed;
  const std::shared_ptr<LeaseJoin> _joined;
  LeaseDelta _delta;
};

}  // namespace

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
  // An empty table: every founder builds one commit.
  spec.founding = [](heads::TreeNodeStore& nodes) -> State {
    (void)nodes;
    return std::make_shared<const LeaseHead>();
  };
  return spec;
}

bool LeaseSpace::has_room(const LeaseTable& table, const std::string& name) {
  if (table.size() >= max_leases) return false;
  size_t bytes = entry_bytes + name.size();
  for (const auto& [held_name, entry] : table.records()) bytes += entry_bytes + held_name.size();
  return bytes <= max_table_bytes;
}

heads::MutationFactory LeaseSpace::join(std::string name, const Lease& proposed, std::shared_ptr<LeaseJoin> joined) {
  if (name.empty()) throw std::invalid_argument("a lease name is never empty");
  if (name.size() > max_lease_name) throw std::invalid_argument("lease name past " + std::to_string(max_lease_name) + " bytes");
  return [name = std::move(name), proposed, joined = std::move(joined)](const State& parent) -> std::unique_ptr<heads::Mutation> {
    return std::make_unique<LeaseMutation>(parent, name, proposed, joined);
  };
}

LeaseHead LeaseSpace::fold(const LeaseHead& a, const LeaseHead& b) {
  LeaseHead out;
  out.floor = std::max(a.floor, b.floor);
  out.clock = joined_clock(a.clock, b.clock);
  out.epoch_floor = std::max(a.epoch_floor, b.epoch_floor);
  LeaseTable::Map records;
  const auto add = [&](const std::string& name, const LeaseEntry* in_a, const LeaseEntry* in_b) {
    auto folded = fold_entry(a, in_a, b, in_b);
    out.epoch_floor = std::max(out.epoch_floor, folded.floor);
    if (folded.entry) records.emplace(name, std::move(*folded.entry));
  };
  for (const auto& [name, entry] : a.table.records()) add(name, &entry, b.table.find(name));
  for (const auto& [name, entry] : b.table.records())
    if (!a.table.find(name)) add(name, nullptr, &entry);
  out.table = LeaseTable(std::move(records));
  return out;
}

std::optional<Lease> LeaseSpace::standing(const LeaseHead& head, const std::string& name) { return reads_as(head.table.find(name), head.epoch_floor); }

std::optional<Lease> LeaseSpace::standing(const LeaseHead& a, const LeaseHead& b, const std::string& name) {
  const auto folded = fold_entry(a, a.table.find(name), b, b.table.find(name));
  return reads_as(folded.entry ? &*folded.entry : nullptr, std::max({a.epoch_floor, b.epoch_floor, folded.floor}));
}

const LeaseHead& LeaseSpace::head_of(const State& state) { return head_cast(state); }

}  // namespace dagda::lease
