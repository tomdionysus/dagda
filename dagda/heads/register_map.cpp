//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/heads/register_map.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <functional>
#include <set>
#include <tuple>
#include <utility>

#include "dannan/encoding/base.h"

namespace dagda::heads {

using dannan::net::Reader;
using dannan::net::Writer;
using dannan::sched::Stop;

namespace {

constexpr Magic head_magic{'D', 'G', 'R', 'G', 'H', 'E', 'D', '1'};
constexpr Magic delta_magic{'D', 'G', 'R', 'G', 'D', 'L', 'T', '1'};
constexpr Magic head_magic_keep{'D', 'G', 'R', 'G', 'H', 'E', 'D', '2'};
constexpr Magic delta_magic_keep{'D', 'G', 'R', 'G', 'D', 'L', 'T', '2'};
constexpr Magic genesis_payload{'D', 'G', 'R', 'G', 'G', 'E', 'N', '1'};
constexpr Magic register_seed_magic{'D', 'G', 'R', 'G', 'S', 'E', 'E', 'D'};

constexpr uint8_t flag_tombstone = 1;
constexpr uint8_t flag_expiry = 2;
// Keep-both only: a later-write-wins register sets none of these, so its bytes are those of before.
constexpr uint8_t flag_dot = 4;
constexpr uint8_t flag_adopted = 8;
constexpr uint8_t flag_siblings = 16;
// The entry's answered marks follow its first register's value: keep-both only, never a sibling's.
constexpr uint8_t flag_answered = 32;
constexpr uint8_t flags_known = 63;
constexpr size_t answered_bytes = 8 + 32;
constexpr uint8_t siblings_inline = 1;
// Keep-both only: the siblings that fit beside the value inline, the rest in a spill.
constexpr uint8_t siblings_spill = 2;
constexpr uint32_t siblings_max = 4096;
// The bytes of an entry's leaf record past which its siblings spill; the value and its
// own refs always stay inline.
constexpr size_t siblings_inline_bytes = 1024;
constexpr uint8_t refs_none = 0;
constexpr uint8_t refs_inline = 1;
constexpr uint8_t refs_child = 2;
constexpr size_t node_bytes = std::tuple_size_v<decltype(NodeId::bytes)>;
// A dot as written: its author's id and its sequence.
constexpr size_t dot_bytes = node_bytes + 8;

const ReplicaMagics& register_magics() {
  static const ReplicaMagics magics{{'D', 'G', 'R', 'G', 'C', 'H', 'K', '1'}, {'D', 'G', 'R', 'G', 'J', 'N', 'L', '1'},
                                    {'D', 'G', 'R', 'G', 'H', 'S', 'T', '1'}, {'D', 'G', 'R', 'G', 'A', 'C', 'C', '1'},
                                    {'D', 'G', 'R', 'G', 'A', 'U', 'T', '1'}, {'D', 'G', 'R', 'G', 'S', 'A', 'S', '1'}};
  return magics;
}

TreeForm register_form() {
  TreeForm form;
  form.leaf_magic = {'R', 'G', 'L', '1'};
  form.branch_magic = {'R', 'G', 'B', '1'};
  form.child_leaf_magic = {'R', 'G', 'X', '1'};
  form.child_branch_magic = {'R', 'G', 'Y', '1'};
  form.entry_domain = "dagda/register/entry/v1";
  form.branch_domain = "dagda/register/branch/v1";
  form.child_domain = "dagda/register/child/v1";
  form.child_branch_domain = "dagda/register/child-branch/v1";
  form.child_record_bytes = sizeof(ObjectId::bytes);
  form.spill_magic = {'R', 'G', 'S', '1'};
  return form;
}

// The fields every form of a register shares, before its refs.
void write_fields(Writer& out, const Register& value, bool with_siblings = false) {
  uint8_t flags = 0;
  if (value.tombstone) flags = flag_tombstone;
  if (value.expires_ns) flags = static_cast<uint8_t>(flags | flag_expiry);
  if (value.dot) flags = static_cast<uint8_t>(flags | flag_dot);
  if (value.adopted) flags = static_cast<uint8_t>(flags | flag_adopted);
  if (with_siblings) flags = static_cast<uint8_t>(flags | flag_siblings);
  if (!value.answered.empty()) flags = static_cast<uint8_t>(flags | flag_answered);
  out.u8(flags);
  out.u64(value.stamp);
  out.fixed(value.node.bytes);
  out.i64(value.written_ns);
  if (value.expires_ns) out.i64(*value.expires_ns);
  if (value.dot) {
    out.fixed(value.dot.author.bytes);
    out.u64(value.dot.sequence);
  }
  out.bytes(value.value);
  if (value.answered.empty()) return;
  out.u8(static_cast<uint8_t>(value.answered.size()));
  for (const auto& mark : value.answered) {
    out.u64(mark.stamp);
    out.fixed(mark.token.bytes);
  }
}

// Answers the flags, for what follows the refs.
uint8_t read_fields(Reader& in, Register& value) {
  const auto flags = in.u8();
  if (flags & ~flags_known) throw DecodeError("bad register flags");
  value.tombstone = (flags & flag_tombstone) != 0;
  value.adopted = (flags & flag_adopted) != 0;
  value.stamp = in.u64();
  value.node.bytes = in.fixed<node_bytes>();
  value.written_ns = in.i64();
  if (flags & flag_expiry) value.expires_ns = in.i64();
  if (flags & flag_dot) {
    value.dot.author.bytes = in.fixed<node_bytes>();
    value.dot.sequence = in.u64();
    if (value.dot.sequence == 0) throw DecodeError("bad register dot");
  }
  value.value = in.bytes(RegisterMap::value_max_bytes);
  if (flags & flag_answered) {
    const auto count = in.u8();
    if (count == 0 || count > RegisterMap::answered_max) throw DecodeError("bad register answered count");
    value.answered.resize(count);
    for (auto& mark : value.answered) {
      mark.stamp = in.u64();
      mark.token.bytes = in.fixed<32>();
    }
  }
  return flags;
}

Bytes flat_refs(const std::vector<ObjectId>& refs) {
  Writer out;
  for (const auto& ref : refs) out.fixed(ref.bytes);
  return out.take();
}

// One register, refs inline, nothing of its siblings.
void write_one(Writer& out, const Register& value, bool with_siblings) {
  write_fields(out, value, with_siblings);
  out.u32(static_cast<uint32_t>(value.refs.size()));
  out.raw(flat_refs(value.refs));
}

uint8_t read_one(Reader& in, Register& value) {
  const auto flags = read_fields(in, value);
  const auto count = in.u32();
  if (count > RegisterMap::refs_max) throw DecodeError("register names too many objects");
  value.refs.reserve(count);
  for (uint32_t i = 0; i < count; ++i) value.refs.push_back(ObjectId{in.fixed<32>()});
  return flags;
}

void write_siblings(Writer& out, const std::vector<Register>& siblings) {
  out.u32(static_cast<uint32_t>(siblings.size()));
  for (const auto& sibling : siblings) write_one(out, sibling, false);
}

void read_siblings(Reader& in, Register& value) {
  const auto count = in.u32();
  if (count == 0 || count > siblings_max) throw DecodeError("bad register sibling count");
  value.siblings.resize(count);
  for (auto& sibling : value.siblings)
    if (read_one(in, sibling) & (flag_siblings | flag_answered)) throw DecodeError("a register's sibling holds siblings or marks");
}

// A key's entry whole, refs inline: what a delta carries and what an equal order is settled by.
void write_flat(Writer& out, const Register& value) {
  write_one(out, value, !value.siblings.empty());
  if (!value.siblings.empty()) write_siblings(out, value.siblings);
}

Register read_flat(Reader& in) {
  Register value;
  if (read_one(in, value) & flag_siblings) read_siblings(in, value);
  return value;
}

Bytes flat_bytes(const Register& value) {
  Writer out;
  write_flat(out, value);
  return out.take();
}

bool keeps_both(const RegisterForm& form) { return form.concurrent == ConcurrentRule::keep_both; }

// A stored entry as its registers, the value first, none carrying siblings or marks.
std::vector<Register> entry_registers(const Register& stored) {
  std::vector<Register> out;
  out.reserve(1 + stored.siblings.size());
  out.push_back(stored);
  out.front().siblings.clear();
  out.front().answered.clear();
  out.insert(out.end(), stored.siblings.begin(), stored.siblings.end());
  return out;
}

std::vector<Register> entry_registers(const std::optional<Register>& stored) { return stored ? entry_registers(*stored) : std::vector<Register>{}; }

// Registers in their order as one stored entry: the first with the rest beside it.
std::optional<Register> entry_record(std::vector<Register> registers) {
  if (registers.empty()) return std::nullopt;
  Register out = std::move(registers.front());
  out.siblings.assign(std::make_move_iterator(registers.begin() + 1), std::make_move_iterator(registers.end()));
  return out;
}

// What a read shows of a stored entry: its registers that have not expired, the greatest of
// them as the value.
std::optional<Register> live_view(const Register& stored, int64_t now_ns) {
  if (stored.siblings.empty()) {
    if (RegisterMap::expired_at(stored, now_ns)) return std::nullopt;
    auto out = stored;
    out.answered.clear();
    return out;
  }
  std::vector<Register> live;
  for (auto& value : entry_registers(stored))
    if (!RegisterMap::expired_at(value, now_ns)) live.push_back(std::move(value));
  return entry_record(std::move(live));
}

// Greatest first: by the space's order, then by the greater token where the order is equal.
bool register_above(const Register& a, const Register& b, bool tombstone_wins) {
  if (register_before(b, a, tombstone_wins)) return true;
  if (register_before(a, b, tombstone_wins)) return false;
  return RegisterMap::token(a).bytes > RegisterMap::token(b).bytes;
}

// What a host cannot tell apart: the stamp, the writer, the dot and the written time aside.
bool alike_in_content(const Register& a, const Register& b) {
  return a.tombstone == b.tombstone && a.expires_ns == b.expires_ns && a.value == b.value && a.refs == b.refs;
}

bool holds(const std::vector<Register>& entry, const Register& value) { return std::find(entry.begin(), entry.end(), value) != entry.end(); }

// One register as the old form wrote it: every field but the dot and the adopted mark.
bool same_register(const Register& a, const Register& b) {
  return alike_in_content(a, b) && a.stamp == b.stamp && a.node == b.node && a.written_ns == b.written_ns;
}

bool dot_before(const Dot& a, const Dot& b) { return std::tie(a.author.bytes, a.sequence) < std::tie(b.author.bytes, b.sequence); }

// The marks an entry keeps: the greatest by (stamp, token), at most answered_max, greatest first.
std::vector<RegisterAnswered> kept_marks(std::vector<RegisterAnswered> marks) {
  const auto above = [](const RegisterAnswered& a, const RegisterAnswered& b) { return std::tie(a.stamp, a.token.bytes) > std::tie(b.stamp, b.token.bytes); };
  std::sort(marks.begin(), marks.end(), above);
  marks.erase(std::unique(marks.begin(), marks.end()), marks.end());
  if (marks.size() > RegisterMap::answered_max) marks.resize(RegisterMap::answered_max);
  return marks;
}

bool answered(const std::vector<RegisterAnswered>& marks, const RegisterToken& token) {
  return std::any_of(marks.begin(), marks.end(), [&](const RegisterAnswered& mark) { return mark.token == token; });
}

void add_refs(std::vector<ObjectId>& out, const Register& stored) {
  out.insert(out.end(), stored.refs.begin(), stored.refs.end());
  for (const auto& sibling : stored.siblings) out.insert(out.end(), sibling.refs.begin(), sibling.refs.end());
}

// The twelfth byte, the rule, is written only for keep-both: a later-write-wins form is the
// eleven bytes of before.
void write_form(Writer& out, const RegisterForm& form) {
  out.u8(static_cast<uint8_t>(form.stamp));
  out.u8(static_cast<uint8_t>(form.tombstones.kind));
  out.u64(static_cast<uint64_t>(form.tombstones.window.count()));
  out.u8(form.tombstone_wins ? 1 : 0);
  if (keeps_both(form)) out.u8(static_cast<uint8_t>(ConcurrentRule::keep_both));
}

RegisterForm read_form(Reader& in, bool keep) {
  RegisterForm form;
  const auto stamp = in.u8();
  if (stamp != static_cast<uint8_t>(StampKind::lamport) && stamp != static_cast<uint8_t>(StampKind::hlc)) throw DecodeError("bad register stamp kind");
  form.stamp = static_cast<StampKind>(stamp);
  const auto kind = in.u8();
  if (kind != static_cast<uint8_t>(TombstonePolicy::Kind::window) && kind != static_cast<uint8_t>(TombstonePolicy::Kind::never))
    throw DecodeError("bad register tombstone policy");
  form.tombstones.kind = static_cast<TombstonePolicy::Kind>(kind);
  form.tombstones.window = std::chrono::milliseconds(static_cast<int64_t>(in.u64()));
  const auto wins = in.u8();
  if (wins > 1) throw DecodeError("bad register tombstone rule");
  form.tombstone_wins = wins != 0;
  form.concurrent = ConcurrentRule::later_write_wins;
  if (keep) {
    if (const auto rule = in.u8(); rule != static_cast<uint8_t>(ConcurrentRule::keep_both))
      throw UnknownForm("a register head of concurrent rule " + std::to_string(rule) + ", which this build does not know");
    form.concurrent = ConcurrentRule::keep_both;
  }
  return form;
}

std::string form_text(const RegisterForm& form) {
  std::string out = form.stamp == StampKind::lamport ? "stamp=lamport" : "stamp=hlc";
  out += form.tombstones.kind == TombstonePolicy::Kind::never ? " tombstones=never"
                                                              : " tombstones=window:" + std::to_string(form.tombstones.window.count()) + "ms";
  out += form.tombstone_wins ? " tombstone_wins=true" : " tombstone_wins=false";
  out += keeps_both(form) ? " concurrent=keep_both" : " concurrent=later_write_wins";
  return out;
}

std::string form_refusal(const RegisterForm& recorded, const RegisterForm& opened) {
  return "register map head records " + form_text(recorded) + " and this node opened it with " + form_text(opened);
}

// What a node that opened with `opened` serves a head recording `recorded` by: a
// later-write-wins space keeps its rule until its owner reforms it, whatever the default.
RegisterForm served_form(const RegisterForm& recorded, RegisterForm opened) {
  if (!keeps_both(recorded)) opened.concurrent = ConcurrentRule::later_write_wins;
  return opened;
}

const RegisterHead& head_cast(const State& state) { return *std::static_pointer_cast<const RegisterHead>(state); }

Bytes encode_head(const RegisterHead& head) {
  if (head.floor == 0) return Bytes(genesis_payload.begin(), genesis_payload.end());
  Writer out;
  const bool keep = keeps_both(head.form);
  out.raw(keep ? head_magic_keep : head_magic);
  out.u32(head.floor);
  encode_clock(out, head.clock);
  encode_merge_parents(out, head.merge_parents);
  out.u8(head.root ? 1 : 0);
  if (head.root) out.fixed(head.root->bytes);
  write_form(out, head.form);
  out.u64(head.lamport);
  if (keep) {
    out.fixed(head.reform.author.bytes);
    out.u64(head.reform.sequence);
    out.u64(head.unsettled);
    out.u32(head.widest);
  }
  // A trailing record, written only when present, so every other head is unchanged.
  if (head.restamp) {
    out.fixed(head.restamp->rewrote.bytes);
    out.u64(head.restamp->at_ms);
  }
  return out.take();
}

RegisterHead decode_head(std::span<const uint8_t> payload) {
  RegisterHead head;
  if (std::equal(payload.begin(), payload.end(), genesis_payload.begin(), genesis_payload.end())) {
    head.floor = 0;
    return head;
  }
  Reader in(payload);
  const auto magic = in.view(head_magic.size());
  const bool keep = std::equal(magic.begin(), magic.end(), head_magic_keep.begin());
  if (!keep && !std::equal(magic.begin(), magic.end(), head_magic.begin())) throw DecodeError("bad register map head");
  head.floor = in.u32();
  if (head.floor == 0) throw DecodeError("bad register map floor");
  head.clock = decode_clock(in);
  head.merge_parents = decode_merge_parents(in);
  if (in.u8() != 0) head.root = ObjectId{in.fixed<32>()};
  head.form = read_form(in, keep);
  head.lamport = in.u64();
  if (keep) {
    head.reform.author.bytes = in.fixed<node_bytes>();
    head.reform.sequence = in.u64();
    head.unsettled = in.u64();
    head.widest = in.u32();
  }
  if (in.remaining() > 0) {
    RegisterRestamp restamp;
    restamp.rewrote.bytes = in.fixed<32>();
    restamp.at_ms = in.u64();
    head.restamp = restamp;
  }
  in.finish();
  return head;
}

// What a delta says: the clock's entries that moved, the parents replaced, the stamp's
// high water and the tree's keys. A floor or a form never changes in one.
struct RegisterDelta {
  HeadClock clock;
  std::optional<std::vector<Hash256>> merge_parents;
  uint64_t lamport = 0;
  // A keep-both head's: written DGRGDLT2, with the head's two counts as they come to be.
  bool keep = false;
  uint64_t unsettled = 0;
  uint32_t widest = 0;
  std::map<std::string, Register> upsert;
  std::vector<std::string> erase;
};

Bytes encode_delta_bytes(const RegisterDelta& delta) {
  Writer out;
  out.raw(delta.keep ? delta_magic_keep : delta_magic);
  encode_clock(out, delta.clock);
  out.u8(delta.merge_parents ? 1 : 0);
  if (delta.merge_parents) encode_merge_parents(out, *delta.merge_parents);
  out.u64(delta.lamport);
  if (delta.keep) {
    out.u64(delta.unsettled);
    out.u32(delta.widest);
  }
  out.u32(static_cast<uint32_t>(delta.upsert.size()));
  for (const auto& [key, value] : delta.upsert) {
    out.string(key);
    write_flat(out, value);
  }
  out.u32(static_cast<uint32_t>(delta.erase.size()));
  for (const auto& key : delta.erase) out.string(key);
  return out.take();
}

RegisterDelta decode_delta_bytes(std::span<const uint8_t> bytes, size_t key_max) {
  Reader in(bytes);
  const auto magic = in.view(delta_magic.size());
  RegisterDelta delta;
  delta.keep = std::equal(magic.begin(), magic.end(), delta_magic_keep.begin());
  if (!delta.keep && !std::equal(magic.begin(), magic.end(), delta_magic.begin())) throw DecodeError("bad register map delta");
  delta.clock = decode_clock(in);
  if (in.u8() != 0) delta.merge_parents = decode_merge_parents(in);
  delta.lamport = in.u64();
  if (delta.keep) {
    delta.unsettled = in.u64();
    delta.widest = in.u32();
  }
  for (uint32_t i = 0, n = in.u32(); i < n; ++i) {
    auto key = in.string(key_max);
    auto value = read_flat(in);
    if (!delta.keep && (value.dot || value.adopted || !value.siblings.empty() || !value.answered.empty()))
      throw DecodeError("a later-write-wins delta carries a keep-both register");
    delta.upsert[std::move(key)] = std::move(value);
  }
  for (uint32_t i = 0, n = in.u32(); i < n; ++i) delta.erase.push_back(in.string(key_max));
  in.finish();
  return delta;
}

// The delta from `before` to `after`, the tree aside; nothing if a clock goes back or a
// floor, a form, the reform or the restamp record changes.
std::optional<RegisterDelta> head_delta(const RegisterHead& before, const RegisterHead& after) {
  if (before.floor != after.floor || !(before.form == after.form) || before.restamp != after.restamp || !(before.reform == after.reform)) return std::nullopt;
  RegisterDelta delta;
  delta.keep = keeps_both(after.form);
  delta.unsettled = after.unsettled;
  delta.widest = after.widest;
  for (const auto& [author, sequence] : before.clock) {
    const auto found = after.clock.find(author);
    if (found == after.clock.end() || found->second < sequence) return std::nullopt;
  }
  for (const auto& [author, sequence] : after.clock) {
    const auto found = before.clock.find(author);
    if (found == before.clock.end() || found->second != sequence) delta.clock[author] = sequence;
  }
  if (before.merge_parents != after.merge_parents) delta.merge_parents = after.merge_parents;
  delta.lamport = after.lamport;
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

void check_bounds(const RegisterOp& op) {
  if (op.key.empty()) throw std::invalid_argument("a register key is never empty");
  if (op.key.size() > TreeLimits{}.key_max_bytes) throw std::invalid_argument("register key past " + std::to_string(TreeLimits{}.key_max_bytes) + " bytes");
  if (op.value.size() > RegisterMap::value_max_bytes)
    throw std::invalid_argument("register value of " + std::to_string(op.value.size()) + " bytes past the bound of " +
                                std::to_string(RegisterMap::value_max_bytes));
  if (op.refs.size() > RegisterMap::refs_max)
    throw std::invalid_argument("register names " + std::to_string(op.refs.size()) + " objects, past the bound of " + std::to_string(RegisterMap::refs_max));
}

}  // namespace

// ---- The tree's value --------------------------------------------------------

// A register in its leaf: its fields, then its refs none, inline, or past the tree's
// child_inline_max as a child sequence of their own, so the leaf stays small.
class RegisterValues final : public TreeValues<Register> {
 public:
  void encode(Writer& out, const Register& value, TreeChildWriter& children) const override {
    const auto start = out.data().size();
    write_fields(out, value, !value.siblings.empty());
    if (value.refs.empty()) {
      out.u8(refs_none);
    } else if (value.refs.size() <= children.inline_max()) {
      out.u8(refs_inline);
      out.u32(static_cast<uint32_t>(value.refs.size()));
      out.raw(flat_refs(value.refs));
    } else {
      out.u8(refs_child);
      out.u64(value.refs.size());
      out.fixed(children.build(flat_refs(value.refs)).bytes);
    }
    if (value.siblings.empty()) return;
    const auto split = split_siblings(value, out.data().size() - start);
    if (split.spilled.empty()) {
      out.u8(siblings_inline);
      write_siblings(out, value.siblings);
      return;
    }
    out.u8(siblings_spill);
    out.u32(static_cast<uint32_t>(split.inline_count));
    for (size_t i = 0; i < split.inline_count; ++i) write_one(out, value.siblings[i], false);
    out.u32(static_cast<uint32_t>(split.spilled.size()));
    out.fixed(children.spill(split.spilled).bytes);
  }

  Register decode(Reader& in, const TreeChildReader& children, bool with_children) const override {
    Register value;
    const auto flags = read_fields(in, value);
    switch (in.u8()) {
      case refs_none:
        break;
      case refs_inline: {
        const auto count = in.u32();
        if (count > RegisterMap::refs_max) throw DecodeError("register names too many objects");
        for (uint32_t i = 0; i < count; ++i) value.refs.push_back(ObjectId{in.fixed<32>()});
        break;
      }
      case refs_child: {
        const auto count = in.u64();
        if (count > RegisterMap::refs_max) throw DecodeError("register names too many objects");
        const ObjectId root{in.fixed<32>()};
        if (with_children) {
          // The count bounds the read: a peer's sequence longer than it is refused
          // before it is held.
          Bytes records;
          children.read(root, records, count);
          if (records.size() != count * sizeof(ObjectId::bytes)) throw DecodeError("register child sequence is not its count");
          Reader reader(records);
          while (reader.remaining()) value.refs.push_back(ObjectId{reader.fixed<32>()});
        }
        break;
      }
      default:
        throw DecodeError("bad register refs form");
    }
    if (!(flags & flag_siblings)) return value;
    const auto form = in.u8();
    if (form == siblings_inline) {
      read_siblings(in, value);
      return value;
    }
    if (form != siblings_spill) throw DecodeError("bad register siblings form");
    const auto inline_count = in.u32();
    if (inline_count > siblings_max) throw DecodeError("bad register sibling count");
    value.siblings.resize(inline_count);
    for (auto& sibling : value.siblings) read_sibling(in, sibling);
    const auto spilled = in.u32();
    if (spilled == 0 || spilled > siblings_max - inline_count) throw DecodeError("bad register sibling count");
    const ObjectId root{in.fixed<32>()};
    if (!with_children) return value;
    // The count bounds the read, as a child sequence's does.
    children.read_spill(root, spilled, [&](Reader& leaf, uint32_t count) {
      for (uint32_t i = 0; i < count; ++i) read_sibling(leaf, value.siblings.emplace_back());
    });
    return value;
  }

  // Every register of the entry keeps its objects named, the siblings' too.
  TreeReferences references(const Register& value, TreeChildWriter& children) const override {
    TreeReferences out;
    out.items = value.refs.size();
    out.data = value.refs;
    if (!value.siblings.empty()) {
      // The leaf record encode writes, so the split, the refs' sequence and the spill's
      // nodes are its own.
      Writer record;
      encode(record, value, children);
    } else if (value.refs.size() > children.inline_max()) {
      (void)children.build(flat_refs(value.refs));
    }
    for (const auto& sibling : value.siblings) {
      out.items += sibling.refs.size();
      out.data.insert(out.data.end(), sibling.refs.begin(), sibling.refs.end());
    }
    return out;
  }

  void skip(Reader& in) const override { (void)shape(in); }

  TreeRecordShape shape(Reader& in) const override {
    TreeRecordShape out;
    const auto flags = skip_fields(in);
    switch (in.u8()) {
      case refs_none:
        break;
      case refs_inline:
        out.items = in.u32();
        if (out.items > RegisterMap::refs_max) throw DecodeError("register names too many objects");
        for (uint64_t i = 0; i < out.items; ++i) out.data.push_back(ObjectId{in.fixed<32>()});
        break;
      case refs_child:
        out.items = in.u64();
        if (out.items > RegisterMap::refs_max) throw DecodeError("register names too many objects");
        out.child_root = ObjectId{in.fixed<32>()};
        break;
      default:
        throw DecodeError("bad register refs form");
    }
    if (!(flags & flag_siblings)) return out;
    const auto form = in.u8();
    if (form != siblings_inline && form != siblings_spill) throw DecodeError("bad register siblings form");
    const auto count = in.u32();
    if ((form == siblings_inline && count == 0) || count > siblings_max) throw DecodeError("bad register sibling count");
    for (uint32_t sibling = 0; sibling < count; ++sibling) shape_sibling(in, out);
    if (form == siblings_spill) {
      const auto spilled = in.u32();
      if (spilled == 0 || spilled > siblings_max - count) throw DecodeError("bad register sibling count");
      out.spill = ObjectId{in.fixed<32>()};
    }
    return out;
  }

  // A spilled sibling: its fields and its refs inline, as in a leaf.
  TreeRecordShape spill_shape(Reader& in) const override {
    TreeRecordShape out;
    shape_sibling(in, out);
    return out;
  }

  std::span<const uint8_t> child_boundary(std::span<const uint8_t> record) const override { return record; }

  std::optional<ObjectId> child_data(std::span<const uint8_t> record) const override {
    Reader reader(record);
    return ObjectId{reader.fixed<32>()};
  }

 private:
  struct SiblingSplit {
    size_t inline_count = 0;
    std::vector<Bytes> spilled;
  };

  // The siblings that fit inline after `used` bytes of the record, in order, and the
  // rest as spill records. A record wholly within the bound keeps every sibling inline,
  // so an entry that spills nothing is written as before the spill.
  static SiblingSplit split_siblings(const Register& value, size_t used) {
    SiblingSplit split;
    std::vector<Bytes> encoded;
    encoded.reserve(value.siblings.size());
    size_t total = used + 1 + 4;
    for (const auto& sibling : value.siblings) {
      Writer one;
      write_one(one, sibling, false);
      total += one.data().size();
      encoded.push_back(one.take());
    }
    if (total <= siblings_inline_bytes) {
      split.inline_count = encoded.size();
      return split;
    }
    // The spilled form's own fields: both counts and the root.
    size_t inline_bytes = used + 1 + 4 + 4 + sizeof(ObjectId::bytes);
    while (split.inline_count < encoded.size() && inline_bytes + encoded[split.inline_count].size() <= siblings_inline_bytes)
      inline_bytes += encoded[split.inline_count++].size();
    split.spilled.assign(std::make_move_iterator(encoded.begin() + static_cast<std::ptrdiff_t>(split.inline_count)), std::make_move_iterator(encoded.end()));
    return split;
  }

  static void read_sibling(Reader& in, Register& sibling) {
    if (read_one(in, sibling) & (flag_siblings | flag_answered)) throw DecodeError("a register's sibling holds siblings or marks");
  }

  static void shape_sibling(Reader& in, TreeRecordShape& out) {
    if (skip_fields(in) & (flag_siblings | flag_answered)) throw DecodeError("a register's sibling holds siblings or marks");
    const auto refs = in.u32();
    if (refs > RegisterMap::refs_max) throw DecodeError("register names too many objects");
    out.items += refs;
    for (uint32_t i = 0; i < refs; ++i) out.data.push_back(ObjectId{in.fixed<32>()});
  }

  // Past a register's fields without holding them; answers its flags.
  static uint8_t skip_fields(Reader& in) {
    const auto flags = in.u8();
    if (flags & ~flags_known) throw DecodeError("bad register flags");
    (void)in.view(8 + node_bytes + 8 + ((flags & flag_expiry) ? 8 : 0) + ((flags & flag_dot) ? dot_bytes : 0));
    (void)in.view_bytes(RegisterMap::value_max_bytes);
    if (flags & flag_answered) {
      const auto count = in.u8();
      if (count == 0 || count > RegisterMap::answered_max) throw DecodeError("bad register answered count");
      (void)in.view(count * answered_bytes);
    }
    return flags;
  }
};

namespace {

const RegisterValues& register_values() {
  static const RegisterValues values;
  return values;
}

}  // namespace

// The register map's tree. Its walks are Tree's own (leaf_holding, walk_from): the node
// format is read in one place.
class RegisterTree final : public Tree<Register> {
 public:
  using Visit = std::function<bool(const std::string& key, const Register& value)>;

  RegisterTree() : Tree<Register>(register_values(), register_form()) {}

  // The leaf `key` falls in, or would, its registers without their child records.
  Leaf leaf_of(const ObjectId& root, std::string_view key, const TreeNodeStore& store) const { return leaf_holding(root, key, store); }

  // Each register at or after `from` in key order, read whole, until `visit` says no.
  void walk_from(const ObjectId& root, const TreeNodeStore& store, std::string_view from, const Visit& visit) const {
    Tree<Register>::walk_from(root, store, from, [&](Item&& item) { return visit(item.first, item.second); });
  }
};

namespace {

// ---- The stamp seam ---------------------------------------------------------

// The stamp every register of one commit on `parent` takes: always above the highest stamp
// the parent's map has carried, so a node's next write is above everything it has seen.
// Lamport: one more. HLC: the node's hybrid clock, kept above it; while the clock is out of
// bounds its now() throws ClockOutOfBounds, refusing the mutation with that reason.
uint64_t next_stamp(const RegisterHead& parent, dannan::contract::HlcClock* hlc) {
  if (!hlc) return parent.lamport + 1;
  return std::max(hlc->now().value, parent.lamport + 1);
}

// A peer's head admitted by its highest stamp (Dannan, 2026-11-23: within max_ahead for the
// highest is within it for all, and merging it moves this clock past every stamp it carries).
std::optional<std::string> admit_head(dannan::contract::HlcClock& hlc, const State& offered, const NodeId& peer) {
  const auto& head = head_cast(offered);
  if (head.floor == 0 || head.lamport == 0) return std::nullopt;
  auto admission = hlc.admit(dannan::contract::HlcStamp{head.lamport}, to_string(peer));
  if (admission.admitted()) return std::nullopt;
  return std::string("register stamp not admitted (") + dannan::contract::admit_verdict_name(admission.verdict) + "): " + admission.reason;
}

// ---- The codec --------------------------------------------------------------

class RegisterCodec final : public Codec {
 public:
  explicit RegisterCodec(std::shared_ptr<const RegisterTree> tree) : _tree(std::move(tree)) {}

  Bytes genesis() const override { return Bytes(genesis_payload.begin(), genesis_payload.end()); }
  State decode_full(std::span<const uint8_t> payload) const override { return std::make_shared<const RegisterHead>(decode_head(payload)); }
  Bytes encode_full(const State& state) const override { return encode_head(head_cast(state)); }

  // Only what is not the tree: a change of root is said by the mutation's own delta.
  std::optional<Bytes> encode_delta(const State& before, const State& after) const override {
    const auto& from = head_cast(before);
    const auto& to = head_cast(after);
    if (from.root != to.root) return std::nullopt;
    const auto delta = head_delta(from, to);
    if (!delta) return std::nullopt;
    return encode_delta_bytes(*delta);
  }

  void check_delta(std::span<const uint8_t> delta) const override { (void)decode_delta_bytes(delta, _tree->form().limits.key_max_bytes); }

  State apply_delta(const State& parent, std::span<const uint8_t> bytes, TreeNodeStore* tree) const override {
    const auto delta = decode_delta_bytes(bytes, _tree->form().limits.key_max_bytes);
    auto next = std::make_shared<RegisterHead>(head_cast(parent));
    for (const auto& [author, sequence] : delta.clock) next->clock[author] = sequence;
    if (delta.merge_parents) next->merge_parents = *delta.merge_parents;
    next->lamport = delta.lamport;
    if (next->floor != 0 && delta.keep != keeps_both(next->form)) throw DecodeError("a register map delta of another rule than its head");
    if (delta.keep) {
      next->unsettled = delta.unsettled;
      next->widest = delta.widest;
    }
    if (!delta.upsert.empty() || !delta.erase.empty()) {
      if (!next->root) throw DecodeError("a register map delta names keys of a head with no tree");
      if (tree == nullptr) throw DecodeError("a register map delta needs a node store");
      Tree<Register>::Delta changes;
      changes.erase = delta.erase;
      changes.upsert = delta.upsert;
      next->root = _tree->apply(*next->root, *tree, changes);
    }
    return next;
  }

  Bytes encode_after_delta(std::span<const uint8_t> delta, const State& state) const override {
    if (const auto version = form_version(delta, "DGRGDLT"); version != 1 && version != 2) throw DecodeError("bad register map delta");
    return encode_head(head_cast(state));
  }

  HeadFields head_fields(const State& state) const override {
    const auto& head = head_cast(state);
    HeadFields fields{head.clock, head.merge_parents, head.floor, head.root, {}};
    // The options are the space's policy: no mutation moves them.
    if (head.floor != 0) {
      Writer out;
      write_form(out, head.form);
      fields.policy = out.take();
    }
    return fields;
  }

  uint64_t resident_bytes(const State& state) const override {
    const auto& head = head_cast(state);
    return sizeof(RegisterHead) + head.clock.size() * 64 + head.merge_parents.size() * 32;
  }

 private:
  const std::shared_ptr<const RegisterTree> _tree;
};

// ---- The merge --------------------------------------------------------------

// Per key and nothing else: no base, no clock of this node's, so every reconciler of a pair
// mints one commit (H8). In a later-write-wins space the greater register; in a keep-both
// one every register the other side had not seen, the greatest first and the rest beside it.
// Tombstones are kept whatever their age: only a mutation drops one.
class RegisterMerge final : public Merge {
 public:
  // `keeps`: the space was opened to keep both; one opened as later_write_wins never holds a
  // keep-both head (it is refused), so no fork can change its merge and none is looked for.
  RegisterMerge(std::shared_ptr<const RegisterTree> tree, std::function<size_t()> members, std::optional<dannan::status::ScopedLogger> logger, bool keeps)
      : _tree(std::move(tree)), _members(std::move(members)), _logger(std::move(logger)), _keeps(keeps) {}

  bool reads_fork() const override { return _keeps; }

  Result merge(const std::optional<State>& base, const MergeHeads& heads) const override {
    (void)base;
    const auto& primary = head_cast(heads.primary_state);
    const auto& secondary = head_cast(heads.secondary_state);
    Result out;
    // A later-write-wins head meets a keep-both one only across a reform (design section 9):
    // every other option must still agree.
    const bool mixed = primary.floor && secondary.floor && keeps_both(primary.form) != keeps_both(secondary.form);
    if (primary.floor && secondary.floor && !(primary.form == secondary.form)) {
      auto left = primary.form;
      auto right = secondary.form;
      left.concurrent = right.concurrent = ConcurrentRule::keep_both;
      if (!(left == right)) {
        out.why = "the two heads record different register options: " + form_text(primary.form) + " against " + form_text(secondary.form);
        return out;
      }
    }
    auto merged = std::make_shared<RegisterHead>();
    merged->floor = std::max(primary.floor, secondary.floor);
    merged->clock = joined_clock(primary.clock, secondary.clock);
    merged->merge_parents = {heads.secondary.hash};
    merged->form = primary.floor ? primary.form : secondary.form;
    if (mixed) merged->form.concurrent = ConcurrentRule::keep_both;
    merged->lamport = std::max(primary.lamport, secondary.lamport);
    merged->restamp = primary.restamp ? primary.restamp : secondary.restamp;
    const bool keep = keeps_both(merged->form);
    if (keep) {
      // Two reforms at once: the lower governs, a function of the two heads alone.
      const Dot ours = keeps_both(primary.form) ? primary.reform : Dot{};
      const Dot theirs = keeps_both(secondary.form) ? secondary.reform : Dot{};
      merged->reform = ours && theirs ? (dot_before(theirs, ours) ? theirs : ours) : (ours ? ours : theirs);
      merged->unsettled = primary.root || !secondary.root ? primary.unsettled : secondary.unsettled;
      merged->widest = std::max(primary.widest, secondary.widest);
    }

    Tree<Register>::Changes changes;
    if (primary.root && secondary.root) {
      const bool wins = merged->form.tombstone_wins;
      uint64_t came = 0;
      uint64_t went = 0;
      for (auto& [key, difference] : _tree->diff(*primary.root, *secondary.root, heads.reader, heads.pause)) {
        if (heads.pause) heads.pause();
        std::optional<Register> winner;
        if (keep) {
          const Side mine{difference.before, primary};
          const Side other{difference.after, secondary};
          auto kept = both(mine, other, *merged, heads.fork, out.conflicts_created);
          if (kept.size() > 1) ++came;
          if (difference.before && !difference.before->siblings.empty()) ++went;
          merged->widest = std::max(merged->widest, static_cast<uint32_t>(kept.size()));
          winner = entry_record(std::move(kept));
          if (winner) winner->answered = joined_marks(difference.before, difference.after);
        } else if (difference.before && difference.after) {
          winner = greater(*difference.before, *difference.after, wins, out.conflicts_created);
        } else {
          winner = difference.before ? difference.before : difference.after;
        }
        if (winner != difference.before) changes[key] = std::move(winner);
      }
      merged->unsettled += came;
      merged->unsettled -= std::min(went, merged->unsettled);
      merged->root = _tree->update(*primary.root, heads.nodes, changes);
    } else {
      merged->root = primary.root ? primary.root : secondary.root;
    }
    if (merged->unsettled == 0) merged->widest = 0;
    if (keep) warn_if_wide(merged->widest);

    // Every register of a changed entry keeps its objects, the siblings' too.
    for (const auto& [key, value] : changes)
      if (value) add_refs(out.claims.data, *value);
    if (primary.root || !secondary.root) {
      if (auto delta = head_delta(primary, *merged)) {
        for (const auto& [key, value] : changes) {
          if (value)
            delta->upsert[key] = *value;
          else
            delta->erase.push_back(key);
        }
        out.delta = encode_delta_bytes(*delta);
      }
    }
    out.state = std::move(merged);
    return out;
  }

 private:
  // One head's entry for a key, with what the merge reads of its head.
  struct Side {
    Side(const std::optional<Register>& stored, const RegisterHead& head)
        : entry(entry_registers(stored)),
          marks(stored ? stored->answered : std::vector<RegisterAnswered>{}),
          clock(head.clock),
          keep(keeps_both(head.form)),
          reform(keep ? head.reform : Dot{}) {}
    const std::vector<Register> entry;
    const std::vector<RegisterAnswered> marks;
    const HeadClock& clock;
    const bool keep;
    const Dot reform;
  };

  static std::vector<RegisterAnswered> joined_marks(const std::optional<Register>& ours, const std::optional<Register>& theirs) {
    std::vector<RegisterAnswered> marks;
    if (ours) marks = ours->answered;
    if (theirs) marks.insert(marks.end(), theirs->answered.begin(), theirs->answered.end());
    return kept_marks(std::move(marks));
  }

  // Equal order with different bytes cannot come from one node; should it, the lexically
  // greater bytes, counted as a conflict.
  static const Register& greater(const Register& a, const Register& b, bool tombstone_wins, uint64_t& conflicts) {
    if (register_before(a, b, tombstone_wins)) return b;
    if (register_before(b, a, tombstone_wins)) return a;
    if (a == b) return a;
    ++conflicts;
    return flat_bytes(a) > flat_bytes(b) ? a : b;
  }

  // The registers of `from` the other side had not overwritten (design sections 6 and 9).
  // - A register of a later-write-wins head: adopted, unless the keep-both side holds it alike
  //   or has answered it. Which registers its unseen commits wrote is not recorded.
  // - A register with a dot: one the other side's entry still holds by its dot, or one whose dot
  //   the other side's clock does not cover, or any at a fork, where coverage proves nothing
  //   (design section 12).
  // - A register without a dot held alike by the other side stands; an adopted one is kept
  //   unless the other side has answered it; any other stands as its side's reform, written
  //   with that reform's dot where the other reform governs. With no reform it is from the
  //   founding, which every clock covers.
  static void unseen(const Side& from, const Side& against, const Dot& governing, bool fork, std::vector<Register>& out) {
    for (const auto& value : from.entry) {
      const bool alike = std::any_of(against.entry.begin(), against.entry.end(), [&](const Register& other) { return same_register(other, value); });
      if (!from.keep) {
        if (alike || answered(against.marks, RegisterMap::token(value))) continue;
        auto adopted = value;
        adopted.adopted = true;
        out.push_back(std::move(adopted));
      } else if (value.dot) {
        const bool held = std::any_of(against.entry.begin(), against.entry.end(), [&](const Register& other) { return other.dot == value.dot; });
        if (held || fork || !clock_covers(against.clock, value.dot)) out.push_back(value);
      } else if (alike) {
        out.push_back(value);
      } else if (value.adopted) {
        if (!answered(against.marks, RegisterMap::token(value))) out.push_back(value);
      } else if (from.reform && (fork || !clock_covers(against.clock, from.reform))) {
        auto stands = value;
        if (!(from.reform == governing)) stands.dot = from.reform;
        out.push_back(std::move(stands));
      }
    }
  }

  // A key's merged entry, greatest first. Registers alike in content are one, the greatest of
  // them: a host shown either was shown the same thing. A pair of equal order that no one side
  // held together is counted as a conflict, as in a later-write-wins space.
  static std::vector<Register> both(const Side& mine, const Side& other, const RegisterHead& merged, bool fork, uint64_t& conflicts) {
    std::vector<Register> seen;
    unseen(mine, other, merged.reform, fork, seen);
    unseen(other, mine, merged.reform, fork, seen);
    const bool wins = merged.form.tombstone_wins;
    std::vector<Register> kept;
    for (auto& value : seen) {
      const auto same = std::find_if(kept.begin(), kept.end(), [&](const Register& held) { return alike_in_content(held, value); });
      if (same == kept.end())
        kept.push_back(std::move(value));
      else if (register_above(value, *same, wins))
        *same = std::move(value);
    }
    std::stable_sort(kept.begin(), kept.end(), [wins](const Register& a, const Register& b) { return register_above(a, b, wins); });
    for (size_t i = 0; i < kept.size(); ++i)
      for (size_t j = i + 1; j < kept.size(); ++j) {
        if (kept[i].version() != kept[j].version()) continue;
        const bool together = (holds(mine.entry, kept[i]) && holds(mine.entry, kept[j])) || (holds(other.entry, kept[i]) && holds(other.entry, kept[j]));
        if (!together) ++conflicts;
      }
    return kept;
  }

  // Design section 7: an entry wider than the members means disk losses while it stayed
  // unsettled. Once per new width past the count; a width at or under it rearms.
  void warn_if_wide(uint32_t widest) const {
    if (!_members || !_logger) return;
    const auto members = _members();
    if (widest <= members) {
      _warned.store(0, std::memory_order_relaxed);
      return;
    }
    auto last = _warned.load(std::memory_order_relaxed);
    while (widest > last)
      if (_warned.compare_exchange_weak(last, widest, std::memory_order_relaxed)) {
        _logger->warn("a keep-both entry holds " + std::to_string(widest) + " registers, more registers than the cluster has members (" +
                      std::to_string(members) + "): disks were lost or restored while it stayed unsettled; settle it");
        return;
      }
  }

  const std::shared_ptr<const RegisterTree> _tree;
  const std::function<size_t()> _members;
  const std::optional<dannan::status::ScopedLogger> _logger;
  const bool _keeps;
  mutable std::atomic<uint32_t> _warned{0};
};

}  // namespace

// ---- The future stamp -------------------------------------------------------

// How far an hlc space's head is past this node's wall: judged at every commit, told of every
// head, read by Status. One error line when a head goes past the bound and one info line when
// it no longer is, never one per commit, so a host retrying in a loop does not flood the log.
// Thread-safe: atomics, and the name under its lock.
class StampWatch {
 public:
  StampWatch(const dannan::contract::WallClock& wall, dannan::contract::HlcClock& hlc, std::optional<dannan::status::ScopedLogger> logger)
      : _wall(wall), _hlc(hlc), _logger(std::move(logger)) {}

  // The space this map serves, from spec(). A map serves one space.
  void serve(const std::string& space) {
    dannan::contract::Lock lock(_mutex);
    if (_space.empty())
      _space = space;
    else if (_space != space)
      throw std::invalid_argument("a register map serves one space: it was opened as " + _space + ", not " + space);
  }

  // A commit on a head whose highest stamp is `highest`: throws RegisterStampAhead past the bound.
  void check(uint64_t highest) {
    const auto ahead = judge(highest);
    if (!ahead) return;
    _refusals.fetch_add(1);
    throw RegisterStampAhead(space(), *ahead, _hlc.max_ahead());
  }

  // A head become the one reads are at.
  void observe(const RegisterHead& head) {
    {
      dannan::contract::Lock lock(_mutex);
      _restamp = head.restamp;
    }
    _highest.store(head.lamport);
    (void)judge(head.lamport);
  }

  // The restamp the head reads are at carries, if any.
  std::optional<RegisterRestamp> restamp() const {
    dannan::contract::Lock lock(_mutex);
    return _restamp;
  }

  // A peer's head refused because one side of a restamp meets the other: counted, and logged
  // when the reason changes, so a peer offering the same head every survey logs once.
  void peer_refused(const std::string& reason) {
    _peer_refusals.fetch_add(1);
    {
      dannan::contract::Lock lock(_mutex);
      if (_last_peer_refusal == reason) return;
      _last_peer_refusal = reason;
    }
    if (_logger) _logger->error(reason);
  }

  // Judged against the wall as it is now, so it clears without a commit.
  std::vector<std::pair<std::string, uint64_t>> status() {
    (void)judge(_highest.load());
    return {{"stamp_ahead_ms", static_cast<uint64_t>(std::max<int64_t>(_ahead_ms.load(), 0))},
            {"stamp_ahead_refusals", _refusals.load()},
            {"stamp_ahead_peer", _peer_refusals.load()}};
  }

 private:
  // How far past the wall when past the bound; none otherwise. Logs a change either way.
  std::optional<std::chrono::milliseconds> judge(uint64_t highest) {
    const auto bound = _hlc.max_ahead();
    // Zero is a head no HLC commit has stamped: the founding, or a Lamport one before it.
    const int64_t ahead = highest == 0 ? 0 : static_cast<int64_t>(dannan::contract::HlcStamp{highest}.unix_ms()) - static_cast<int64_t>(_wall.unix_ms());
    _ahead_ms.store(ahead);
    const bool past = ahead > bound.count();
    if (past != _refusing.exchange(past) && _logger) {
      if (past)
        _logger->error(RegisterStampAhead(space(), std::chrono::milliseconds(ahead), bound).what());
      else
        _logger->info("register space " + space() + ": its highest stamp is no longer past this node's clock; commits go on");
    }
    if (!past) return std::nullopt;
    return std::chrono::milliseconds(ahead);
  }

  std::string space() const {
    dannan::contract::Lock lock(_mutex);
    return _space;
  }

  const dannan::contract::WallClock& _wall;
  dannan::contract::HlcClock& _hlc;
  const std::optional<dannan::status::ScopedLogger> _logger;
  mutable dannan::contract::Mutex _mutex;
  std::string _space DANNAN_GUARDED_BY(_mutex);
  std::optional<RegisterRestamp> _restamp DANNAN_GUARDED_BY(_mutex);
  std::string _last_peer_refusal DANNAN_GUARDED_BY(_mutex);  // the last one only: bounded
  std::atomic<uint64_t> _peer_refusals{0};
  std::atomic<uint64_t> _highest{0};
  std::atomic<int64_t> _ahead_ms{0};
  std::atomic<uint64_t> _refusals{0};
  std::atomic<bool> _refusing{false};
};

RegisterStampAhead::RegisterStampAhead(std::string space, std::chrono::milliseconds ahead, std::chrono::milliseconds bound)
    : std::runtime_error("register space " + space + ": its highest stamp is " + std::to_string(ahead.count()) + " ms ahead of this node's clock (bound " +
                         std::to_string(bound.count()) + " ms); commits are refused until the clock passes it or dagda-restamp rewrites the space"),
      _space(std::move(space)),
      _ahead(ahead) {}

namespace {

// ---- The mutation -----------------------------------------------------------

// The reform (design section 9): one commit that makes a later-write-wins head keep-both, its
// own dot the head's reform, rewriting no leaf. The form moves in apply(), past the space's
// check that edit() leaves the policy alone: this is the one mutation that moves it, asked for
// by name.
class RegisterReform final : public Mutation {
 public:
  explicit RegisterReform(const State& parent) : _parent(head_cast(parent)), _next(std::make_shared<RegisterHead>(_parent)) {}

  void edit(const MutationContext& context) override {
    (void)context;
    if (_parent.floor == 0) throw RegisterRefused("a register space is reformed only once it is founded");
    if (keeps_both(_parent.form)) throw RegisterRefused("the register space already keeps both");
    _next->merge_parents.clear();
  }
  void stamp(const MutationContext& context) override { (void)context; }
  void advance_clock(const MutationContext& context) override {
    _next->clock[context.dot.author] = context.dot.sequence;
    if (context.identity) _next->clock[context.identity->origin] = context.identity->sequence;
  }
  void apply(const MutationContext& context) override {
    _next->form.concurrent = ConcurrentRule::keep_both;
    _next->reform = context.dot;
    _next->unsettled = 0;
    _next->widest = 0;
  }
  State state() const override { return _next; }
  // None: the head whole, as the form changes.
  Bytes delta() const override { return {}; }
  Introduced introduced(const MutationContext& context) const override {
    (void)context;
    return {};
  }

 private:
  const RegisterHead _parent;
  std::shared_ptr<RegisterHead> _next;
};

class RegisterMutation final : public Mutation {
 public:
  // `form` is what the node opened the space with; a head's own rule governs it (served_form).
  RegisterMutation(const State& parent, std::shared_ptr<const RegisterTree> tree, RegisterForm form, std::shared_ptr<const std::vector<RegisterOp>> ops,
                   std::shared_ptr<RegisterWritten> written, dannan::contract::HlcClock* hlc, std::shared_ptr<StampWatch> watch)
      : _parent(head_cast(parent)),
        _next(std::make_shared<RegisterHead>(_parent)),
        _tree(std::move(tree)),
        _form(_parent.floor ? served_form(_parent.form, form) : form),
        _ops(std::move(ops)),
        _written(std::move(written)),
        _hlc(form.stamp == StampKind::hlc ? hlc : nullptr),
        _watch(_hlc ? std::move(watch) : nullptr) {
    _delta.lamport = _parent.lamport;
    _delta.keep = keeps_both(_form);
    _delta.unsettled = _parent.unsettled;
    _delta.widest = _parent.widest;
  }

  // Every conditional op checked against this node's parent, before anything is written, and
  // every key that fails gathered into one refusal, so one retry can answer them all.
  void edit(const MutationContext& context) override {
    if (_parent.floor && !(_parent.form == _form)) throw RegisterRefused(form_refusal(_parent.form, _form));
    _next->merge_parents.clear();
    if (!_parent.merge_parents.empty()) _delta.merge_parents = _next->merge_parents;
    const bool never_reused = _form.tombstones.kind == TombstonePolicy::Kind::never && _form.tombstone_wins;
    std::vector<RegisterConflicted> conflicted;
    std::set<std::string> refused;
    std::string why;
    for (const auto& op : *_ops) {
      const auto stored = entry_registers(parent_register(op.key, context));
      // What a read of the parent says: an expired register is absent.
      std::vector<Register> live;
      for (const auto& value : stored)
        if (!RegisterMap::expired_at(value, context.now_ns)) live.push_back(value);
      std::optional<RegisterConflictKind> kind;
      std::string reason;
      const auto fail = [&](RegisterConflictKind as, const char* text) {
        kind = as;
        reason = text;
      };
      const bool removed = std::any_of(stored.begin(), stored.end(), [](const Register& value) { return value.tombstone; });
      if (op.kind == RegisterOp::Kind::put && never_reused && removed) {
        fail(RegisterConflictKind::tombstoned, "a removed key is never written again in this space");
      } else if (live.size() > 1) {
        if (op.expect.kind != RegisterExpect::Kind::settling)
          fail(RegisterConflictKind::unsettled, "the key holds more than one register: settle it");
        else if (!names(op.expect.tokens, live))
          fail(RegisterConflictKind::stale, "expected other registers than the key holds");
      } else {
        switch (op.expect.kind) {
          case RegisterExpect::Kind::any:
            break;
          case RegisterExpect::Kind::absent:
            if (!live.empty() && (!live.front().tombstone || never_reused)) fail(RegisterConflictKind::stale, "expected the key absent");
            break;
          case RegisterExpect::Kind::version:
            if (live.empty() || live.front().version() != op.expect.version) fail(RegisterConflictKind::stale, "expected another version");
            break;
          case RegisterExpect::Kind::settling:
            if (!names(op.expect.tokens, live)) fail(RegisterConflictKind::stale, "expected other registers than the key holds");
            break;
        }
      }
      if (!kind || !refused.insert(op.key).second) continue;
      if (why.empty()) why = reason;
      RegisterConflicted entry{op.key, *kind, {}};
      for (auto& value : live) {
        auto token = RegisterMap::token(value);
        entry.entry.push_back({token, std::move(value)});
      }
      conflicted.push_back(std::move(entry));
    }
    if (!conflicted.empty()) throw RegisterConflict(std::move(conflicted), why);
  }

  void stamp(const MutationContext& context) override {
    // A head past the bound makes every commit on it one no peer takes, an empty one too, as it
    // keeps the parent's highest stamp: refused before anything is stamped.
    if (_watch) _watch->check(_parent.lamport);
    if (_ops->empty()) return;
    const auto stamp_now = next_stamp(_parent, _hlc);
    if (_written) _written->versions.clear();
    for (const auto& op : *_ops) {
      Register value;
      value.tombstone = op.kind == RegisterOp::Kind::remove;
      if (!value.tombstone) {
        value.value = op.value;
        value.refs = op.refs;
        value.expires_ns = op.expires_ns;
      }
      value.stamp = stamp_now;
      // The writing node's id, as the order is ruled ((stamp, node id), the maintainer,
      // 2026-11-20), never the dot's author, which is a fresh id per author chain.
      value.node = context.node;
      value.written_ns = context.now_ns;
      // What a merge knows the other side by: whether its clock covers the write.
      if (_delta.keep) {
        value.dot = context.dot;
        // Every register without a dot the write takes out leaves its mark, so an old head
        // that still holds it does not bring it back (design section 9).
        if (const auto& held = parent_register(op.key, context); held && !marks_go(context)) {
          auto marks = held->answered;
          for (const auto& taken : entry_registers(*held))
            if (!taken.dot) marks.push_back({taken.stamp, RegisterMap::token(taken)});
          value.answered = kept_marks(std::move(marks));
        }
      }
      if (_written) _written->versions[op.key] = value.version();
      _delta.upsert[op.key] = std::move(value);
    }
    _next->lamport = stamp_now;
    _delta.lamport = stamp_now;
  }

  // Once every holder's head covers the reform no member holds the old form: a commit writes no
  // mark and sweeps those in the leaves it touches (design section 9). Not known: kept.
  bool marks_go(const MutationContext& context) const {
    return _parent.reform.author == NodeId{} || (context.covered && clock_covers(*context.covered, _parent.reform));
  }

  void advance_clock(const MutationContext& context) override {
    _next->clock[context.dot.author] = context.dot.sequence;
    _delta.clock[context.dot.author] = context.dot.sequence;
    if (context.identity) {
      _next->clock[context.identity->origin] = context.identity->sequence;
      _delta.clock[context.identity->origin] = context.identity->sequence;
    }
  }

  // The ops, each replacing all its key held, and in each leaf they touch the keys whose every
  // register has expired and the lone tombstones past the window, dropped: the merge never
  // drops one. A key that holds more than one register is never dropped for a tombstone's age:
  // its owner settles it.
  void apply(const MutationContext& context) override {
    if (_delta.upsert.empty()) return;
    const auto window_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(_form.tombstones.window).count();
    const bool windowed = _form.tombstones.kind == TombstonePolicy::Kind::window;
    std::set<ObjectId> swept;
    std::set<std::string> dropped;
    std::map<std::string, Register> unmarked;
    const bool marks_go = !_delta.keep || this->marks_go(context);
    uint64_t settled = 0;
    for (const auto& [key, value] : _delta.upsert) {
      if (const auto& held = parent_register(key, context); held && !held->siblings.empty()) ++settled;
      auto leaf = _tree->leaf_of(*_parent.root, key, context.reader);
      if (!swept.insert(leaf.id).second) continue;
      for (const auto& [neighbour, held] : leaf.items) {
        if (_delta.upsert.contains(neighbour)) continue;
        const bool lapsed =
            RegisterMap::expired_at(held, context.now_ns) &&
            std::all_of(held.siblings.begin(), held.siblings.end(), [&](const Register& sibling) { return RegisterMap::expired_at(sibling, context.now_ns); });
        // A keep-both tombstone also waits until every holder has seen it: one put on a side that
        // never saw the remove would otherwise come back alone.
        const bool seen = !_delta.keep || held.dot.author == NodeId{} || (context.covered && clock_covers(*context.covered, held.dot));
        const bool aged = held.siblings.empty() && windowed && held.tombstone && context.now_ns - held.written_ns > window_ns && seen;
        // An entry holding marks stays, shown to no read, until its marks go: a member may still
        // hold the old form, and an old head merged again would bring the register back.
        if (!held.answered.empty() && marks_go) {
          if (!lapsed && !aged) {
            auto bare = held;
            bare.answered.clear();
            unmarked.emplace(neighbour, std::move(bare));
            continue;
          }
        } else if (!held.answered.empty()) {
          continue;
        }
        if (!lapsed && !aged) continue;
        if (dropped.insert(neighbour).second && !held.siblings.empty()) ++settled;
      }
    }
    _delta.erase.assign(dropped.begin(), dropped.end());
    for (auto& [key, bare] : unmarked) {
      _unmarked.insert(key);
      _delta.upsert.emplace(key, std::move(bare));
    }
    Tree<Register>::Changes changes;
    for (const auto& key : _delta.erase) changes[key] = std::nullopt;
    for (const auto& [key, value] : _delta.upsert) changes[key] = value;
    _next->root = _tree->update(*_parent.root, context.nodes, changes);
    if (!_delta.keep) return;
    _next->unsettled = _parent.unsettled - std::min(settled, _parent.unsettled);
    _next->widest = _next->unsettled ? _parent.widest : 0;
    _delta.unsettled = _next->unsettled;
    _delta.widest = _next->widest;
  }

  State state() const override { return _next; }
  Bytes delta() const override { return encode_delta_bytes(_delta); }

  // What the registers written name, claimed under the dot; what the parent's named for
  // the same keys, its siblings' included, is carried, not sought.
  Introduced introduced(const MutationContext& context) const override {
    Introduced out;
    for (const auto& [key, value] : _delta.upsert) {
      if (_unmarked.contains(key)) continue;
      out.data.insert(out.data.end(), value.refs.begin(), value.refs.end());
      out.brought.insert(out.brought.end(), value.refs.begin(), value.refs.end());
      if (const auto found = _parents.find(key); found != _parents.end() && found->second) add_refs(out.carried, *found->second);
    }
    (void)context;
    return out;
  }

 private:
  // Whether `tokens` name exactly the registers of `live`, in any order.
  static bool names(const std::vector<RegisterToken>& tokens, const std::vector<Register>& live) {
    std::set<std::array<uint8_t, 32>> named;
    for (const auto& token : tokens) named.insert(token.bytes);
    std::set<std::array<uint8_t, 32>> held;
    for (const auto& value : live) held.insert(RegisterMap::token(value).bytes);
    return named == held;
  }

  const std::optional<Register>& parent_register(const std::string& key, const MutationContext& context) {
    const auto found = _parents.find(key);
    if (found != _parents.end()) return found->second;
    std::optional<Register> held;
    if (_parent.root) held = _tree->lookup(*_parent.root, key, context.reader);
    return _parents.emplace(key, std::move(held)).first->second;
  }

  const RegisterHead _parent;
  std::shared_ptr<RegisterHead> _next;
  const std::shared_ptr<const RegisterTree> _tree;
  const RegisterForm _form;
  const std::shared_ptr<const std::vector<RegisterOp>> _ops;
  const std::shared_ptr<RegisterWritten> _written;
  // The node's clock for an hlc space; none for Lamport.
  dannan::contract::HlcClock* const _hlc;
  // The map's judge of a head past the bound; none for Lamport.
  const std::shared_ptr<StampWatch> _watch;
  std::map<std::string, std::optional<Register>> _parents;
  // Neighbours rewritten only to drop their marks: nothing written, nothing introduced.
  std::set<std::string> _unmarked;
  RegisterDelta _delta;
};

}  // namespace

// ---- The public face --------------------------------------------------------

bool register_before(const Register& a, const Register& b, bool tombstone_wins) noexcept {
  if (tombstone_wins && a.tombstone != b.tombstone) return b.tombstone;
  return a.version() < b.version();
}

RegisterOp RegisterOp::put(std::string name, Bytes bytes, std::vector<ObjectId> objects, std::optional<int64_t> expiry, RegisterExpect expected) {
  RegisterOp op;
  op.kind = Kind::put;
  op.key = std::move(name);
  op.value = std::move(bytes);
  op.refs = std::move(objects);
  op.expires_ns = expiry;
  op.expect = expected;
  check_bounds(op);
  return op;
}

RegisterOp RegisterOp::remove(std::string name, RegisterExpect expected) {
  RegisterOp op;
  op.kind = Kind::remove;
  op.key = std::move(name);
  op.expect = expected;
  check_bounds(op);
  return op;
}

RegisterConflict::RegisterConflict(std::string key, std::optional<Register> found, const std::string& why)
    : std::runtime_error("register conflict on " + key + ": " + why), _key(std::move(key)), _found(std::move(found)) {}

RegisterConflict::RegisterConflict(std::vector<RegisterConflicted> conflicted, const std::string& why)
    : std::runtime_error("register conflict on " + (conflicted.empty() ? std::string() : conflicted.front().key) + ": " + why),
      _conflicted(std::move(conflicted)) {
  if (_conflicted.empty()) return;
  _key = _conflicted.front().key;
  if (!_conflicted.front().entry.empty()) _found = _conflicted.front().entry.front().value;
}

RegisterToken RegisterMap::token(const Register& value) {
  static constexpr std::string_view domain = "dagda/register/token/v1";
  // The later-write-wins flat form whatever the space's rule, so one register has one token
  // on a build that reads it from an old head and on one that reads it from a new one.
  Register plain;
  plain.value = value.value;
  plain.refs = value.refs;
  plain.tombstone = value.tombstone;
  plain.stamp = value.stamp;
  plain.node = value.node;
  plain.expires_ns = value.expires_ns;
  plain.written_ns = value.written_ns;
  Writer out;
  write_flat(out, plain);
  if (value.dot) {
    out.fixed(value.dot.author.bytes);
    out.u64(value.dot.sequence);
  }
  dannan::identity::Sha256Hasher hash;
  hash.update(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(domain.data()), domain.size()));
  hash.update(out.take());
  return hash.finish();
}

std::vector<RegisterToken> RegisterMap::tokens(const Register& read) {
  std::vector<RegisterToken> out;
  out.reserve(1 + read.siblings.size());
  out.push_back(token(read));
  for (const auto& sibling : read.siblings) out.push_back(token(sibling));
  return out;
}

dannan::sched::Page<std::pair<std::string, Register>, std::string> RegisterMap::unsettled(const SpaceView& view, std::string_view prefix,
                                                                                          dannan::sched::Cursor<std::string> cursor,
                                                                                          dannan::sched::Budget& budget, const TreeNodeStore& nodes) const {
  check(view);
  dannan::sched::Page<std::pair<std::string, Register>, std::string> page;
  page.next = cursor;
  const auto& head = head_of(view);
  bool stopped = false;
  if (head.root) {
    std::string from(prefix);
    if (cursor.after && *cursor.after >= from) from = *cursor.after + std::string(1, '\0');
    const auto now_ns = now();
    _tree->walk_from(*head.root, nodes, from, [&](const std::string& key, const Register& value) {
      if (!key.starts_with(prefix)) return false;
      if (const auto stop = budget.must_stop(_time.now())) {
        page.stopped = *stop;
        stopped = true;
        return false;
      }
      if (!budget.take_operation()) {
        page.stopped = Stop::budget;
        stopped = true;
        return false;
      }
      page.next.after = key;
      if (value.siblings.empty()) return true;
      if (auto live = live_view(value, now_ns); live && !live->siblings.empty()) page.items.emplace_back(key, std::move(*live));
      return true;
    });
  }
  if (!stopped) {
    page.next = {};
    page.stopped = Stop::end;
  }
  return page;
}

RegisterMap::RegisterMap(RegisterOptions options, const dannan::contract::WallClock& wall, const dannan::contract::TimeSource& time)
    : _options(std::move(options)), _wall(wall), _time(time) {
  if (_options.form.stamp == StampKind::hlc && !_options.hlc)
    throw RegisterRefused(
        "a register map of stamp kind hlc needs the node's HlcClock (RegisterOptions::hlc): it stamps by it and admits a peer's head through it");
  if (_options.form.tombstone_wins && _options.form.tombstones.kind != TombstonePolicy::Kind::never)
    throw std::invalid_argument("tombstone_wins is a rule of TombstonePolicy::never: a window would drop the tombstone that wins");
  if (_options.form.tombstones.kind == TombstonePolicy::Kind::window && _options.form.tombstones.window.count() <= 0)
    throw std::invalid_argument("a tombstone window must be longer than zero");
  for (const auto& [key, value] : _options.founding) (void)RegisterOp::put(key, value);
  _tree = std::make_shared<const RegisterTree>();
  _codec = std::make_shared<const RegisterCodec>(_tree);
  _merge = std::make_shared<const RegisterMerge>(_tree, _options.members, _options.logger, _options.form.concurrent == ConcurrentRule::keep_both);
  if (_options.form.stamp == StampKind::hlc) _watch = std::make_shared<StampWatch>(_wall, *_options.hlc, _options.logger);
}

FormNotRead::FormNotRead(std::vector<NodeId> members)
    : HeadsNotReady([&] {
        std::string out = "members not yet heard to read the keep-both form:";
        for (const auto& member : members) out += " " + to_string(member);
        return out + "; retry once they are upgraded and heard, or retired";
      }()),
      _members(std::move(members)) {}

bool shows_dagda(const dannan::membership::NodeRecord& record) {
  return std::any_of(record.adverts.begin(), record.adverts.end(), [](const auto& advert) { return advert.first.starts_with("dagda"); });
}

std::vector<NodeId> members_not_reading_keep_both(const std::vector<dannan::membership::NodeRecord>& roster, const NodeId& self) {
  std::vector<NodeId> out;
  for (const auto& record : roster) {
    if (record.id == self) continue;
    if (record.incarnation == NodeId{}) {
      out.push_back(record.id);
      continue;
    }
    if (shows_dagda(record) && !(record.advert_u64(forms_advert).value_or(0) & forms_keep_both)) out.push_back(record.id);
  }
  return out;
}

RegisterMap::~RegisterMap() = default;

const Tree<Register>& RegisterMap::tree() const noexcept { return *_tree; }

SpaceSpec RegisterMap::spec(std::string name) const {
  SpaceSpec spec;
  spec.name = std::move(name);
  spec.codec = _codec;
  spec.merge = _merge;
  spec.policy = _options.policy;
  spec.majority = _options.majority;
  spec.sweep_after_holders = keeps_both(_options.form) && _options.form.tombstones.kind == TombstonePolicy::Kind::window;
  spec.magics = register_magics();
  spec.seed_magic = register_seed_magic;
  spec.tree = _tree;
  // A function of the options alone, so founders configured alike build one commit.
  spec.founding = [tree = _tree, form = _options.form, founding = _options.founding, unread = _options.unread](TreeNodeStore& nodes) -> State {
    // A keep-both space is founded only once every member reads its form; never as later-write-wins instead.
    if (keeps_both(form) && unread)
      if (auto members = unread(); !members.empty()) throw FormNotRead(std::move(members));
    auto head = std::make_shared<RegisterHead>();
    head->floor = 1;
    head->form = form;
    Tree<Register>::Entries entries;
    for (const auto& [key, value] : founding) {
      Register entry;
      entry.value = value;
      entries.emplace(key, std::move(entry));
    }
    head->root = tree->build(entries, nodes);
    return head;
  };
  // A peer's head is admitted by its highest stamp where it is offered, never in the merge. Where
  // a restamp meets a holder that was not rewritten, each side refuses the other and says how to
  // end it: merging the two would keep the higher stamp per register and put the space back ahead.
  if (_options.form.stamp == StampKind::hlc) {
    spec.admit = [hlc = _options.hlc, watch = _watch, space = spec.name](const State& offered, const NodeId& peer) -> std::optional<std::string> {
      auto refused = admit_head(*hlc, offered, peer);
      if (!refused) return refused;
      if (const auto restamp = watch->restamp()) {
        refused = "peer " + to_string(peer) + " holds space " + space + " at a head stamped ahead, rewritten here by restamp of " +
                  dannan::encoding::hex(restamp->rewrote.bytes) + "; stop it and run dagda-restamp there with --head " +
                  dannan::encoding::hex(restamp->rewrote.bytes) + " --at " + std::to_string(restamp->at_ms) + " (" + *refused + ")";
        watch->peer_refused(*refused);
      }
      return refused;
    };
    spec.admit_rewrite = [watch = _watch, space = spec.name](const State& offered, const NodeId& peer,
                                                             const SpaceSpec::HeldHead& held) -> std::optional<std::string> {
      const auto& restamp = head_cast(offered).restamp;
      if (!restamp || !held(restamp->rewrote)) return std::nullopt;
      // A holder restamped alike still holds the head it rewrote; its own head carries the same
      // record, so the peer's is a descendant of the same rewrite, not the space put back ahead.
      if (watch->restamp() == restamp) return std::nullopt;
      std::string refused = "peer " + to_string(peer) + " offers space " + space + " restamped from head " + dannan::encoding::hex(restamp->rewrote.bytes) +
                            ", which this node still holds: merging it would put the space back ahead; stop this node and run dagda-restamp here with --head " +
                            dannan::encoding::hex(restamp->rewrote.bytes) + " --at " + std::to_string(restamp->at_ms);
      watch->peer_refused(refused);
      return refused;
    };
  }
  // How far the head is past the wall, said once when it goes past and once when it no longer is.
  if (_watch) {
    _watch->serve(spec.name);
    spec.on_head = [watch = _watch](const State& head) { watch->observe(head_cast(head)); };
    spec.status = [watch = _watch] { return watch->status(); };
  }
  return spec;
}

SpaceSpec RegisterMap::spec(std::string name, RegisterOptions options, const dannan::contract::WallClock& wall, const dannan::contract::TimeSource& time) {
  // The spec's codec, merge and founding hold the tree; the map itself need not outlive it.
  const RegisterMap map(std::move(options), wall, time);
  return map.spec(std::move(name));
}

MutationFactory RegisterMap::reform(std::shared_ptr<RegisterWritten> written) const {
  (void)written;
  return [unread = _options.unread](const State& parent) -> std::unique_ptr<Mutation> {
    // A head already keep-both is the mutation's own refusal; the check asks only of a real reform.
    if (unread && !keeps_both(head_cast(parent).form))
      if (auto members = unread(); !members.empty()) throw FormNotRead(std::move(members));
    return std::make_unique<RegisterReform>(parent);
  };
}

MutationFactory RegisterMap::mutation(std::vector<RegisterOp> ops, std::shared_ptr<RegisterWritten> written) const {
  for (const auto& op : ops) check_bounds(op);
  auto shared = std::make_shared<const std::vector<RegisterOp>>(std::move(ops));
  return [tree = _tree, form = _options.form, shared, written, hlc = _options.hlc, watch = _watch](const State& parent) -> std::unique_ptr<Mutation> {
    return std::make_unique<RegisterMutation>(parent, tree, form, shared, written, hlc, watch);
  };
}

RegisterCommit RegisterMap::commit(Space& space, std::vector<RegisterOp> ops, std::optional<ExternalIdentity> identity) const {
  auto written = std::make_shared<RegisterWritten>();
  RegisterCommit out;
  out.outcome = space.mutate_delta(mutation(std::move(ops), written), Space::default_retries, identity);
  // A covered outcome's versions are the accepted attempt's, or none when nothing was made.
  out.written = written->versions;
  return out;
}

std::optional<std::string> RegisterMap::refusal(const SpaceView& view) const {
  const auto& head = head_of(view);
  if (head.floor == 0) return std::nullopt;
  // The head's rule governs: a later-write-wins space is served as it is under the default.
  const auto served = served_form(head.form, _options.form);
  if (head.form == served) return std::nullopt;
  return form_refusal(head.form, served);
}

void RegisterMap::check(const SpaceView& view) const {
  if (const auto why = refusal(view)) throw RegisterRefused(*why);
}

const RegisterHead& RegisterMap::head_of(const SpaceView& view) { return head_cast(view.state); }
const RegisterHead& RegisterMap::head_of(const State& state) { return head_cast(state); }

NodeId RegisterMap::restamp_author() noexcept {
  // Fixed, so two copies of one head restamped alike give the same bytes; no node has it.
  static constexpr std::string_view label = "dagda-restamp";
  NodeId author{};
  std::copy_n(label.begin(), std::min(label.size(), author.bytes.size()), author.bytes.begin());
  return author;
}

RegisterRestampOutcome RegisterMap::restamp(const State& state, const Hash256& hash, uint64_t at_ms, uint64_t wall_ms, TreeNodeStore& nodes) const {
  const auto& head = head_cast(state);
  if (head.floor == 0 || !head.root) throw RegisterRestampRefused("the head is genesis: there is nothing to restamp");
  if (head.form.stamp != StampKind::hlc) throw RegisterRestampRefused("not an hlc register space: its stamps are counts, never ahead of time");
  if (at_ms > wall_ms)
    throw RegisterRestampRefused("--at " + std::to_string(at_ms) + " is ahead of this machine's wall " + std::to_string(wall_ms) +
                                 ": that only moves the problem");
  constexpr uint64_t logical = 0xFFFF;
  const uint64_t threshold = (at_ms << 16) | logical;

  RegisterRestampOutcome out;
  out.highest_before = head.lamport;
  std::map<std::string, Register> ahead;
  std::set<uint64_t> stamps;
  std::optional<uint64_t> highest_in_ms;
  uint64_t highest_kept = 0;
  // Every register is judged, a sibling as the value is: one left ahead would put the space
  // back ahead the day its entry is settled or it becomes the value.
  const auto judge = [&](const Register& value) {
    out.highest_before = std::max(out.highest_before, value.stamp);
    if (value.stamp > threshold) {
      stamps.insert(value.stamp);
      ++out.restamped;
      return true;
    }
    ++out.kept;
    highest_kept = std::max(highest_kept, value.stamp);
    if ((value.stamp >> 16) == at_ms) highest_in_ms = std::max(highest_in_ms.value_or(0), value.stamp);
    return false;
  };
  _tree->for_each_with_prefix(*head.root, nodes, "", [&](const std::string& key, const Register& stored) {
    bool any = judge(stored);
    for (const auto& sibling : stored.siblings) any = judge(sibling) || any;
    if (any) ahead.emplace(key, stored);
  });
  out.distinct = stamps.size();

  // Consecutive from just above what is kept in --at's millisecond, spilling into later ones,
  // never past the wall's.
  const uint64_t start = highest_in_ms ? *highest_in_ms + 1 : at_ms << 16;
  const uint64_t limit = (wall_ms << 16) | logical;
  const uint64_t room = limit >= start ? limit - start + 1 : 0;
  if (out.distinct > room)
    throw RegisterRestampRefused(std::to_string(out.distinct) + " distinct stamps are ahead of --at and need room, and " + std::to_string(room) +
                                 " fit between --at and this machine's wall: pick an earlier --at, or wait");
  std::map<uint64_t, uint64_t> mapped;
  uint64_t next = start;
  for (const auto stamp : stamps) mapped[stamp] = next++;

  // One table for every register, so two holders rewrite alike. The map keeps the order of
  // any two stamps; an entry is sorted again only for a pair of equal version, whose order is
  // their tokens', and a token names the stamp.
  const bool wins = head.form.tombstone_wins;
  Tree<Register>::Changes changes;
  for (const auto& [key, stored] : ahead) {
    auto registers = entry_registers(stored);
    for (auto& value : registers)
      if (value.stamp > threshold) value.stamp = mapped.at(value.stamp);
    std::stable_sort(registers.begin(), registers.end(), [wins](const Register& a, const Register& b) { return register_above(a, b, wins); });
    auto record = entry_record(std::move(registers));
    if (record) record->answered = stored.answered;
    changes[key] = std::move(record);
  }
  auto rewritten = std::make_shared<RegisterHead>(head);
  rewritten->root = _tree->update(*head.root, nodes, changes);
  // Above every kept stamp too, which may sit in --at's millisecond past its logical 0.
  rewritten->lamport = out.distinct ? next - 1 : std::max(highest_kept, at_ms << 16);
  rewritten->merge_parents.clear();
  ++rewritten->clock[restamp_author()];
  rewritten->restamp = RegisterRestamp{hash, at_ms};
  out.highest_after = rewritten->lamport;
  out.state = std::move(rewritten);
  return out;
}

RegisterMap::StampsPast RegisterMap::stamps_past(const State& state, uint64_t wall_ms, TreeNodeStore& nodes) const {
  const auto& head = head_cast(state);
  StampsPast out;
  out.highest = head.lamport;
  if (!head.root) return out;
  const uint64_t limit = (wall_ms << 16) | 0xFFFF;
  const auto judge = [&](const Register& value) {
    out.highest = std::max(out.highest, value.stamp);
    if (value.stamp > limit) ++out.registers;
  };
  _tree->for_each_with_prefix(*head.root, nodes, "", [&](const std::string&, const Register& stored) {
    judge(stored);
    for (const auto& sibling : stored.siblings) judge(sibling);
  });
  return out;
}

int64_t RegisterMap::now() const noexcept { return static_cast<int64_t>(_wall.unix_ms()) * 1000000; }

std::optional<Register> RegisterMap::held(const SpaceView& view, std::string_view key, const TreeNodeStore& nodes) const {
  check(view);
  const auto& head = head_of(view);
  if (!head.root || key.empty()) return std::nullopt;
  return _tree->lookup(*head.root, key, nodes);
}

std::optional<Register> RegisterMap::get(const SpaceView& view, std::string_view key, const TreeNodeStore& nodes) const {
  auto value = get_register(view, key, nodes);
  if (!value || value->tombstone) return std::nullopt;
  return value;
}

std::optional<Register> RegisterMap::get_register(const SpaceView& view, std::string_view key, const TreeNodeStore& nodes) const {
  const auto stored = held(view, key, nodes);
  if (!stored) return std::nullopt;
  return live_view(*stored, now());
}

dannan::sched::Page<std::pair<std::string, Register>, std::string> RegisterMap::list(const SpaceView& view, std::string_view prefix,
                                                                                     dannan::sched::Cursor<std::string> cursor, dannan::sched::Budget& budget,
                                                                                     const TreeNodeStore& nodes) const {
  check(view);
  dannan::sched::Page<std::pair<std::string, Register>, std::string> page;
  page.next = cursor;
  const auto& head = head_of(view);
  bool stopped = false;
  if (head.root) {
    std::string from(prefix);
    if (cursor.after && *cursor.after >= from) from = *cursor.after + std::string(1, '\0');
    const auto now_ns = now();
    _tree->walk_from(*head.root, nodes, from, [&](const std::string& key, const Register& value) {
      if (!key.starts_with(prefix)) return false;
      if (const auto stop = budget.must_stop(_time.now())) {
        page.stopped = *stop;
        stopped = true;
        return false;
      }
      if (!budget.take_operation()) {
        page.stopped = Stop::budget;
        stopped = true;
        return false;
      }
      page.next.after = key;
      // A tombstone above live siblings is listed: the key is unsettled, not absent.
      if (auto live = live_view(value, now_ns); live && (!live->tombstone || !live->siblings.empty())) page.items.emplace_back(key, std::move(*live));
      return true;
    });
  }
  if (!stopped) {
    page.next = {};
    page.stopped = Stop::end;
  }
  return page;
}

dannan::sched::Page<RegisterChange, std::string> RegisterMap::changed(const SpaceView& before, const SpaceView& after, std::string_view prefix,
                                                                      dannan::sched::Cursor<std::string> cursor, dannan::sched::Budget& budget,
                                                                      const TreeNodeStore& nodes) const {
  check(before);
  check(after);
  const auto& before_root = head_of(before).root;
  const auto& after_root = head_of(after).root;
  std::vector<RegisterChange> changes;
  if (before_root && after_root) {
    for (auto& [key, difference] : _tree->diff(*before_root, *after_root, nodes))
      if (key.starts_with(prefix)) changes.push_back({key, std::move(difference.before), std::move(difference.after)});
  } else if (before_root || after_root) {
    _tree->for_each_with_prefix(before_root ? *before_root : *after_root, nodes, prefix, [&](const std::string& key, const Register& value) {
      RegisterChange change{key, {}, {}};
      (before_root ? change.before : change.after) = value;
      changes.push_back(std::move(change));
    });
  }

  dannan::sched::Page<RegisterChange, std::string> page;
  page.next = cursor;
  for (auto& change : changes) {
    if (cursor.after && change.key <= *cursor.after) continue;
    if (const auto stop = budget.must_stop(_time.now())) {
      page.stopped = *stop;
      return page;
    }
    if (!budget.take_operation()) {
      page.stopped = Stop::budget;
      return page;
    }
    page.next.after = change.key;
    page.items.push_back(std::move(change));
  }
  page.next = {};
  page.stopped = Stop::end;
  return page;
}

std::vector<ObjectId> RegisterMap::named_objects(const SpaceView& view, const TreeNodeStore& nodes, const TreePause& pause, RegisterWriters* writers) const {
  check(view);
  std::vector<ObjectId> out;
  const auto& head = head_of(view);
  if (!head.root) return out;
  // An expired register still names its objects until a mutation removes it: the safe way.
  _tree->walk(
      *head.root, nodes,
      [&](const std::string&, const Register& value) {
        add_refs(out, value);
        if (!writers) return;
        const auto note = [&](const Register& one) {
          if (one.node == NodeId{}) return;
          writers->all.insert(one.node);
          if (one.stamp == head.lamport) writers->newest.insert(one.node);
          if (one.dot.author != NodeId{} && one.dot.author != one.node) writers->spaces_own.insert(one.dot.author);
        };
        note(value);
        for (const auto& sibling : value.siblings) note(sibling);
      },
      pause);
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

std::optional<NodeId> RegisterMap::sole_author(const SpaceView& parent, const SpaceView& view) const {
  check(parent);
  check(view);
  const auto& before = head_of(parent);
  const auto& after = head_of(view);
  if (!after.merge_parents.empty() || after.lamport <= before.lamport) return std::nullopt;
  std::optional<NodeId> raised;
  for (const auto& [author, sequence] : after.clock) {
    const auto held = before.clock.find(author);
    if (held != before.clock.end() && held->second == sequence) continue;
    if (raised) return std::nullopt;
    raised = author;
  }
  return raised;
}

}  // namespace dagda::heads
