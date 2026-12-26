//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/ledger/held_ledger.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

#include "dannan/identity/durable_file.h"

namespace dagda::ledger {
namespace {

using dannan::contract::Lock;

// One, as eight big-endian bytes: held, of its stored kind's class alone.
const Bytes held_value{0, 0, 0, 0, 0, 0, 0, 1};

// Any other record: a byte of flags, the top bit always set (held_value's first byte is zero),
// the count of names, then each name's length and bytes.
constexpr uint8_t classes_form = 0x80;
constexpr uint8_t flag_unknown = 0x01;
constexpr uint8_t flag_stored_kind = 0x02;
static_assert(2 + HeldLedger::max_classes * (1 + HeldLedger::max_class_name) <= ObjectTrie::value_max);
static_assert(HeldLedger::max_classes <= 0xff && HeldLedger::max_class_name <= 0xff);

const HeldClasses stored_kind_only{.unknown = false, .stored_kind = true, .names = {}};
const HeldClasses not_known{.unknown = true, .stored_kind = false, .names = {}};

Bytes encode_classes(const HeldClasses& classes) {
  if (classes == stored_kind_only) return held_value;
  Bytes out;
  out.push_back(static_cast<uint8_t>(classes_form | (classes.unknown ? flag_unknown : 0) | (classes.stored_kind ? flag_stored_kind : 0)));
  out.push_back(static_cast<uint8_t>(classes.names.size()));
  for (const auto& name : classes.names) {
    out.push_back(static_cast<uint8_t>(name.size()));
    out.insert(out.end(), name.begin(), name.end());
  }
  return out;
}

// A value this version cannot read, or one naming no class at all, is an object of unknown class.
HeldClasses decode_classes(const Bytes& value) {
  if (value == held_value) return stored_kind_only;
  if (value.size() < 2 || (value[0] & ~(flag_unknown | flag_stored_kind)) != classes_form) return not_known;
  HeldClasses out{.unknown = (value[0] & flag_unknown) != 0, .stored_kind = (value[0] & flag_stored_kind) != 0, .names = {}};
  size_t at = 2;
  for (size_t left = value[1]; left; --left) {
    if (at >= value.size() || value[at] > value.size() - at - 1) return not_known;
    if (value[at] > HeldLedger::max_class_name) return not_known;
    const auto first = value.begin() + static_cast<std::ptrdiff_t>(at + 1);
    out.names.emplace(first, first + value[at]);
    at += 1 + static_cast<size_t>(value[at]);
  }
  return at == value.size() && out != HeldClasses{} ? out : not_known;
}

void check_name(const std::string& name) {
  if (name.size() > HeldLedger::max_class_name) throw std::invalid_argument("an object class's name of " + std::to_string(name.size()) + " bytes");
}

// Whether recording these takes a record that is not held_value.
bool names_class(const HeldClasses& classes) { return classes.unknown || !classes.names.empty(); }

// `more` added to `classes`, within the names a record keeps.
void add_classes(HeldClasses& classes, const HeldClasses& more) {
  classes.stored_kind |= more.stored_kind;
  for (const auto& name : more.names) {
    if (classes.names.size() < HeldLedger::max_classes)
      classes.names.insert(name);
    else if (!classes.names.contains(name))
      classes.unknown = true;
  }
}

}  // namespace

HeldLedger::HeldLedger(std::filesystem::path dir, std::shared_ptr<const domain::StorageKey> key, ObjectTrie::Options options,
                       dannan::status::ScopedLogger logger, dannan::storage::FileSystem& files)
    : _dir(std::move(dir)), _files(files), _trie(std::make_unique<ObjectTrie>(_dir, std::move(key), options, std::move(logger), _files)) {
  _seeded.store(std::filesystem::exists(_dir / "seeded"), std::memory_order_release);
  _classed_at_open = std::filesystem::exists(_dir / "classed");
  _classed.store(_classed_at_open, std::memory_order_release);
  if (std::ifstream in(_dir / "verify-next"); in) {
    unsigned next = 0;
    if (in >> next && next <= 0xffff) _verify_next = static_cast<uint16_t>(next);
  }
}

void HeldLedger::set_verify_next(uint16_t next) {
  if (next == _verify_next) return;
  dannan::identity::durable_replace_file(_dir / "verify-next", std::to_string(next) + "\n", _files);
  _verify_next = next;
}

std::optional<bool> HeldLedger::held(const ObjectId& id) const {
  if (!seeded()) return std::nullopt;
  Lock lock(_trie_mutex);
  return _trie->get(id).has_value();
}

std::vector<ObjectId> HeldLedger::held_with_prefix(uint16_t prefix) const {
  const auto first = static_cast<uint8_t>(prefix >> 8);
  const auto second = static_cast<uint8_t>(prefix & 0xff);
  // Start after the last id of the prefix before.
  std::optional<ObjectId> after;
  if (prefix) {
    ObjectId before;
    before.bytes.fill(0xff);
    before.bytes[0] = static_cast<uint8_t>((prefix - 1) >> 8);
    before.bytes[1] = static_cast<uint8_t>((prefix - 1) & 0xff);
    after = before;
  }
  std::vector<ObjectId> out;
  Lock lock(_trie_mutex);
  while (true) {
    const auto page = _trie->next(after, 256);
    for (const auto& [id, value] : page) {
      if (id.bytes[0] != first || id.bytes[1] != second) return out;
      out.push_back(id);
    }
    if (page.size() < 256) return out;
    after = page.back().first;
  }
}

void HeldLedger::record(const ObjectId& id, bool held) {
  Lock lock(_queue_mutex);
  _queued.push_back({id, held ? Queued::Kind::found : Queued::Kind::removed, {}, false});
}

void HeldLedger::record_written(const ObjectId& id, const std::string& object_class) { record_put(id, PutClasses::written(object_class), false); }

void HeldLedger::record_put(const ObjectId& id, const PutClasses& classes, bool anew) {
  check(classes);
  if (classes.said == PutClasses::Said::nothing) return record(id, true);
  const bool copied = classes.said == PutClasses::Said::holder;
  // A holder that names no class at all knows none.
  const auto& said = copied && classes.classes == HeldClasses{} ? not_known : classes.classes;
  Lock lock(_queue_mutex);
  _queued.push_back({id, copied ? Queued::Kind::copied : Queued::Kind::written, said, anew});
  _queued_class |= names_class(said);
}

void HeldLedger::check(const PutClasses& classes) {
  if (classes.said == PutClasses::Said::nothing) return;
  for (const auto& name : classes.classes.names) check_name(name);
}

HeldClasses HeldLedger::classes_of(const Bytes& value) { return decode_classes(value); }

Bytes HeldLedger::value_of(const HeldClasses& classes) { return encode_classes(classes); }

HeldClasses HeldLedger::join(const HeldClasses& a, const HeldClasses& b) {
  // An unknown record as full as one can be may have left a name out, and no other holder's says which.
  const auto left_out = [](const HeldClasses& classes) { return classes.unknown && classes.names.size() >= max_classes; };
  HeldClasses out{.unknown = (a.unknown && b.unknown) || left_out(a) || left_out(b), .stored_kind = a.stored_kind || b.stored_kind, .names = a.names};
  out.names.insert(b.names.begin(), b.names.end());
  if (out.names.size() > max_classes) {
    out.unknown = true;
    out.names.erase(std::next(out.names.begin(), static_cast<std::ptrdiff_t>(max_classes)), out.names.end());
  }
  return out;
}

Bytes HeldLedger::join_values(const Bytes& a, const Bytes& b) { return a == b ? a : encode_classes(join(decode_classes(a), decode_classes(b))); }

void HeldLedger::learn(const ObjectId& id, const HeldClasses& classes) {
  for (const auto& name : classes.names) check_name(name);
  Lock lock(_queue_mutex);
  _queued.push_back({id, Queued::Kind::learned, classes == HeldClasses{} ? not_known : classes, false});
  _queued_class |= names_class(classes);
}

std::optional<HeldClasses> HeldLedger::classes(const ObjectId& id) const {
  if (!seeded()) return std::nullopt;
  std::optional<Bytes> value;
  {
    Lock lock(_trie_mutex);
    value = _trie->get(id);
  }
  if (!value) return std::nullopt;
  return decode_classes(*value);
}

void HeldLedger::drop_queued() {
  Lock lock(_queue_mutex);
  std::set<ObjectId> said;
  for (const auto& change : _queued)
    if (change.classes != HeldClasses{}) said.insert(change.id);
  std::erase_if(_queued, [&](const Queued& change) { return !said.contains(change.id); });
}

void HeldLedger::flush() {
  Lock flushing(_flush_mutex);
  // Unseeded, nothing reads the record: changes stay queued for the seed. A crash
  // loses them, so that a class was named is made durable now.
  if (!seeded()) {
    if (_classed.load(std::memory_order_acquire)) return;
    {
      Lock lock(_queue_mutex);
      if (!_queued_class) return;
    }
    dannan::identity::durable_replace_file(_dir / "classed", "1\n", _files);
    _classed.store(true, std::memory_order_release);
    return;
  }
  install_queued(_classed.load(std::memory_order_acquire));
}

void HeldLedger::install_queued(bool any_class) {
  std::vector<Queued> queued;
  {
    Lock lock(_queue_mutex);
    queued.swap(_queued);
    _queued_class = false;
  }
  if (queued.empty()) return;
  // In order for each id.
  std::stable_sort(queued.begin(), queued.end(), [](const Queued& a, const Queued& b) { return a.id < b.id; });
  const bool classed = _classed.load(std::memory_order_acquire);
  // Where no class was ever named, and none is here, every held object's record is the same, and
  // the one it has need not be read, but to find that there is nothing to write.
  const bool by_record = classed || std::any_of(queued.begin(), queued.end(), [](const Queued& change) { return names_class(change.classes); });
  std::vector<ObjectTrie::Change> unique;
  unique.reserve(queued.size());
  bool names_a_class = false;
  for (auto it = queued.begin(); it != queued.end();) {
    const auto& id = it->id;
    std::optional<Bytes> before;
    const auto last = std::find_if(it, queued.end(), [&](const Queued& change) { return change.id != id; });
    // Whether a change says more than the classes of an object held already.
    const bool installs =
        std::any_of(it, last, [](const Queued& change) { return change.kind == Queued::Kind::removed || change.kind == Queued::Kind::found || change.anew; });
    if (by_record || !installs) {
      Lock lock(_trie_mutex);
      before = _trie->get(id);
    }
    std::optional<HeldClasses> now;
    if (before) now = decode_classes(*before);
    for (; it != last; ++it) {
      // It was not held: a record of it is the seed's, whose walk found the put's own file.
      if (it->anew) now.reset();
      switch (it->kind) {
        case Queued::Kind::removed:
          now.reset();
          break;
        case Queued::Kind::found:
          if (!now) now = any_class ? not_known : stored_kind_only;
          break;
        case Queued::Kind::written:
          if (!now) now.emplace();
          add_classes(*now, it->classes);
          break;
        case Queued::Kind::copied:
          now = join(now ? *now : it->classes, it->classes);
          break;
        case Queued::Kind::learned:
          if (now) now = join(*now, it->classes);
          break;
      }
    }
    auto after = now ? std::optional(encode_classes(*now)) : std::nullopt;
    if (!installs && after == before) continue;
    names_a_class |= after && *after != held_value;
    unique.push_back({id, std::move(after)});
  }
  if (unique.empty()) return;
  if (names_a_class && !classed) {
    dannan::identity::durable_replace_file(_dir / "classed", "1\n", _files);
    _classed.store(true, std::memory_order_release);
  }
  // The journal's sync is the write; lookups go on meanwhile.
  write_journal(unique);
  const auto removed = static_cast<uint64_t>(std::count_if(unique.begin(), unique.end(), [](const ObjectTrie::Change& change) { return !change.value; }));
  Lock lock(_trie_mutex);
  _trie->install(unique);
  _removals.fetch_add(removed, std::memory_order_acq_rel);
}

void HeldLedger::write_journal(std::span<const ObjectTrie::Change> changes) { _trie->write(changes); }

void HeldLedger::seed(const std::function<std::vector<ObjectId>()>& snapshot) {
  // Flushes leave the trie alone until _seeded is set, so the build runs
  // without the flush lock and a write never waits for it.
  const auto present = snapshot();
  // A first seed's objects were on the disk before this ledger named any class, but for those whose put is
  // queued and says its own. One seeded before replaces records that may have named some.
  const bool any_class = _classed_at_open || (seeded() && _classed.load(std::memory_order_acquire));
  std::vector<ObjectTrie::Record> records;
  records.reserve(present.size());
  const auto value = any_class ? encode_classes(not_known) : held_value;
  for (const auto& id : present) records.emplace_back(id, value);
  {
    Lock lock(_trie_mutex);
    _trie->replace_all(std::move(records));
    _removals.fetch_add(1, std::memory_order_acq_rel);
  }
  {
    // Under the flush lock, so a flush either left everything queued or
    // applies it over the seed. In this order: what was queued during the
    // build is installed, then the durable marker, then the flag. A crash
    // before the marker seeds again, so what was queued is never lost; a reader
    // that finds it seeded finds every change a returned write made.
    Lock flushing(_flush_mutex);
    install_queued(any_class);
    dannan::identity::durable_replace_file(_dir / "seeded", "1\n", _files);
    _seeded.store(true, std::memory_order_release);
  }
}

HeldLedger::View HeldLedger::view() const {
  Lock lock(_trie_mutex);
  return {_trie->snapshot(), removals()};
}

ObjectTrie::Stats HeldLedger::stats() const {
  Lock lock(_trie_mutex);
  return _trie->stats();
}

uint64_t HeldLedger::size() const {
  Lock lock(_trie_mutex);
  return _trie->size();
}

}  // namespace dagda::ledger
