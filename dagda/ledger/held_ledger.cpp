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

// A value this version cannot read is an object of unknown class, never one of none.
HeldClasses decode_classes(const Bytes& value) {
  if (value == held_value) return stored_kind_only;
  if (value.size() < 2 || (value[0] & ~(flag_unknown | flag_stored_kind)) != classes_form) return not_known;
  HeldClasses out{.unknown = (value[0] & flag_unknown) != 0, .stored_kind = (value[0] & flag_stored_kind) != 0, .names = {}};
  size_t at = 2;
  for (size_t left = value[1]; left; --left) {
    if (at >= value.size() || value[at] > value.size() - at - 1) return not_known;
    const auto first = value.begin() + static_cast<std::ptrdiff_t>(at + 1);
    out.names.emplace(first, first + value[at]);
    at += 1 + static_cast<size_t>(value[at]);
  }
  return at == value.size() ? out : not_known;
}

void check_name(const std::string& name) {
  if (name.size() > HeldLedger::max_class_name) throw std::invalid_argument("an object class's name of " + std::to_string(name.size()) + " bytes");
}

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
  _classed.store(std::filesystem::exists(_dir / "classed"), std::memory_order_release);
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
  _queued.push_back({id, held ? Queued::Kind::found : Queued::Kind::removed, {}});
}

void HeldLedger::record_written(const ObjectId& id, const std::string& object_class) {
  check_name(object_class);
  auto classes = object_class.empty() ? stored_kind_only : HeldClasses{.unknown = false, .stored_kind = false, .names = {object_class}};
  Lock lock(_queue_mutex);
  _queued.push_back({id, Queued::Kind::written, std::move(classes)});
}

void HeldLedger::record_put(const ObjectId& id, const PutClasses& classes, bool anew) {
  (void)classes;
  (void)anew;
  record(id, true);
}

void HeldLedger::learn(const ObjectId& id, const HeldClasses& classes) {
  for (const auto& name : classes.names) check_name(name);
  Lock lock(_queue_mutex);
  _queued.push_back({id, Queued::Kind::learned, classes});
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
  _queued.clear();
}

void HeldLedger::flush() {
  Lock flushing(_flush_mutex);
  // Unseeded, nothing reads the record: changes stay queued for the seed.
  if (!seeded()) return;
  install_queued();
}

void HeldLedger::install_queued() {
  std::vector<Queued> queued;
  {
    Lock lock(_queue_mutex);
    queued.swap(_queued);
  }
  if (queued.empty()) return;
  // In order for each id.
  std::stable_sort(queued.begin(), queued.end(), [](const Queued& a, const Queued& b) { return a.id < b.id; });
  const bool classed = _classed.load(std::memory_order_acquire);
  // Where no class was ever named, and none is here, every held object's record is the same, and
  // the one it has need not be read.
  const bool by_record = classed || std::any_of(queued.begin(), queued.end(),
                                                [](const Queued& change) { return change.classes != HeldClasses{} && change.classes != stored_kind_only; });
  std::vector<ObjectTrie::Change> unique;
  unique.reserve(queued.size());
  bool names_a_class = false;
  for (auto it = queued.begin(); it != queued.end();) {
    const auto& id = it->id;
    std::optional<Bytes> before;
    if (by_record) {
      Lock lock(_trie_mutex);
      before = _trie->get(id);
    }
    std::optional<HeldClasses> now;
    if (before) now = decode_classes(*before);
    bool said_held_or_not = false;
    for (; it != queued.end() && it->id == id; ++it) {
      said_held_or_not |= it->kind != Queued::Kind::learned;
      switch (it->kind) {
        case Queued::Kind::removed:
          now.reset();
          break;
        case Queued::Kind::found:
          if (!now) now = classed ? not_known : stored_kind_only;
          break;
        case Queued::Kind::written:
          if (!now) now.emplace();
          add_classes(*now, it->classes);
          break;
        case Queued::Kind::learned:
          if (!now) break;
          if (!it->classes.unknown) now->unknown = false;
          add_classes(*now, it->classes);
          break;
      }
    }
    auto after = now ? std::optional(encode_classes(*now)) : std::nullopt;
    if (!said_held_or_not && after == before) continue;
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
  std::vector<ObjectTrie::Record> records;
  records.reserve(present.size());
  const auto value = _classed.load(std::memory_order_acquire) ? encode_classes(not_known) : held_value;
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
    install_queued();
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
