//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/local_store.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <iterator>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>

#include "dagda/store/local_format.h"
#include "dagda/store/sealing.h"
#include "dannan/encoding/base.h"
#include "dannan/storage/file_system.h"

namespace dagda::store {
namespace {

using dannan::contract::Lock;
using dannan::contract::Mutex;
using dannan::contract::Unlocked;
using namespace local_format;

void write_all_at(int fd, std::span<const uint8_t> data, uint64_t offset) {
  size_t done = 0;
  while (done < data.size()) {
    const auto n = ::pwrite(fd, data.data() + done, data.size() - done, static_cast<off_t>(offset + done));
    if (n < 0) {
      if (errno == EINTR) continue;
      throw std::runtime_error("cannot write storage state: " + std::string(std::strerror(errno)));
    }
    done += static_cast<size_t>(n);
  }
}

std::optional<Bytes> read_all_at(int fd, size_t size, uint64_t offset) {
  Bytes out(size);
  size_t done = 0;
  while (done < out.size()) {
    const auto n = ::pread(fd, out.data() + done, out.size() - done, static_cast<off_t>(offset + done));
    if (n < 0) {
      if (errno == EINTR) continue;
      return std::nullopt;
    }
    if (n == 0) return std::nullopt;
    done += static_cast<size_t>(n);
  }
  return out;
}

void write_all(int fd, std::span<const uint8_t> bytes) {
  size_t done = 0;
  while (done < bytes.size()) {
    const auto n = ::write(fd, bytes.data() + done, bytes.size() - done);
    if (n < 0) {
      if (errno == EINTR) continue;
      throw std::runtime_error(std::strerror(errno));
    }
    done += static_cast<size_t>(n);
  }
}

std::filesystem::file_time_type file_time_from_unix_ms(uint64_t value) {
  using namespace std::chrono;
  const auto target = sys_time<milliseconds>(milliseconds(value));
  return time_point_cast<std::filesystem::file_time_type::duration>(file_clock::from_sys(target));
}

int64_t unix_ms_of(std::filesystem::file_time_type time) {
  using namespace std::chrono;
  return duration_cast<milliseconds>(file_clock::to_sys(time).time_since_epoch()).count();
}

}  // namespace

void check_pack_options(size_t pack_threshold, size_t pack_target_size) {
  if ((pack_threshold == 0) != (pack_target_size == 0)) throw std::invalid_argument("pack threshold and target size must both be zero or non-zero");
  if (pack_threshold && pack_target_size < pack_threshold) throw std::invalid_argument("pack target size must be >= pack threshold");
  // A record's payload is its object's size, so a packed object past the limit
  // would be written and then read back as damage.
  if (pack_threshold > local_format::pack_payload_safety_limit)
    throw std::invalid_argument("pack threshold " + std::to_string(pack_threshold) + " is past the pack payload limit of " +
                                std::to_string(local_format::pack_payload_safety_limit) + " bytes (local_format.h)");
}

LocalStore::LocalStore(std::filesystem::path root, LocalStoreOptions options, std::shared_ptr<const domain::StorageKey> key, Services services,
                       LocalStoreMode mode, std::shared_ptr<DurabilityDomain> durability_domain)
    : _root(std::move(root)),
      _objects(_root / "objects"),
      _packs(_root / "packs"),
      _accounting_path(_root / ".macha.accounting"),
      _limit(options.limit),
      _reserve_free(options.reserve_free),
      _pack_threshold(options.pack_threshold),
      _pack_target_size(options.pack_target_size),
      _key(std::move(key)),
      _sealing(options.sealing),
      _role(options.role),
      _mode(mode),
      _threads(services.threads),
      _progress(services.progress),
      _logger(std::move(services.logger)),
      _time(services.time),
      _wall(services.wall),
      _buffers(std::move(services.buffers)),
      _files(services.store_files),
      _file_system(services.file_system),
      _after_pack_append(std::move(options.after_pack_append)),
      _health_changed(std::move(options.health_changed)),
      _durability_domain(std::move(durability_domain)) {
  if (_role == domain::Role::member && !_key) throw std::invalid_argument("local store needs a storage key");
  if (!options.ledger_dir.empty() && !options.ledger_key)
    throw std::invalid_argument(
        "a held ledger is sealed under the node-local key (LocalStoreOptions::ledger_key): a node without custody has none and cannot keep one");
  if (!_limit) throw std::invalid_argument("local store limit must be non-zero");
  check_pack_options(_pack_threshold, _pack_target_size);

  std::filesystem::create_directories(_objects);
  std::filesystem::create_directories(_packs);
  rebuild_pack_index(true);

  if (_mode == LocalStoreMode::ephemeral) {
    _durability_domain.reset();
    start_scan();
    return;
  }

  if (!_durability_domain)
    _durability_domain = std::make_shared<DurabilityDomain>(1, _root, DurabilityDomain::Services{services.threads, services.observations, services.time});
  _accounting_fd = ::open(_accounting_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (_accounting_fd < 0) throw std::runtime_error("cannot open accounting state: " + std::string(std::strerror(errno)));

  // The ledger exists before any walk starts, so the walk records into it.
  if (!options.ledger_dir.empty()) {
    ledger::ObjectTrie::Options ledger_options;
    ledger_options.cache_bytes = options.ledger_cache_bytes;
    _ledger = std::make_unique<ledger::HeldLedger>(options.ledger_dir, options.ledger_key, ledger_options, _logger.child("ledger"), _file_system);
  }

  // Pack indexes are rebuilt from the append-only records at every start. A
  // clean checkpoint is trusted with packs too: ensure_accounting_dirty()
  // persists "dirty" before a session's first mutation, so a torn pack tail
  // only exists behind a dirty checkpoint. A dirty checkpoint is carried as
  // an estimate while the walk reconciles; puts are admitted against it
  // (reserve_free covers the bounded error) and the walk's total replaces it.
  bool clean = false;
  const bool restored = restore_accounting(&clean);
  if (restored && clean) {
    _accounting_trusted.store(true, std::memory_order_release);
    _scan_complete.store(true, std::memory_order_release);
    _logger.debug("storage accounting restored path=" + _root.string() + " used=" + std::to_string(_used.load(std::memory_order_relaxed)));
  } else {
    if (restored) {
      _accounting_estimate.store(true, std::memory_order_release);
      _logger.info("storage accounting estimate path=" + _root.string() + " used=" + std::to_string(_used.load(std::memory_order_relaxed)) +
                   " (dirty checkpoint; admitting writes while the scan reconciles)");
    }
    start_scan();
  }
  if (_ledger && _ledger->seeded()) {
    // The ledger knows what is held: nothing to walk. The packs were replayed
    // above, so it is brought to list every packed object, including one a
    // crash left between its record and its journal.
    {
      Lock lock(_mutex);
      _presence.warmed();
      for (const auto& [id, entry] : _packed)
        if (!_ledger->held(id).value_or(true)) _ledger->record(id, true);
    }
    flush_ledger();
    _presence_index_entries.store(_ledger->size(), std::memory_order_relaxed);
    return;
  }
  _presence_thread = std::jthread([this](std::stop_token stop) { _threads.once("local-store-presence", [this, stop] { warm_presence_index(stop); }); });
}

void LocalStore::join_background_threads() {
  if (_scan_thread.joinable()) _scan_thread.join();
  if (_presence_thread.joinable()) _presence_thread.join();
}

void LocalStore::mark_scan_failed() {
  {
    // As the scan's completion: under the mutex the waiters check it under.
    Lock lock(_mutex);
    _scan_failed.store(true, std::memory_order_release);
  }
  _accounting_cv.notify_all();
}

void LocalStore::start_scan() {
  _scan_thread = std::jthread([this](std::stop_token stop) {
    _threads.once("local-store-scan", [this, stop] {
      try {
        scan(stop);
      } catch (const std::exception& error) {
        mark_scan_failed();
        _logger.warn("storage accounting scan failed path=" + _root.string() + " error=" + error.what());
        throw;
      } catch (...) {
        mark_scan_failed();
        _logger.warn("storage accounting scan failed path=" + _root.string() + " error=<unknown>");
        throw;
      }
    });
  });
}

LocalStore::~LocalStore() {
  if (_presence_thread.joinable()) {
    _presence_thread.request_stop();
    _presence_thread.join();
  }
  if (_scan_thread.joinable()) {
    _scan_thread.request_stop();
    _scan_thread.join();
  }
  if (_accounting_fd >= 0) {
    bool can_checkpoint = _accounting_trusted.load(std::memory_order_acquire);
    if (can_checkpoint && _durability_domain && _last_mutation_generation) {
      try {
        _durability_domain->await_durable(_last_mutation_generation, DurabilityUrgency::immediate);
      } catch (...) {
        can_checkpoint = false;
      }
    }
    // Every other thread has stopped: no lock is needed.
    if (can_checkpoint && _mode != LocalStoreMode::ephemeral && _accounting_dirty) {
      try {
        persist_accounting(_used.load(std::memory_order_relaxed), accounting_clean, ObjectId{}, 0, true);
      } catch (...) {
      }
    }
    ::close(_accounting_fd);
    _accounting_fd = -1;
  }
}

contract::HeldView LocalStore::held_view() const {
  if (!_ledger || !_ledger->seeded()) return {{{}, held_removals(), false}, [](const ObjectId&) { return false; }, {}};
  auto view = _ledger->view();
  contract::HeldView out;
  out.identity = {view.records.root_hash(), view.removals, true};
  out.trie = std::make_shared<const ledger::TrieUnion>(std::vector{view.records});
  out.held = [records = std::move(view.records)](const ObjectId& id) { return records.get(id).has_value(); };
  return out;
}

std::optional<ledger::HeldClasses> LocalStore::classes(const ObjectId& id) const { return _ledger ? _ledger->classes(id) : std::nullopt; }

void LocalStore::learn_classes(std::span<const ledger::ObjectClasses> learnt) {
  if (!_ledger || !_ledger->seeded()) return;
  {
    Lock lock(_mutex);
    for (const auto& [id, classes] : learnt) _ledger->learn(id, classes);
  }
  flush_ledger();
}

void LocalStore::flush_ledger() const {
  if (_ledger) _ledger->flush();
}

void LocalStore::seed_ledger() {
  const auto started = _time.now();
  _ledger->seed([this] {
    Lock lock(_mutex);
    auto present = _presence.present();
    for (const auto& [id, entry] : _packed) present.push_back(id);
    std::sort(present.begin(), present.end());
    present.erase(std::unique(present.begin(), present.end()), present.end());
    // Every change queued so far is in the snapshot.
    _ledger->drop_queued();
    return present;
  });
  {
    // The ledger answers from now on; the walked index is not kept.
    Lock lock(_mutex);
    _presence = PresenceIndex{};
    _presence.warmed();
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(_time.now() - started).count();
  _logger.info("storage held ledger seeded path=" + _root.string() + " objects=" + std::to_string(_ledger->size()) + " elapsed_ms=" + std::to_string(elapsed));
}

std::filesystem::path LocalStore::path(const ObjectId& id) const { return loose_path(_objects, id); }

void LocalStore::persist_accounting(uint64_t used, uint8_t operation, const ObjectId& id, uint64_t size, bool durable) {
  const AccountingRecord record{++_accounting_sequence, used, operation, id, size};
  _accounting_slot ^= 1U;
  const auto encoded = encode_accounting(record);
  write_all_at(_accounting_fd, encoded, _accounting_slot * accounting_slot_size);
  if (durable) {
    if (::fsync(_accounting_fd) != 0) throw std::runtime_error("cannot sync accounting state: " + std::string(std::strerror(errno)));
    _own_syncs.fetch_add(1, std::memory_order_relaxed);
  }
}

void LocalStore::sync_directory(const std::filesystem::path& directory) {
  // Best effort, as before: a directory that will not open is not counted, and a failed sync is left to the next barrier.
  const auto synced = _file_system.sync_directory(directory);
  if (!synced && synced.error().operation == "open directory") return;
  _own_syncs.fetch_add(1, std::memory_order_relaxed);
}

bool LocalStore::restore_accounting(bool* clean) {
  std::optional<AccountingRecord> best;
  unsigned best_slot = 0;
  for (unsigned slot = 0; slot < 2; ++slot) {
    const auto bytes = read_all_at(_accounting_fd, accounting_slot_size, slot * accounting_slot_size);
    if (!bytes) continue;
    const auto decoded = decode_accounting(*bytes);
    if (!decoded) continue;
    if (!best || decoded->sequence > best->sequence) {
      best = *decoded;
      best_slot = slot;
    }
  }
  if (!best) return false;
  _accounting_sequence = best->sequence;
  _accounting_slot = best_slot;
  _used.store(best->used, std::memory_order_relaxed);
  if (clean) *clean = best->operation != accounting_dirty;
  return true;
}

void LocalStore::ensure_accounting_dirty(Lock& lock) {
  if (_mode == LocalStoreMode::ephemeral || _accounting_dirty) return;
  _accounting_state_cv.wait(lock.native(), [this]() DANNAN_REQUIRES(_mutex) { return !_accounting_dirty_in_progress; });
  if (_accounting_dirty) return;
  _accounting_dirty_in_progress = true;
  const auto used = _used.load(std::memory_order_relaxed);
  try {
    Unlocked unlocked(lock, _mutex);
    persist_accounting(used, accounting_dirty, ObjectId{}, 0, true);
  } catch (...) {
    _accounting_dirty_in_progress = false;
    _accounting_state_cv.notify_all();
    throw;
  }
  _accounting_dirty = true;
  _accounting_dirty_in_progress = false;
  _accounting_state_cv.notify_all();
}

void LocalStore::reap_durable_generations_locked() {
  if (!_durability_domain) {
    _provisional_generations.clear();
    _provisional_order.clear();
    return;
  }
  const auto durable = _durability_domain->durable_generation();
  while (!_provisional_order.empty() && _provisional_order.front().first <= durable) {
    const auto [generation, id] = _provisional_order.front();
    _provisional_order.pop_front();
    const auto found = _provisional_generations.find(id);
    if (found != _provisional_generations.end() && found->second == generation) _provisional_generations.erase(found);
  }
}

bool LocalStore::physical_space_available_locked(uint64_t need) const {
  const auto before = _used.load(std::memory_order_relaxed);
  // Asked only by a put: false refuses it for room.
  if (need > _limit || _reserved_write_bytes > _limit - need || before > _limit - need - _reserved_write_bytes) {
    note_room(true);
    return false;
  }
  return true;
}

void LocalStore::note_room(bool refused) const noexcept {
  if (_space_refused.exchange(refused, std::memory_order_acq_rel) != refused && _health_changed) _health_changed();
}

bool LocalStore::filesystem_space_available_for_reservations() const {
  uint64_t reserved = 0;
  {
    Lock lock(_mutex);
    reserved = _reserved_write_bytes;
  }
  // Asked only by a put: false refuses it for room.
  std::error_code error;
  const auto space = std::filesystem::space(_root, error);
  const bool room = !error && reserved <= space.available && _reserve_free <= space.available - reserved;
  if (!room) note_room(true);
  return room;
}

std::optional<LocalStore::LooseStamp> LocalStore::loose_stamp(const std::filesystem::path& path) {
  struct stat value{};
  if (::stat(path.c_str(), &value) != 0 || value.st_size < 0) return std::nullopt;
#if defined(__APPLE__)
  const auto modified = static_cast<int64_t>(value.st_mtimespec.tv_sec) * 1000000000LL + value.st_mtimespec.tv_nsec;
  const auto changed = static_cast<int64_t>(value.st_ctimespec.tv_sec) * 1000000000LL + value.st_ctimespec.tv_nsec;
#else
  const auto modified = static_cast<int64_t>(value.st_mtim.tv_sec) * 1000000000LL + value.st_mtim.tv_nsec;
  const auto changed = static_cast<int64_t>(value.st_ctim.tv_sec) * 1000000000LL + value.st_ctim.tv_nsec;
#endif
  return LooseStamp{static_cast<uint64_t>(value.st_dev), static_cast<uint64_t>(value.st_ino), static_cast<uint64_t>(value.st_size), modified, changed};
}

void LocalStore::remember_verified_loose_locked(const ObjectId& id, const LooseStamp& stamp) const {
  const auto sequence = ++_verified_loose_sequence;
  _verified_loose[id] = {stamp, sequence};
  _verified_loose_order.push_back({sequence, id});
  while (_verified_loose.size() > verified_loose_limit && !_verified_loose_order.empty()) {
    const auto [candidate_sequence, candidate] = _verified_loose_order.front();
    _verified_loose_order.pop_front();
    const auto found = _verified_loose.find(candidate);
    if (found != _verified_loose.end() && found->second.sequence == candidate_sequence) _verified_loose.erase(found);
  }
  if (_verified_loose_order.size() > verified_loose_limit * 4) {
    _verified_loose_order.clear();
    for (const auto& [candidate, verified] : _verified_loose) _verified_loose_order.push_back({verified.sequence, candidate});
    std::sort(_verified_loose_order.begin(), _verified_loose_order.end());
  }
}

void LocalStore::forget_verified_loose_locked(const ObjectId& id) const {
  _verified_loose.erase(id);
  _presence.forgotten(id);
}

bool LocalStore::prune_empty_loose(const ObjectId& id, const std::filesystem::path& file) const {
  std::error_code error;
  if (std::filesystem::file_size(file, error) != 0 || error) return false;
  // Zero bytes hold nothing to account for: usage is unchanged.
  if (!std::filesystem::remove(file, error) || error) return false;
  {
    Lock lock(_mutex);
    _verified_loose.erase(id);
    _presence.pruned(id);
    if (_ledger) _ledger->record(id, false);
  }
  _losses.fetch_add(1, std::memory_order_release);
  flush_ledger();
  _logger.warn("storage pruned an empty object file id=" + to_string(id) + " path=" + file.string());
  return true;
}

void LocalStore::select_active_pack_locked(uint64_t next_record_size) {
  if (!_pack_threshold) throw std::logic_error("packing is disabled");
  if (_active_pack.empty() || (_active_pack_size && _active_pack_size + next_record_size > _pack_target_size)) {
    _active_pack = _packs / pack_name(_next_pack_sequence++);
    _active_pack_size = 0;
  }
}

bool LocalStore::append_pack_record_locked(uint8_t type, const ObjectId& id, const SealedRecord* sealed, uint64_t touched_ms, PackEntry* entry,
                                           uint64_t* record_size, Lock& lock) {
  PackHeader header;
  header.type = type;
  header.touched_ms = touched_ms;
  header.id = id;
  Bytes encoded;
  uint64_t total = 0;
  std::filesystem::path target;
  uint64_t start = 0;
  // Counted from the moment the record is in its pack until this returns with
  // _mutex held, from which the caller changes the index without letting go.
  struct Unindexed {
    LocalStore& store;
    bool counted = false;
    ~Unindexed() {
      if (!counted) return;
      store._unindexed_appends.fetch_sub(1, std::memory_order_acq_rel);
      store._appends_indexed_cv.notify_all();
    }
  } unindexed{*this};
  {
    Unlocked unlocked(lock, _mutex);
    std::span<const uint8_t> payload;
    try {
      if (type == pack_put) {
        if (!sealed) throw std::logic_error("a pack put record needs its sealed object");
        payload = sealed->ciphertext;
        header.plain_size = sealed->plain_size;
        header.payload_size = payload.size();
        header.nonce = sealed->nonce;
        header.tag = sealed->tag;
      }
      encoded = encode_pack_header(header);
      total = encoded.size() + payload.size();
    } catch (...) {
      // A failure before the append abandons the active pack, as a failed
      // rollback does.
      Lock pack_io_lock(_pack_io_mutex);
      _active_pack.clear();
      _active_pack_size = 0;
      throw;
    }

    // The pack stream has its own single-writer lock; _mutex stays free
    // during encryption and I/O so unrelated reads are not trapped behind an
    // append.
    {
      Lock pack_io_lock(_pack_io_mutex);
      try {
        select_active_pack_locked(total);
        target = _active_pack;
        start = _active_pack_size;
        _files.append(target, encoded, payload);
        _active_pack_size += total;
        _unindexed_appends.fetch_add(1, std::memory_order_acq_rel);
        unindexed.counted = true;
      } catch (...) {
        // A failed append (ENOSPC, EIO, a short write) must not leave the live
        // process appending behind a torn record. Restore the previous boundary
        // when possible; if the rollback itself fails, abandon this pack so later
        // writes never append behind the torn bytes. Restart recovery truncates
        // it.
        if (!target.empty() && _files.truncate(target, start)) {
          _active_pack_size = start;
        } else {
          _active_pack.clear();
          _active_pack_size = 0;
        }
        throw;
      }
    }
    if (_after_pack_append) _after_pack_append(id);
  }
  if (entry) {
    entry->file = target;
    entry->payload_offset = start + encoded.size();
    entry->payload_size = header.payload_size;
    entry->plain_size = header.plain_size;
    entry->record_size = total;
    entry->touched_unix_ms = touched_ms;
    entry->nonce = header.nonce;
    entry->tag = header.tag;
  }
  if (record_size) *record_size = total;
  return true;
}

std::optional<Bytes> LocalStore::get_packed_locked(const ObjectId& id, Lock& lock) const {
  std::optional<Bytes> plain;
  if (!get_packed_locked(id, [&](uint64_t size) { return std::span<uint8_t>(plain.emplace(size)); }, lock)) return std::nullopt;
  return plain;
}

bool LocalStore::get_packed_locked(const ObjectId& id, const Destination& into, Lock& lock) const {
  const auto found = _packed.find(id);
  if (found == _packed.end()) return false;
  const auto entry = found->second;
  ++_active_pack_readers[entry.file];

  // A reader lease pins the indexed pack against compaction before any
  // filesystem call, keeping even open(2) outside _mutex; compaction switches
  // the index and waits for old readers before unlinking the victim.
  auto release_reader = [&]() DANNAN_REQUIRES(_mutex) {
    const auto active = _active_pack_readers.find(entry.file);
    if (active == _active_pack_readers.end() || active->second == 0) throw std::logic_error("local store pack reader underflow");
    if (--active->second == 0) _active_pack_readers.erase(active);
    _pack_readers_cv.notify_all();
  };
  try {
    Unlocked unlocked(lock, _mutex);
    // The ciphertext is as long as the plaintext: a record saying otherwise is not the object.
    if (entry.payload_size != entry.plain_size) throw ObjectCorrupt("object integrity failure");
    const auto bytes = into(entry.plain_size);
    if (bytes.size() != entry.plain_size) throw std::logic_error("a read's destination is not the object's size");
    if (!_files.read_at_into(entry.file, entry.payload_offset, bytes)) throw std::runtime_error("short packed object read");
    try {
      open_object_in_place(*_key, _sealing, id, entry.nonce, entry.tag, bytes, entry.plain_size);
    } catch (const std::runtime_error& error) {
      throw ObjectCorrupt(error.what());
    }
  } catch (...) {
    release_reader();
    throw;
  }
  release_reader();
  return true;
}

bool LocalStore::get_loose(const ObjectId& id, const std::filesystem::path& file, const Destination& into) const {
  std::error_code sized;
  const auto file_size = std::filesystem::file_size(file, sized);
  if (sized) {
    if (!std::filesystem::exists(file)) return false;
    throw std::runtime_error("cannot size object: " + sized.message());
  }
  if (file_size == 0 && prune_empty_loose(id, file)) return false;
  return get_loose_sized(id, file, file_size, into);
}

bool LocalStore::get_loose_sized(const ObjectId& id, const std::filesystem::path& file, uint64_t file_size, const Destination& into) const {
  // The header, then the ciphertext read where the plaintext is wanted and opened there. A
  // device that fails throws as it is; only bytes that are not the object are corrupt.
  const auto head = _files.read_at(file, 0, std::min<uint64_t>(file_size, local_format::loose_header_size));
  if (!head) throw std::runtime_error("short object read");
  local_format::LooseObject loose;
  try {
    loose = local_format::decode_loose(*head);
  } catch (const std::runtime_error& error) {
    throw ObjectCorrupt(error.what());
  }
  if (loose.plain_size != file_size - local_format::loose_header_size) throw ObjectCorrupt("object integrity failure");
  const auto bytes = into(loose.plain_size);
  if (bytes.size() != loose.plain_size) throw std::logic_error("a read's destination is not the object's size");
  if (!_files.read_at_into(file, local_format::loose_header_size, bytes)) throw std::runtime_error("short object read");
  try {
    open_object_in_place(*_key, _sealing, id, loose.nonce, loose.tag, bytes, loose.plain_size);
  } catch (const std::runtime_error& error) {
    throw ObjectCorrupt(error.what());
  }
  return true;
}

std::optional<LocalStore::SealedObject> LocalStore::get_sealed_locked(const ObjectId& id, Lock& lock) const {
  if (const auto found = _packed.find(id); found != _packed.end()) {
    const auto entry = found->second;
    ++_active_pack_readers[entry.file];
    auto release_reader = [&]() DANNAN_REQUIRES(_mutex) {
      const auto active = _active_pack_readers.find(entry.file);
      if (active == _active_pack_readers.end() || active->second == 0) throw std::logic_error("local store pack reader underflow");
      if (--active->second == 0) _active_pack_readers.erase(active);
      _pack_readers_cv.notify_all();
    };
    SealedObject out;
    try {
      Unlocked unlocked(lock, _mutex);
      auto payload = _files.read_at(entry.file, entry.payload_offset, static_cast<size_t>(entry.payload_size));
      if (!payload) throw std::runtime_error("short packed object read");
      out.plain_size = entry.plain_size;
      out.nonce = entry.nonce;
      out.tag = entry.tag;
      out.ciphertext = std::move(*payload);
    } catch (...) {
      release_reader();
      throw;
    }
    release_reader();
    return out;
  }
  const auto file = path(id);
  Unlocked unlocked(lock, _mutex);
  if (!std::filesystem::exists(file)) return std::nullopt;
  const auto encoded = _files.read(file);
  if (encoded.empty()) return std::nullopt;
  const auto loose = decode_loose(encoded);
  SealedObject out;
  out.plain_size = loose.plain_size;
  out.nonce = loose.nonce;
  out.tag = loose.tag;
  out.ciphertext.assign(loose.ciphertext.begin(), loose.ciphertext.end());
  return out;
}

Bytes LocalStore::open_loose(const ObjectId& id, std::span<const uint8_t> file) const {
  const auto loose = decode_loose(file);
  return open_object(*_key, _sealing, id, loose.nonce, loose.tag, loose.ciphertext, loose.plain_size);
}

LocalStore::SealedObject LocalStore::seal(const ObjectId& id, std::span<const uint8_t> data) const {
  if (_role != domain::Role::member) throw std::logic_error("a blind store holds ciphertext only and cannot seal");
  SealedObject out;
  out.plain_size = data.size();
  if (_buffers) {
    // Into a buffer of the node's transfer pool, which the writer gives back.
    out.ciphertext = _buffers->take(data.size());
    out.ciphertext.resize(data.size());
    const auto sealed = seal_object_into(*_key, _sealing, id, data, out.ciphertext);
    out.nonce = sealed.nonce;
    out.tag = sealed.tag;
  } else {
    auto sealed = seal_object(*_key, _sealing, id, data);
    out.nonce = sealed.nonce;
    out.tag = sealed.tag;
    out.ciphertext = std::move(sealed.ciphertext);
  }
  _seals.fetch_add(1, std::memory_order_relaxed);
  return out;
}

Bytes LocalStore::open(const ObjectId& id, const SealedObject& sealed) const {
  if (_role != domain::Role::member) throw std::logic_error("a blind store holds ciphertext only and cannot open");
  return open_object(*_key, _sealing, id, sealed.nonce, sealed.tag, sealed.ciphertext, sealed.plain_size);
}

void LocalStore::rebuild_pack_index(bool truncate_incomplete_tail) {
  _packed.clear();
  _dead_put_packs.clear();
  _dead_puts_in_pack.clear();
  _needed_removes.clear();
  _needed_touches.clear();
  _pack_dead_bytes = 0;
  _next_pack_sequence = 1;
  _active_pack.clear();
  _active_pack_size = 0;

  std::vector<std::pair<uint64_t, std::filesystem::path>> files;
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator(_packs, error)) {
    if (error) break;
    if (!entry.is_regular_file()) continue;
    const auto name = entry.path().filename().string();
    if (name.find(".tmp") != std::string::npos || name.starts_with(".compact-")) {
      std::error_code remove_error;
      std::filesystem::remove(entry.path(), remove_error);
      continue;
    }
    if (const auto sequence = pack_sequence(name)) files.push_back({*sequence, entry.path()});
  }
  if (error) throw std::runtime_error("cannot enumerate packs: " + error.message());
  std::sort(files.begin(), files.end());

  for (const auto& [sequence, file] : files) {
    _next_pack_sequence = std::max(_next_pack_sequence, sequence + 1);
    const int fd = ::open(file.c_str(), (truncate_incomplete_tail ? O_RDWR : O_RDONLY) | O_CLOEXEC);
    if (fd < 0) throw std::runtime_error("cannot open pack during recovery: " + std::string(std::strerror(errno)));
    struct stat st{};
    if (::fstat(fd, &st) != 0 || st.st_size < 0) {
      const auto saved = errno;
      ::close(fd);
      throw std::runtime_error("cannot stat pack during recovery: " + std::string(std::strerror(saved)));
    }
    const uint64_t file_size = static_cast<uint64_t>(st.st_size);
    uint64_t offset = 0;
    while (offset < file_size) {
      if (file_size - offset < pack_header_size) {
        if (truncate_incomplete_tail && ::ftruncate(fd, static_cast<off_t>(offset)) == 0) _logger.warn("truncated incomplete pack tail path=" + file.string());
        break;
      }
      const auto bytes = read_all_at(fd, pack_header_size, offset);
      if (!bytes) {
        ::close(fd);
        throw std::runtime_error("cannot read pack header during recovery");
      }
      const auto header = decode_pack_header(*bytes);
      if (!header) {
        // An undecodable header with nothing decodable after it is a torn
        // tail (power lost before the barrier; nothing acknowledged) and is
        // discarded. If a decodable record follows, the damage is inside the
        // pack: the span is skipped as dead bytes and its objects repaired
        // from replicas. Neither takes the store offline.
        const bool zero_header = std::all_of(bytes->begin(), bytes->end(), [](uint8_t b) { return b == 0; });
        const auto next = find_next_pack_header(fd, offset + 1, file_size);
        if (!next) {
          const auto discarded = file_size - offset;
          if (truncate_incomplete_tail) {
            if (::ftruncate(fd, static_cast<off_t>(offset)) != 0) {
              const auto saved = errno;
              ::close(fd);
              throw std::runtime_error("cannot truncate torn pack tail at " + file.string() + " offset=" + std::to_string(offset) + ": " +
                                       std::strerror(saved));
            }
            _logger.warn("truncated undecodable pack tail path=" + file.string() + " offset=" + std::to_string(offset) + " bytes=" + std::to_string(discarded) +
                         " zero_header=" + std::to_string(zero_header ? 1 : 0));
          }
          _pack_recovery_truncated_tails.fetch_add(1, std::memory_order_relaxed);
          break;
        }
        const auto skipped = *next - offset;
        _logger.error("skipped unreadable pack region path=" + file.string() + " offset=" + std::to_string(offset) + " bytes=" + std::to_string(skipped) +
                      " zero_header=" + std::to_string(zero_header ? 1 : 0) + " (objects recorded there are absent from this backend)");
        _pack_dead_bytes += skipped;
        _pack_recovery_skipped_regions.fetch_add(1, std::memory_order_relaxed);
        _pack_recovery_skipped_bytes.fetch_add(skipped, std::memory_order_relaxed);
        offset = *next;
        continue;
      }
      const uint64_t total = pack_header_size + header->payload_size;
      if (total > file_size - offset) {
        if (truncate_incomplete_tail && ::ftruncate(fd, static_cast<off_t>(offset)) == 0)
          _logger.warn("truncated incomplete packed object path=" + file.string());
        break;
      }
      if (header->type == pack_put) {
        if (const auto old = _packed.find(header->id); old != _packed.end()) {
          _pack_dead_bytes += old->second.record_size;
          note_dead_put_locked(header->id, old->second.file);
        }
        note_put_locked(header->id);
        PackEntry entry;
        entry.file = file;
        entry.payload_offset = offset + pack_header_size;
        entry.payload_size = header->payload_size;
        entry.plain_size = header->plain_size;
        entry.record_size = total;
        entry.touched_unix_ms = header->touched_ms;
        entry.nonce = header->nonce;
        entry.tag = header->tag;
        _packed[header->id] = entry;
      } else if (header->type == pack_remove) {
        if (const auto old = _packed.find(header->id); old != _packed.end()) {
          _pack_dead_bytes += old->second.record_size;
          note_dead_put_locked(header->id, old->second.file);
          _packed.erase(old);
        }
        note_remove_locked(header->id, file, total);
      } else {
        note_touch_record_locked(header->id, header->touched_ms, file, total);
      }
      offset += total;
    }
    ::close(fd);
    std::error_code size_error;
    const auto actual = std::filesystem::file_size(file, size_error);
    if (!size_error) {
      _active_pack = file;
      _active_pack_size = actual;
    }
  }
  if (_active_pack_size >= _pack_target_size) {
    _active_pack.clear();
    _active_pack_size = 0;
  }
}

bool LocalStore::put_loose_locked(const ObjectId& id, const SealedRecord& sealed, const ledger::PutClasses& classes, bool anew, uint64_t& generation,
                                  Lock& lock) {
  // Reserve capacity and mark accounting dirty under _mutex, then install
  // under the object's lock only.
  const uint64_t need = loose_header_size + sealed.ciphertext.size();
  if (!physical_space_available_locked(need)) return false;
  const bool ephemeral = _mode == LocalStoreMode::ephemeral;
  _reserved_write_bytes += need;
  bool space = false;
  {
    Unlocked unlocked(lock, _mutex);
    space = filesystem_space_available_for_reservations();
  }
  if (!space) {
    _reserved_write_bytes -= need;
    return false;
  }
  if (!ephemeral) {
    try {
      ensure_accounting_dirty(lock);
    } catch (...) {
      _reserved_write_bytes -= need;
      throw;
    }
  }
  bool reserved = true;
  try {
    const auto file = path(id);
    std::optional<LooseStamp> installed_stamp;
    {
      Unlocked unlocked(lock, _mutex);
      dannan::identity::SealedData record;
      record.nonce = sealed.nonce;
      record.tag = sealed.tag;
      const auto header = encode_loose_header(sealed.plain_size, record);
      if (header.size() + sealed.ciphertext.size() != need) throw std::logic_error("local store loose object size mismatch");
      _files.install(file, header, sealed.ciphertext);
      // Its age is read on the node's wall (age_ms), so it is stamped from it, as a touch is.
      try {
        set_loose_time(file);
      } catch (...) {
        // Not stored, so not left where no account holds it.
        std::error_code ignored;
        std::filesystem::remove(file, ignored);
        throw;
      }
      installed_stamp = loose_stamp(file);
      if (!installed_stamp) throw std::runtime_error("cannot stat installed local object");
    }
    if (_reserved_write_bytes < need) throw std::logic_error("local store write reservation underflow");
    _reserved_write_bytes -= need;
    reserved = false;
    _used.fetch_add(need, std::memory_order_relaxed);
    remember_verified_loose_locked(id, *installed_stamp);
    _presence.installed(id);
    if (_ledger) _ledger->record_put(id, classes, anew);
    generation = 0;
    if (!ephemeral && _durability_domain) {
      generation = _durability_domain->complete_mutation(file, file.parent_path());
      _last_mutation_generation = std::max(_last_mutation_generation, generation);
      _provisional_generations[id] = generation;
      _provisional_order.push_back({generation, id});
      reap_durable_generations_locked();
    }
    note_room(false);
    return true;
  } catch (...) {
    if (reserved) {
      if (_reserved_write_bytes < need) throw std::logic_error("local store write reservation underflow during failure");
      _reserved_write_bytes -= need;
    }
    throw;
  }
}

bool LocalStore::put_packed_locked(const ObjectId& id, const SealedRecord& sealed, const ledger::PutClasses& classes, bool anew, uint64_t& generation,
                                   Lock& lock) {
  const uint64_t need = pack_header_size + sealed.ciphertext.size();
  if (!physical_space_available_locked(need)) return false;
  const bool ephemeral = _mode == LocalStoreMode::ephemeral;
  _reserved_write_bytes += need;
  bool space = false;
  {
    Unlocked unlocked(lock, _mutex);
    space = filesystem_space_available_for_reservations();
  }
  if (!space) {
    _reserved_write_bytes -= need;
    return false;
  }
  if (!ephemeral) {
    try {
      ensure_accounting_dirty(lock);
    } catch (...) {
      _reserved_write_bytes -= need;
      throw;
    }
  }
  PackEntry entry;
  uint64_t record_size = 0;
  try {
    append_pack_record_locked(pack_put, id, &sealed, _wall.unix_ms(), &entry, &record_size, lock);
  } catch (...) {
    if (_reserved_write_bytes < need) throw std::logic_error("local store packed write reservation underflow");
    _reserved_write_bytes -= need;
    throw;
  }
  if (_reserved_write_bytes < need) throw std::logic_error("local store packed write reservation underflow");
  _reserved_write_bytes -= need;
  if (const auto old = _packed.find(id); old != _packed.end()) {
    _pack_dead_bytes += old->second.record_size;
    note_dead_put_locked(id, old->second.file);
  }
  note_put_locked(id);
  _packed[id] = entry;
  if (_ledger) _ledger->record_put(id, classes, anew);
  _used.fetch_add(record_size, std::memory_order_relaxed);

  generation = 0;
  if (!ephemeral && _durability_domain) {
    generation = _durability_domain->complete_mutation(entry.file, _packs);
    _last_mutation_generation = std::max(_last_mutation_generation, generation);
    _provisional_generations[id] = generation;
    _provisional_order.push_back({generation, id});
    reap_durable_generations_locked();
  }
  note_room(false);
  return true;
}

bool LocalStore::store_sealed_locked(const ObjectId& id, const SealedRecord& sealed, const ledger::PutClasses& classes, uint64_t& generation, Lock& lock) {
  const bool pack = _pack_threshold && sealed.plain_size <= _pack_threshold;
  return pack ? put_packed_locked(id, sealed, classes, true, generation, lock) : put_loose_locked(id, sealed, classes, true, generation, lock);
}

bool LocalStore::here_locked(const ObjectId& id, Lock& lock) const {
  if (_packed.contains(id)) return true;
  const auto file = path(id);
  Unlocked unlocked(lock, _mutex);
  return std::filesystem::exists(file);
}

void LocalStore::set_loose_time(const std::filesystem::path& file) {
  // A cache's ages order what it drops and promise nothing.
  if (!_files.set_time(file, wall_file_time()) && _mode != LocalStoreMode::ephemeral)
    throw std::runtime_error("cannot set the time of local object " + file.string());
}

uint64_t LocalStore::renew_locked(const ObjectId& id, Lock& lock) {
  const bool durable = _mode != LocalStoreMode::ephemeral && _durability_domain;
  if (_packed.contains(id)) {
    // A compact touch record makes the re-affirmation's age survive a crash.
    uint64_t record_size = 0;
    PackEntry record;
    if (_mode != LocalStoreMode::ephemeral) ensure_accounting_dirty(lock);
    const auto touched = _wall.unix_ms();
    append_pack_record_locked(pack_touch, id, nullptr, touched, &record, &record_size, lock);
    note_touch_record_locked(id, touched, record.file, record_size);
    _used.fetch_add(record_size, std::memory_order_relaxed);
    if (!durable) return 0;
    const auto generation = _durability_domain->complete_mutation(record.file, _packs);
    _last_mutation_generation = std::max(_last_mutation_generation, generation);
    _provisional_generations[id] = generation;
    _provisional_order.push_back({generation, id});
    reap_durable_generations_locked();
    return generation;
  }
  std::optional<LooseStamp> verified;
  if (const auto found = _verified_loose.find(id); found != _verified_loose.end()) verified = found->second.stamp;
  std::optional<LooseStamp> touched;
  {
    const auto file = path(id);
    Unlocked unlocked(lock, _mutex);
    const auto before = loose_stamp(file);
    set_loose_time(file);
    // Verified still, under its new stamp, only if it was the verified copy that was touched.
    if (verified && before && *before == *verified) touched = loose_stamp(file);
  }
  if (touched)
    remember_verified_loose_locked(id, *touched);
  else
    forget_verified_loose_locked(id);
  reap_durable_generations_locked();
  const auto found = _provisional_generations.find(id);
  return durable && found != _provisional_generations.end() ? found->second : 0;
}

bool LocalStore::put_sealed(const ObjectId& id, const SealedObject& sealed, const ledger::PutClasses& classes) {
  if (sealed.ciphertext.size() != sealed.plain_size) throw std::invalid_argument("sealed object size mismatch");
  ledger::HeldLedger::check(classes);
  await_accounting();
  ObjectLock object_guard(_object_locks.mutex(id));
  Lock lock(_mutex);
  wait_for_accounting(lock);
  // Held already: the record stands, and is made young as any put makes it. A
  // member re-putting plaintext verifies it too (put); a sealed copy is taken
  // only where none is. What its holder says of its classes is learnt all the same.
  uint64_t generation = 0;
  if (here_locked(id, lock)) {
    generation = renew_locked(id, lock);
    note_classes_locked(id, classes);
  } else if (!store_sealed_locked(id, record_of(sealed), classes, generation, lock)) {
    return false;
  }
  lock.unlock();
  if (generation) _durability_domain->await_durable(generation, DurabilityUrgency::immediate);
  // As put: once the held ledger is seeded it answers has(), so the record
  // is in it before the put returns.
  flush_ledger();
  return true;
}

std::optional<LocalStore::SealedObject> LocalStore::get_sealed(const ObjectId& id) const {
  ObjectLock object_guard(_object_locks.mutex(id));
  Lock lock(_mutex);
  return get_sealed_locked(id, lock);
}

std::optional<dannan::identity::Hash256> LocalStore::held_digest(const ObjectId& id) const {
  const auto sealed = get_sealed(id);
  if (!sealed) return std::nullopt;
  return blind_digest(sealed->nonce, sealed->tag, sealed->ciphertext);
}

bool LocalStore::put_impl(const ObjectId& id, std::span<const uint8_t> data, std::span<uint8_t> writable, WriteDurability durability,
                          uint64_t* deferred_generation, const ledger::PutClasses& classes) {
  if (_role != domain::Role::member) throw std::logic_error("a blind store holds ciphertext only: put_sealed");
  if (!writable.empty() && (writable.data() != data.data() || writable.size() != data.size()))
    throw std::logic_error("a put sealed in place is sealed in its own bytes");
  if (object_id(data) != id) throw std::runtime_error("object hash mismatch");
  ledger::HeldLedger::check(classes);
  await_accounting();
  ObjectLock object_guard(_object_locks.mutex(id));
  Lock lock(_mutex);
  wait_for_accounting(lock);

  bool pack = false;
  // A copy found corrupt is stored again: the object stays held, of the classes it has, unless
  // that fails with its file gone.
  bool replaced = false;
  struct RecordLoss {
    ledger::HeldLedger* ledger;
    const ObjectId& id;
    bool file_gone = false;
    ~RecordLoss() {
      if (ledger && file_gone) ledger->record(id, false);
    }
  } loss{_ledger.get(), id};
  if (_packed.contains(id)) {
    std::optional<Bytes> existing;
    try {
      existing = get_packed_locked(id, lock);
    } catch (...) {
      existing.reset();
    }
    if (existing && existing->size() == data.size() && std::equal(existing->begin(), existing->end(), data.begin())) {
      const uint64_t generation = renew_locked(id, lock);
      note_classes_locked(id, classes);
      if (deferred_generation) *deferred_generation = generation;
      if (durability == WriteDurability::immediate && generation) {
        lock.unlock();
        _durability_domain->await_durable(generation, DurabilityUrgency::immediate);
      }
      return true;
    }
    // A corrupt packed record is superseded by the new record. The old bytes
    // stay dead until compaction; no in-place rewrite can damage neighbours.
    pack = true;
    replaced = true;
  } else {
    const auto file = path(id);
    lock.unlock();
    const bool loose_exists = std::filesystem::exists(file);
    lock.lock();
    if (loose_exists) {
      std::optional<LooseStamp> remembered;
      if (const auto verified = _verified_loose.find(id); verified != _verified_loose.end()) remembered = verified->second.stamp;
      std::optional<Bytes> existing;
      lock.unlock();
      const auto current_stamp = loose_stamp(file);
      const bool verified_fast = remembered && current_stamp && *remembered == *current_stamp;
      if (verified_fast) {
        _loose_reaffirmation_fast_paths.fetch_add(1, std::memory_order_relaxed);
      } else {
        _loose_reaffirmation_full_validations.fetch_add(1, std::memory_order_relaxed);
        try {
          existing = open_loose(id, _files.read(file));
        } catch (...) {
          existing.reset();
        }
      }
      if (verified_fast || (existing && existing->size() == data.size() && std::equal(existing->begin(), existing->end(), data.begin()))) {
        set_loose_time(file);
        const auto touched_stamp = loose_stamp(file);
        lock.lock();
        if (touched_stamp)
          remember_verified_loose_locked(id, *touched_stamp);
        else
          forget_verified_loose_locked(id);
        note_classes_locked(id, classes);
        reap_durable_generations_locked();
        uint64_t generation = 0;
        if (const auto found = _provisional_generations.find(id); found != _provisional_generations.end()) generation = found->second;
        if (deferred_generation) *deferred_generation = generation;
        if (durability == WriteDurability::immediate && _durability_domain && generation > _durability_domain->durable_generation()) {
          lock.unlock();
          _durability_domain->await_durable(generation, DurabilityUrgency::immediate);
        }
        return true;
      }

      // Keep the strong put acknowledgement: an object corrupted from outside
      // is replaced by the bytes supplied rather than trusted merely because
      // its content-addressed name exists.
      lock.lock();
      if (!remove_locked(id, lock, true)) {
        lock.unlock();
        const bool still_exists = std::filesystem::exists(file);
        lock.lock();
        if (still_exists) throw std::runtime_error("cannot replace corrupt local object");
      }
      replaced = true;
      loss.file_gone = true;
    }
    pack = _pack_threshold && data.size() <= _pack_threshold;
  }

  // Room first, as Macha's put (local_store.cpp:1099-1113 at f0597a4): a put refused
  // for room seals nothing, so a pool at capacity does not encrypt every write once a
  // backend it spills through. The ciphertext is the plaintext's size.
  if (!physical_space_available_locked((pack ? pack_header_size : loose_header_size) + data.size())) return false;
  // Sealed under the object's lock with the index free, as the install is: in the
  // caller's bytes when it gave them, which are opened again if the record is not
  // written, so the plaintext is the caller's once more.
  SealedObject sealed;
  // A ciphertext sealed into the node's pool goes back to it however the write ends.
  struct GiveBack {
    const std::shared_ptr<dannan::sched::BufferPool>& pool;
    Bytes& bytes;
    ~GiveBack() {
      if (pool) pool->give(std::move(bytes));
    }
  } give_back{_buffers, sealed.ciphertext};
  SealedRecord record;
  const bool in_place = !writable.empty();
  {
    Unlocked unlocked(lock, _mutex);
    if (in_place) {
      const auto sealed_here = seal_object_in_place(*_key, _sealing, id, writable);
      _seals.fetch_add(1, std::memory_order_relaxed);
      record = {writable.size(), sealed_here.nonce, sealed_here.tag, writable};
    } else {
      sealed = seal(id, data);
      record = record_of(sealed);
    }
  }
  const auto unseal = [&] {
    if (in_place) open_object_in_place(*_key, _sealing, id, record.nonce, record.tag, writable, record.plain_size);
  };
  uint64_t generation = 0;
  bool stored = false;
  try {
    stored = pack ? put_packed_locked(id, record, classes, !replaced, generation, lock) : put_loose_locked(id, record, classes, !replaced, generation, lock);
  } catch (...) {
    unseal();
    throw;
  }
  if (!stored) {
    unseal();
    return false;
  }
  loss.file_gone = false;
  if (deferred_generation) *deferred_generation = generation;
  if (durability == WriteDurability::immediate && generation) {
    lock.unlock();
    _durability_domain->await_durable(generation, DurabilityUrgency::immediate);
  }
  return true;
}

std::optional<Bytes> LocalStore::get(const ObjectId& id) const {
  std::optional<Bytes> plain;
  if (!get_into(id, [&](uint64_t size) { return std::span<uint8_t>(plain.emplace(size)); })) return std::nullopt;
  return plain;
}

bool LocalStore::get_into(const ObjectId& id, const Destination& into) const {
  if (_role != domain::Role::member) throw std::logic_error("a blind store holds ciphertext only: get_sealed");
  ObjectLock object_guard(_object_locks.mutex(id));
  Lock lock(_mutex);
  if (_packed.contains(id)) return get_packed_locked(id, into, lock);
  const auto file = path(id);
  lock.unlock();
  if (!get_loose(id, file, into)) return false;
  if (const auto stamp = loose_stamp(file)) {
    lock.lock();
    remember_verified_loose_locked(id, *stamp);
    // A file the ledger does not list (a crash between the file and its
    // record) is recorded by the read that finds it.
    const bool unlisted = _ledger && _ledger->seeded() && !_ledger->held(id).value_or(true);
    if (unlisted) _ledger->record(id, true);
    lock.unlock();
    if (unlisted) flush_ledger();
  }
  return true;
}

std::optional<bool> LocalStore::presence_from_index(const ObjectId& id) const {
  dannan::contract::NoIoRegion no_io_region;
  Lock lock(_mutex);
  if (_packed.contains(id)) return true;
  if (const auto known = _presence.answer(id); known != PresenceIndex::Answer::unknown) return known == PresenceIndex::Answer::present;
  return std::nullopt;
}

bool LocalStore::presence_authoritative() const {
  Lock lock(_mutex);
  return _presence.authoritative();
}

bool LocalStore::has(const ObjectId& id) const noexcept {
  try {
    // Once the ledger is seeded it is the answer, packs aside.
    if (_ledger && _ledger->seeded()) {
      {
        Lock lock(_mutex);
        if (_packed.contains(id)) return true;
      }
      return _ledger->held(id).value_or(false);
    }
    // After warm-up the index is the answer. A put publishes presence only
    // once its file is installed, so a put in progress reads as absent,
    // never as half-written; nothing else writes objects.
    if (const auto known = presence_from_index(id)) return *known;
    // Before warm-up has listed the store, a miss is asked of the device,
    // under the object's lock so a put of it is not seen midway.
    ObjectLock object_guard(_object_locks.mutex(id));
    {
      Lock lock(_mutex);
      if (_packed.contains(id) || _presence.answer(id) == PresenceIndex::Answer::present) return true;
    }
    std::error_code error;
    const auto size = std::filesystem::file_size(path(id), error);
    const bool present = !error && size > 0;
    if (present) {
      Lock lock(_mutex);
      _presence.observed(id);
      if (_ledger) _ledger->record(id, true);
    }
    return present;
  } catch (...) {
    return false;
  }
}

bool LocalStore::valid(const ObjectId& id) const noexcept {
  try {
    if (_role != domain::Role::member) {
      const auto sealed = get_sealed(id);
      return sealed && sealed->ciphertext.size() == sealed->plain_size;
    }
    return get(id).has_value();
  } catch (...) {
    return false;
  }
}

std::optional<Bytes> LocalStore::look(const ObjectId& id) const {
  if (_role != domain::Role::member) throw std::logic_error("a blind store holds ciphertext only: get_sealed");
  ObjectLock object_guard(_object_locks.mutex(id));
  std::filesystem::path file;
  {
    Lock lock(_mutex);
    if (_packed.contains(id)) return get_packed_locked(id, lock);
    file = path(id);
  }
  std::error_code sized;
  const auto file_size = std::filesystem::file_size(file, sized);
  if (sized == std::errc::no_such_file_or_directory) return std::nullopt;
  if (sized) throw std::runtime_error("cannot size object: " + sized.message());
  if (file_size == 0) return std::nullopt;
  std::optional<Bytes> plain;
  get_loose_sized(id, file, file_size, [&](uint64_t size) { return std::span<uint8_t>(plain.emplace(size)); });
  return plain;
}

LocalStore::CopyState LocalStore::look_at(const ObjectId& id) const noexcept {
  try {
    if (_role != domain::Role::member) {
      const auto sealed = get_sealed(id);
      if (!sealed) return CopyState::none;
      return sealed->ciphertext.size() == sealed->plain_size ? CopyState::opens : CopyState::broken;
    }
    return look(id) ? CopyState::opens : CopyState::none;
  } catch (const ObjectCorrupt&) {
    return CopyState::broken;
  } catch (...) {
    return CopyState::unread;
  }
}

void LocalStore::note_classes_locked(const ObjectId& id, const ledger::PutClasses& classes) {
  if (_ledger && classes.said != ledger::PutClasses::Said::nothing) _ledger->record_put(id, classes, false);
}

bool LocalStore::remove_locked(const ObjectId& id, Lock& lock, bool replacing) {
  forget_verified_loose_locked(id);
  if (const auto found = _packed.find(id); found != _packed.end()) {
    if (_mode != LocalStoreMode::ephemeral) ensure_accounting_dirty(lock);
    uint64_t tomb_size = 0;
    PackEntry tomb;
    append_pack_record_locked(pack_remove, id, {}, _wall.unix_ms(), &tomb, &tomb_size, lock);
    // The append released _mutex: find the entry again.
    const auto current = _packed.find(id);
    if (current != _packed.end()) {
      _pack_dead_bytes += current->second.record_size;
      note_dead_put_locked(id, current->second.file);
      _packed.erase(current);
    }
    note_remove_locked(id, tomb.file, tomb_size);
    if (_ledger) _ledger->record(id, false);
    _losses.fetch_add(1, std::memory_order_release);
    _used.fetch_add(tomb_size, std::memory_order_relaxed);
    _provisional_generations.erase(id);
    if (_mode != LocalStoreMode::ephemeral && _durability_domain) {
      const auto generation = _durability_domain->complete_mutation(tomb.file, _packs);
      _last_mutation_generation = std::max(_last_mutation_generation, generation);
    }
    return true;
  }

  const auto file = path(id);
  std::error_code error;
  uintmax_t size = 0;
  {
    Unlocked unlocked(lock, _mutex);
    size = std::filesystem::file_size(file, error);
  }
  if (error) return false;
  if (_mode != LocalStoreMode::ephemeral) ensure_accounting_dirty(lock);
  bool removed = false;
  uint64_t generation = 0;
  {
    Unlocked unlocked(lock, _mutex);
    removed = std::filesystem::remove(file, error);
    if (removed && !error && _mode != LocalStoreMode::ephemeral && _durability_domain)
      generation = _durability_domain->complete_mutation({}, file.parent_path());
  }
  if (error || !removed) return false;
  if (_ledger && !replacing) _ledger->record(id, false);
  _losses.fetch_add(1, std::memory_order_release);
  const auto before = _used.fetch_sub(size, std::memory_order_relaxed);
  if (size > before) {
    _used.fetch_add(size, std::memory_order_relaxed);
    throw std::runtime_error("local accounting underflow");
  }
  _provisional_generations.erase(id);
  if (generation) _last_mutation_generation = std::max(_last_mutation_generation, generation);
  return true;
}

bool LocalStore::put(const ObjectId& id, std::span<const uint8_t> data, const ledger::PutClasses& classes) {
  const auto stored = put_impl(id, data, {}, WriteDurability::immediate, nullptr, classes);
  flush_ledger();
  return stored;
}

std::optional<uint64_t> LocalStore::put_deferred(const ObjectId& id, std::span<const uint8_t> data, const ledger::PutClasses& classes) {
  uint64_t generation = 0;
  const auto stored = put_impl(id, data, {}, WriteDurability::deferred, &generation, classes);
  flush_ledger();
  if (!stored) return std::nullopt;
  return generation;
}

bool LocalStore::put_in_place(const ObjectId& id, std::span<uint8_t> data, const ledger::PutClasses& classes) {
  const auto stored = put_impl(id, data, data, WriteDurability::immediate, nullptr, classes);
  flush_ledger();
  return stored;
}

std::optional<uint64_t> LocalStore::put_deferred_in_place(const ObjectId& id, std::span<uint8_t> data, const ledger::PutClasses& classes) {
  uint64_t generation = 0;
  const auto stored = put_impl(id, data, data, WriteDurability::deferred, &generation, classes);
  flush_ledger();
  if (!stored) return std::nullopt;
  return generation;
}

void LocalStore::durability_barrier(uint64_t required_generation, DurabilityUrgency urgency) {
  if (_mode == LocalStoreMode::ephemeral || !_durability_domain || !required_generation) return;
  _durability_domain->await_durable(required_generation, urgency);
}

void LocalStore::durability_barrier() {
  if (_mode == LocalStoreMode::ephemeral || !_durability_domain) return;
  uint64_t generation = 0;
  {
    Lock lock(_mutex);
    generation = _last_mutation_generation;
  }
  if (generation) _durability_domain->await_durable(generation, DurabilityUrgency::immediate);
}

uint64_t LocalStore::durable_generation() const { return _durability_domain ? _durability_domain->durable_generation() : 0; }

uint64_t LocalStore::durability_domain_id() const noexcept { return _durability_domain ? _durability_domain->id() : 0; }

bool LocalStore::remove(const ObjectId& id) {
  bool removed = false;
  await_accounting();
  {
    ObjectLock object_guard(_object_locks.mutex(id));
    Lock lock(_mutex);
    wait_for_accounting(lock);
    removed = remove_locked(id, lock);
  }
  flush_ledger();
  return removed;
}

bool LocalStore::remove_if_older_than(const ObjectId& id, std::chrono::milliseconds age) {
  await_accounting();
  const bool removed = [&] {
    ObjectLock object_guard(_object_locks.mutex(id));
    Lock lock(_mutex);
    wait_for_accounting(lock);
    if (const auto found = _packed.find(id); found != _packed.end()) {
      const auto now = _wall.unix_ms();
      if (now < found->second.touched_unix_ms || now - found->second.touched_unix_ms < static_cast<uint64_t>(age.count())) return false;
      return remove_locked(id, lock);
    }
    lock.unlock();
    std::error_code error;
    const auto modified = std::filesystem::last_write_time(path(id), error);
    if (error || age_ms(modified) < age.count()) return false;
    lock.lock();
    return remove_locked(id, lock);
  }();
  flush_ledger();
  return removed;
}

std::vector<ObjectId> LocalStore::list() const {
  std::vector<ObjectId> out;
  Cursor cursor;
  bool exhausted = false;
  while (!exhausted)
    if (const auto id = next_object(cursor, exhausted)) out.push_back(*id);
  return out;
}

std::optional<ObjectId> LocalStore::next_object(Cursor& cursor, bool& exhausted) const {
  exhausted = false;
  if (!cursor.packed_done) {
    Lock lock(_mutex);
    const auto it = cursor.packed_after ? _packed.upper_bound(*cursor.packed_after) : _packed.begin();
    if (it != _packed.end()) {
      cursor.packed_after = it->first;
      return it->first;
    }
    cursor.packed_done = true;
  }

  std::error_code error;
  if (!cursor.loose_initialized) {
    cursor.iterator = std::filesystem::recursive_directory_iterator(_objects, std::filesystem::directory_options::skip_permission_denied, error);
    cursor.loose_initialized = true;
    if (error) {
      cursor = {};
      exhausted = true;
      return std::nullopt;
    }
  }
  const std::filesystem::recursive_directory_iterator end;
  while (cursor.iterator != end) {
    const auto entry = *cursor.iterator;
    cursor.iterator.increment(error);
    if (error) {
      cursor = {};
      exhausted = true;
      return std::nullopt;
    }
    std::error_code type_error;
    if (!entry.is_regular_file(type_error) || type_error) continue;
    const auto name = entry.path().filename().string();
    if (name.size() != 68 || name.compare(64, 4, ".obj") != 0) continue;
    const auto bytes = dannan::encoding::unhex(name.substr(0, 64));
    if (!bytes || bytes->size() != 32) continue;
    ObjectId id;
    std::copy(bytes->begin(), bytes->end(), id.bytes.begin());
    return id;
  }
  cursor = {};
  exhausted = true;
  return std::nullopt;
}

std::filesystem::path LocalStore::object_path(const ObjectId& id) const {
  Lock lock(_mutex);
  if (const auto found = _packed.find(id); found != _packed.end()) return found->second.file;
  return path(id);
}

uint64_t LocalStore::stored_size(const ObjectId& id) const {
  ObjectLock object_guard(_object_locks.mutex(id));
  {
    Lock lock(_mutex);
    if (const auto found = _packed.find(id); found != _packed.end()) return found->second.record_size;
  }
  std::error_code error;
  const auto size = std::filesystem::file_size(path(id), error);
  return error ? 0 : size;
}

uint64_t LocalStore::payload_size(const ObjectId& id) const {
  ObjectLock object_guard(_object_locks.mutex(id));
  {
    Lock lock(_mutex);
    if (const auto found = _packed.find(id); found != _packed.end()) return found->second.payload_size;
  }
  // A loose file is its header and then the ciphertext, as long as the plaintext.
  std::error_code error;
  const auto size = std::filesystem::file_size(path(id), error);
  return error || size < loose_header_size ? 0 : size - loose_header_size;
}

std::filesystem::file_time_type LocalStore::last_write(const ObjectId& id) const {
  ObjectLock object_guard(_object_locks.mutex(id));
  {
    Lock lock(_mutex);
    if (const auto found = _packed.find(id); found != _packed.end()) return file_time_from_unix_ms(found->second.touched_unix_ms);
  }
  std::error_code error;
  const auto time = std::filesystem::last_write_time(path(id), error);
  return error ? std::filesystem::file_time_type::min() : time;
}

bool LocalStore::touch(const ObjectId& id) {
  await_accounting();
  ObjectLock object_guard(_object_locks.mutex(id));
  Lock lock(_mutex);
  wait_for_accounting(lock);
  if (!here_locked(id, lock)) return false;
  (void)renew_locked(id, lock);
  return true;
}

std::vector<ObjectId> LocalStore::renew(std::span<const ObjectId> ids) {
  std::vector<ObjectId> wanted(ids.begin(), ids.end());
  std::sort(wanted.begin(), wanted.end());
  wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());
  await_accounting();
  std::vector<ObjectId> absent;
  uint64_t generation = 0;
  for (const auto& id : wanted) {
    ObjectLock object_guard(_object_locks.mutex(id));
    Lock lock(_mutex);
    wait_for_accounting(lock);
    if (here_locked(id, lock))
      generation = std::max(generation, renew_locked(id, lock));
    else
      absent.push_back(id);
  }
  // One wait for them all: the highest generation covers the rest.
  if (generation) _durability_domain->await_durable(generation, DurabilityUrgency::immediate);
  return absent;
}

bool LocalStore::older_than(const ObjectId& id, std::chrono::milliseconds age) const {
  ObjectLock object_guard(_object_locks.mutex(id));
  {
    Lock lock(_mutex);
    if (const auto found = _packed.find(id); found != _packed.end()) {
      const auto now = _wall.unix_ms();
      return now >= found->second.touched_unix_ms && now - found->second.touched_unix_ms > static_cast<uint64_t>(age.count());
    }
  }
  std::error_code error;
  const auto time = std::filesystem::last_write_time(path(id), error);
  if (error) return false;
  return age_ms(time) > age.count();
}

std::optional<std::chrono::milliseconds> LocalStore::untouched_for(const ObjectId& id) const {
  ObjectLock object_guard(_object_locks.mutex(id));
  {
    Lock lock(_mutex);
    if (const auto found = _packed.find(id); found != _packed.end()) {
      const auto now = _wall.unix_ms();
      const auto touched = found->second.touched_unix_ms;
      return std::chrono::milliseconds(now > touched ? now - touched : 0);
    }
  }
  std::error_code error;
  const auto time = std::filesystem::last_write_time(path(id), error);
  if (error) return std::nullopt;
  return std::chrono::milliseconds(std::max<int64_t>(age_ms(time), 0));
}

bool LocalStore::is_packed(const ObjectId& id) const {
  ObjectLock object_guard(_object_locks.mutex(id));
  Lock lock(_mutex);
  return _packed.contains(id);
}

std::filesystem::file_time_type LocalStore::wall_file_time() const { return file_time_from_unix_ms(_wall.unix_ms()); }

int64_t LocalStore::age_ms(std::filesystem::file_time_type time) const { return static_cast<int64_t>(_wall.unix_ms()) - unix_ms_of(time); }

void LocalStore::note_dead_put_locked(const ObjectId& id, const std::filesystem::path& pack) {
  const auto sequence = pack_sequence(pack.filename().string());
  drop_touch_locked(id);
  if (!sequence) return;
  auto& packs = _dead_put_packs[id];
  if (std::find(packs.begin(), packs.end(), *sequence) != packs.end()) return;
  packs.push_back(*sequence);
  _dead_puts_in_pack[*sequence].push_back(id);
}

void LocalStore::note_touch_locked(const ObjectId& id, const std::filesystem::path& pack, uint64_t bytes) {
  const auto sequence = pack_sequence(pack.filename().string());
  drop_touch_locked(id);
  if (!sequence) {
    _pack_dead_bytes += bytes;
    return;
  }
  _needed_touches[id] = NeededRecord{*sequence, bytes};
}

void LocalStore::note_touch_record_locked(const ObjectId& id, uint64_t touched_ms, const std::filesystem::path& pack, uint64_t bytes) {
  const auto found = _packed.find(id);
  if (found == _packed.end()) {
    _pack_dead_bytes += bytes;
    return;
  }
  found->second.touched_unix_ms = touched_ms;
  if (found->second.file == pack) {
    // The put shares the pack: compaction rewrites it with this age.
    drop_touch_locked(id);
    _pack_dead_bytes += bytes;
    return;
  }
  note_touch_locked(id, pack, bytes);
}

void LocalStore::drop_touch_locked(const ObjectId& id) {
  if (const auto needed = _needed_touches.find(id); needed != _needed_touches.end()) {
    _pack_dead_bytes += needed->second.bytes;
    _needed_touches.erase(needed);
  }
}

void LocalStore::note_remove_locked(const ObjectId& id, const std::filesystem::path& pack, uint64_t bytes) {
  const auto sequence = pack_sequence(pack.filename().string());
  if (!sequence || !_dead_put_packs.contains(id)) {
    _pack_dead_bytes += bytes;
    return;
  }
  // The newest remove keeps the id removed; an earlier one is dead from here.
  if (const auto earlier = _needed_removes.find(id); earlier != _needed_removes.end()) _pack_dead_bytes += earlier->second.bytes;
  _needed_removes[id] = NeededRecord{*sequence, bytes};
}

void LocalStore::note_put_locked(const ObjectId& id) {
  if (const auto needed = _needed_removes.find(id); needed != _needed_removes.end()) {
    _pack_dead_bytes += needed->second.bytes;
    _needed_removes.erase(needed);
  }
}

void LocalStore::forget_pack_locked(uint64_t sequence) {
  const auto found = _dead_puts_in_pack.find(sequence);
  if (found != _dead_puts_in_pack.end()) {
    for (const auto& id : found->second) {
      auto packs = _dead_put_packs.find(id);
      if (packs == _dead_put_packs.end()) continue;
      std::erase(packs->second, sequence);
      if (!packs->second.empty()) continue;
      _dead_put_packs.erase(packs);
      // No dead put of the id is left: its remove keeps nothing removed now.
      if (const auto needed = _needed_removes.find(id); needed != _needed_removes.end() && needed->second.pack != sequence) {
        _pack_dead_bytes += needed->second.bytes;
        _needed_removes.erase(needed);
      }
    }
    _dead_puts_in_pack.erase(found);
  }
  // Records still placed in the pack went with it, their bytes counted in its size.
  std::erase_if(_needed_removes, [&](const auto& entry) { return entry.second.pack == sequence; });
  std::erase_if(_needed_touches, [&](const auto& entry) { return entry.second.pack == sequence; });
}

std::map<std::filesystem::path, uint64_t> LocalStore::needed_record_bytes_locked() const {
  std::map<std::filesystem::path, uint64_t> out;
  for (const auto& [id, needed] : _needed_removes) out[_packs / pack_name(needed.pack)] += needed.bytes;
  for (const auto& [id, needed] : _needed_touches) out[_packs / pack_name(needed.pack)] += needed.bytes;
  return out;
}

bool LocalStore::compact_packs_locked(Lock& lock) {
  if (!_pack_threshold || _pack_dead_bytes == 0) return true;
  // A record written but not yet indexed would count as dead below, and its pack
  // could be compacted away under it (a put lost, a removed object back at the
  // next start). Holding _pack_io_mutex, no append can start; those written need
  // only _mutex, which the wait lets go, to be indexed.
  _appends_indexed_cv.wait(lock.native(), [&]() DANNAN_REQUIRES(_mutex) { return _unindexed_appends.load(std::memory_order_acquire) == 0; });

  struct PackUsage {
    std::filesystem::path file;
    uint64_t size = 0;
    uint64_t live = 0;
    uint64_t dead = 0;
  };

  std::map<std::filesystem::path, uint64_t> live_by_pack;
  for (const auto& [id, entry] : _packed) {
    auto& live = live_by_pack[entry.file];
    if (entry.record_size > std::numeric_limits<uint64_t>::max() - live) throw std::runtime_error("pack compaction live-size overflow");
    live += entry.record_size;
  }
  for (const auto& [file, bytes] : needed_record_bytes_locked()) {
    auto& live = live_by_pack[file];
    if (bytes > std::numeric_limits<uint64_t>::max() - live) throw std::runtime_error("pack compaction live-size overflow");
    live += bytes;
  }
  const auto packed_snapshot = _packed;

  std::vector<PackUsage> packs;
  uint64_t total_dead = 0;
  std::optional<PackUsage> victim;
  bool space_available = true;
  {
    Unlocked unlocked(lock, _mutex);
    for (const auto& [file, size] : _files.list(_packs)) {
      if (!pack_sequence(file.filename().string())) continue;
      const auto found = live_by_pack.find(file);
      const uint64_t live = found == live_by_pack.end() ? 0 : found->second;
      if (live > size) throw std::runtime_error("pack live accounting exceeds physical pack size");
      const uint64_t dead = size - live;
      if (dead > std::numeric_limits<uint64_t>::max() - total_dead) throw std::runtime_error("pack dead-size overflow");
      total_dead += dead;
      packs.push_back({file, size, live, dead});
    }

    // The cached counter is only an admission hint; recompute from the index
    // so an interrupted compaction cannot leave dead bytes hidden.
    const auto most_dead = std::max_element(packs.begin(), packs.end(), [](const PackUsage& a, const PackUsage& b) {
      if (a.dead != b.dead) return a.dead < b.dead;
      return a.size < b.size;
    });
    if (most_dead != packs.end() && most_dead->dead != 0) {
      victim = *most_dead;
      // At most one source pack per call, so temporary space is bounded by
      // that pack's live bytes.
      std::error_code space_error;
      const auto space = std::filesystem::space(_root, space_error);
      if (space_error) throw std::runtime_error("cannot inspect free space for pack compaction: " + space_error.message());
      space_available = victim->live <= space.available && _reserve_free <= space.available - victim->live;
    }
  }
  if (!victim) {
    _pack_dead_bytes = 0;
    return true;
  }
  if (!space_available) return false;
  const auto victim_sequence = pack_sequence(victim->file.filename().string());
  if (!victim_sequence) throw std::runtime_error("pack compaction victim has no sequence");

  // The victim's removes and touches, as replay reads them: a damaged span is
  // skipped as replay skips it, a torn tail ends the pack.
  std::vector<PackHeader> marks;
  {
    Unlocked unlocked(lock, _mutex);
    const int fd = ::open(victim->file.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) throw std::runtime_error("cannot open pack for compaction: " + std::string(std::strerror(errno)));
    uint64_t offset = 0;
    while (offset < victim->size && victim->size - offset >= pack_header_size) {
      const auto bytes = read_all_at(fd, pack_header_size, offset);
      if (!bytes) {
        ::close(fd);
        throw std::runtime_error("cannot read pack header during compaction");
      }
      const auto header = decode_pack_header(*bytes);
      if (!header) {
        const auto next = find_next_pack_header(fd, offset + 1, victim->size);
        if (!next) break;
        offset = *next;
        continue;
      }
      const uint64_t total = pack_header_size + header->payload_size;
      if (total > victim->size - offset) break;
      if (header->type != pack_put) marks.push_back(*header);
      offset += total;
    }
    ::close(fd);
  }

  // Carried into the replacement: the remove keeping an id removed while a put of
  // it survives in another pack, and the touch giving a live object put elsewhere
  // its age. The live puts are rewritten with their age, so no touch is needed for
  // them.
  struct Carried {
    ObjectId id;
    uint8_t type = 0;
    Bytes record;
  };
  std::vector<Carried> carried;
  {
    std::set<std::pair<uint8_t, ObjectId>> seen;
    for (const auto& mark : marks) {
      if (seen.contains({mark.type, mark.id})) continue;
      if (mark.type == pack_remove) {
        const auto needed = _needed_removes.find(mark.id);
        if (needed == _needed_removes.end() || needed->second.pack != *victim_sequence || _packed.contains(mark.id)) continue;
        const auto dead = _dead_put_packs.find(mark.id);
        if (dead == _dead_put_packs.end() || std::all_of(dead->second.begin(), dead->second.end(), [&](uint64_t pack) { return pack == *victim_sequence; }))
          continue;
        auto record = encode_pack_header(mark);
        record.resize(pack_header_size + mark.payload_size);
        carried.push_back({mark.id, pack_remove, std::move(record)});
      } else if (mark.type == pack_touch) {
        const auto needed = _needed_touches.find(mark.id);
        if (needed == _needed_touches.end() || needed->second.pack != *victim_sequence) continue;
        const auto live = _packed.find(mark.id);
        if (live == _packed.end() || live->second.file == victim->file) continue;
        auto touch = mark;
        touch.touched_ms = live->second.touched_unix_ms;
        auto record = encode_pack_header(touch);
        record.resize(pack_header_size + touch.payload_size);
        carried.push_back({mark.id, pack_touch, std::move(record)});
      } else {
        continue;
      }
      seen.insert({mark.type, mark.id});
    }
  }

  std::vector<std::pair<ObjectId, PackEntry>> victim_entries;
  for (const auto& [id, entry] : packed_snapshot)
    if (entry.file == victim->file) victim_entries.push_back({id, entry});

  std::filesystem::path replacement;
  uint64_t replacement_sequence = 0;
  uint64_t replacement_size = 0;
  std::map<ObjectId, PackEntry> rebuilt;
  if (!victim_entries.empty() || !carried.empty()) {
    Unlocked unlocked(lock, _mutex);
    std::filesystem::path temp;
    int fd = -1;
    try {
      replacement_sequence = _next_pack_sequence++;
      replacement = _packs / pack_name(replacement_sequence);
      temp = _packs / (".compact-" + std::to_string(::getpid()) + "-" + std::to_string(replacement_sequence) + ".tmp");
      fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
      if (fd < 0) throw std::runtime_error("cannot create compacted pack: " + std::string(std::strerror(errno)));

      for (const auto& [id, old_entry] : victim_entries) {
        if (old_entry.payload_offset < pack_header_size || old_entry.record_size != pack_header_size + old_entry.payload_size)
          throw std::runtime_error("invalid packed object offset during compaction");
        const auto payload = _files.read_at(victim->file, old_entry.payload_offset, static_cast<size_t>(old_entry.payload_size));
        if (!payload) throw std::runtime_error("short live pack record during compaction");
        // The put carries the object's age, touches included, so replay needs no
        // touch for it. The age is outside the seal; only the checksum changes.
        PackHeader header;
        header.type = pack_put;
        header.touched_ms = old_entry.touched_unix_ms;
        header.id = id;
        header.plain_size = old_entry.plain_size;
        header.payload_size = old_entry.payload_size;
        header.nonce = old_entry.nonce;
        header.tag = old_entry.tag;
        write_all(fd, encode_pack_header(header));
        write_all(fd, *payload);

        auto next = old_entry;
        next.file = replacement;
        next.payload_offset = replacement_size + pack_header_size;
        rebuilt.emplace(id, std::move(next));
        replacement_size += old_entry.record_size;
      }
      for (const auto& record : carried) {
        write_all(fd, record.record);
        replacement_size += record.record.size();
      }

      if (::fsync(fd) != 0) throw std::runtime_error("cannot sync compacted pack: " + std::string(std::strerror(errno)));
      _own_syncs.fetch_add(1, std::memory_order_relaxed);
      if (::close(fd) != 0) {
        fd = -1;
        throw std::runtime_error("cannot close compacted pack: " + std::string(std::strerror(errno)));
      }
      fd = -1;
      if (::rename(temp.c_str(), replacement.c_str()) != 0) throw std::runtime_error("cannot install compacted pack: " + std::string(std::strerror(errno)));
      temp.clear();
      sync_directory(_packs);
    } catch (...) {
      if (fd >= 0) ::close(fd);
      if (!temp.empty()) {
        std::error_code ignored;
        std::filesystem::remove(temp, ignored);
      }
      throw;
    }
  }

  if (_mode != LocalStoreMode::ephemeral) ensure_accounting_dirty(lock);

  const auto before = _used.load(std::memory_order_relaxed);
  if (replacement_size > std::numeric_limits<uint64_t>::max() - before) throw std::runtime_error("pack compaction accounting overflow");
  _used.store(before + replacement_size, std::memory_order_relaxed);

  // The installed replacement has a strictly newer sequence than every
  // existing pack. Point the live index at it before removing the victim; a
  // failed unlink then leaves only harmless dead duplicate bytes.
  for (auto& [id, entry] : rebuilt) _packed[id] = std::move(entry);

  if (!replacement.empty() && replacement_size < _pack_target_size) {
    _active_pack = replacement;
    _active_pack_size = replacement_size;
  } else {
    _active_pack.clear();
    _active_pack_size = 0;
  }

  // Readers that selected the victim before the index switch may not have
  // opened it yet; no new reader can select it after the switch above.
  _pack_readers_cv.wait(lock.native(), [&]() DANNAN_REQUIRES(_mutex) {
    const auto active = _active_pack_readers.find(victim->file);
    return active == _active_pack_readers.end() || active->second == 0;
  });

  std::error_code remove_error;
  bool removed = false;
  uint64_t generation = 0;
  {
    Unlocked unlocked(lock, _mutex);
    removed = std::filesystem::remove(victim->file, remove_error);
    if (remove_error || !removed) {
      // Every record in the old victim is now superseded by the newer copy
      // (or was already dead), so the whole old pack is dead and a later
      // bounded compaction retries it.
      _logger.warn("cannot remove compacted source pack path=" + victim->file.string() + (remove_error ? " error=" + remove_error.message() : ""));
    }
    sync_directory(_packs);
    if (_mode != LocalStoreMode::ephemeral && _durability_domain) generation = _durability_domain->complete_mutation({}, _packs);
  }
  if (remove_error || !removed) {
    _pack_dead_bytes = total_dead - victim->dead + victim->size;
  } else {
    const auto current_used = _used.fetch_sub(victim->size, std::memory_order_relaxed);
    if (victim->size > current_used) {
      _used.fetch_add(victim->size, std::memory_order_relaxed);
      throw std::runtime_error("pack compaction accounting underflow");
    }
    _pack_dead_bytes = total_dead - victim->dead;
  }
  // What the replacement now keeps, and what no longer needs keeping.
  for (const auto& record : carried) {
    auto& needed = record.type == pack_remove ? _needed_removes : _needed_touches;
    needed[record.id] = NeededRecord{replacement_sequence, record.record.size()};
  }
  for (const auto& [id, entry] : rebuilt) drop_touch_locked(id);
  if (!remove_error && removed) forget_pack_locked(*victim_sequence);
  if (generation) _last_mutation_generation = std::max(_last_mutation_generation, generation);
  return !remove_error && removed;
}

bool LocalStore::compact_packs(std::stop_token stop) {
  Lock pack_io_lock(_pack_io_mutex);
  Lock lock(_mutex);
  if (!wait_for_accounting(lock, stop, true)) return false;
  return compact_packs_locked(lock);
}

void LocalStore::wait_for_accounting(Lock& lock) const { (void)wait_for_accounting(lock, {}); }

void LocalStore::await_accounting() const {
  // Before the object's lock, never under it: the scan takes object locks as
  // it walks, so a writer waiting for the scan while holding one (as Macha's
  // put and remove do) waits for ever once the scan reaches that object.
  Lock lock(_mutex);
  wait_for_accounting(lock);
}

bool LocalStore::wait_for_accounting(Lock& lock, std::stop_token stop, bool exact) const {
  // Ordinary puts and removes go on with a checkpoint's estimate; only a
  // caller that needs the reconciled figure (compaction) waits for the walk.
  if (!exact && _accounting_estimate.load(std::memory_order_acquire) && !_scan_failed.load(std::memory_order_acquire)) return true;
  // The stop wakes it through the token: a callback notifying without the
  // mutex could fall between this check and the sleep and be lost.
  _accounting_cv.wait(lock.native(), stop, [this] { return _scan_complete.load(std::memory_order_acquire) || _scan_failed.load(std::memory_order_acquire); });
  if (stop.stop_requested()) return false;
  if (_scan_failed.load(std::memory_order_acquire)) throw std::runtime_error("storage accounting reconciliation failed");
  return true;
}

LocalStore::VerifyResult LocalStore::verify_step(size_t directories) {
  VerifyResult result;
  if (!_ledger || !_ledger->seeded()) {
    result.complete = true;
    return result;
  }
  std::vector<ObjectId> missing;
  uint32_t next = _ledger->verify_next();
  while (result.directories < directories && !result.complete) {
    const auto prefix = static_cast<uint16_t>(next);
    next = (next + 1) & 0xffff;
    result.complete = next == 0;
    ++result.directories;
    ObjectId sample;
    sample.bytes[0] = static_cast<uint8_t>(prefix >> 8);
    sample.bytes[1] = static_cast<uint8_t>(prefix & 0xff);
    const auto directory = path(sample).parent_path();
    std::vector<ObjectId> files;
    std::error_code error;
    for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
      if (const auto id = object_id_from_file_name(it->path().filename().string())) files.push_back(*id);
    // A listing that failed part way proves nothing; an absent directory
    // holds nothing.
    if (error && error != std::errc::no_such_file_or_directory) continue;
    std::sort(files.begin(), files.end());
    const auto listed = _ledger->held_with_prefix(prefix);
    std::vector<ObjectId> unlisted;
    std::set_difference(files.begin(), files.end(), listed.begin(), listed.end(), std::back_inserter(unlisted));
    std::set_difference(listed.begin(), listed.end(), files.begin(), files.end(), std::back_inserter(missing));
    for (const auto& id : unlisted) {
      // As the scan does: under the object's lock, and only if the file is
      // still there and not empty.
      ObjectLock object_guard(_object_locks.mutex(id));
      std::error_code size_error;
      const auto size = std::filesystem::file_size(path(id), size_error);
      if (size_error || size == 0) continue;
      Lock lock(_mutex);
      _ledger->record(id, true);
      ++result.recorded;
    }
  }
  // Every change already made is installed, so a removal that raced the
  // listing reads as not held below.
  flush_ledger();
  for (const auto& id : missing) {
    ObjectLock object_guard(_object_locks.mutex(id));
    if (!_ledger->held(id).value_or(false)) continue;
    std::error_code exists_error;
    if (std::filesystem::exists(path(id), exists_error) || exists_error) continue;
    Lock lock(_mutex);
    // A packed object has no file of its own.
    if (_packed.contains(id)) continue;
    _ledger->record(id, false);
    ++result.lost;
    _losses.fetch_add(1, std::memory_order_release);
  }
  flush_ledger();
  _ledger->set_verify_next(static_cast<uint16_t>(next));
  if (result.recorded || result.lost)
    _logger.warn("storage held ledger corrected path=" + _root.string() + " recorded=" + std::to_string(result.recorded) +
                 " lost=" + std::to_string(result.lost));
  return result;
}

void LocalStore::warm_presence_index(std::stop_token stop) {
  // Until a walk completes, has() asks the device on a miss; a failed walk is
  // retried, backing off to five minutes, so that stays temporary. The
  // backoff is on the real clock: it paces a retry, it decides nothing.
  auto backoff = std::chrono::seconds(1);
  while (!stop.stop_requested()) {
    const auto started = _time.now();
    std::error_code error;
    std::vector<ObjectId> batch;
    batch.reserve(4096);
    uint64_t entries = 0;
    const auto flush = [&] {
      if (batch.empty()) return;
      Lock lock(_mutex);
      _presence.listed(batch);
      entries += batch.size();
      batch.clear();
    };
    // Directory names only: readdir supplies the file type, so nothing here
    // stats an object. The scan (when it runs) does the same as it walks.
    for (auto it = std::filesystem::recursive_directory_iterator(_objects, error); !error && it != std::filesystem::recursive_directory_iterator();
         it.increment(error)) {
      if (stop.stop_requested()) return;
      if (it.depth() < 2) continue;
      if (const auto id = object_id_from_file_name(it->path().filename().string())) {
        batch.push_back(*id);
        if (batch.size() >= 4096) flush();
      }
    }
    flush();
    _presence_index_entries.store(entries, std::memory_order_relaxed);
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(_time.now() - started).count();
    if (!error) {
      {
        Lock lock(_mutex);
        _presence.warmed();
      }
      _logger.debug("storage presence index warmed path=" + _root.string() + " objects=" + std::to_string(entries) +
                    " elapsed_ms=" + std::to_string(elapsed_ms));
      if (_ledger) seed_ledger();
      return;
    }
    _logger.warn("storage presence index walk failed path=" + _root.string() + " error=" + error.message() + " retry_s=" + std::to_string(backoff.count()));
    // A stoppable sleep: the mutex guards nothing.
    Mutex wait_mutex;
    std::condition_variable_any wait_cv;
    Lock wait_lock(wait_mutex);
    wait_cv.wait_for(wait_lock.native(), stop, backoff, [] { return false; });
    backoff = std::min<std::chrono::seconds>(backoff * 2, std::chrono::minutes(5));
  }
}

void LocalStore::scan(std::stop_token stop) {
  _logger.debug("storage accounting scan begin path=" + _root.string());
  uint64_t total = 0;
  std::error_code error;
  for (const auto& root : {_objects, _packs}) {
    for (auto it = std::filesystem::recursive_directory_iterator(root, error); !error && it != std::filesystem::recursive_directory_iterator();
         it.increment(error)) {
      if (stop.stop_requested()) return;
      // A long scan of a big store is progress, not a stall.
      _progress.note();
      if (!it->is_regular_file()) continue;
      const auto name = it->path().filename().string();
      if (name.find(".tmp") != std::string::npos || name.starts_with(".compact-")) {
        std::error_code remove_error;
        std::filesystem::remove(it->path(), remove_error);
        continue;
      }
      std::error_code size_error;
      const auto size = it->file_size(size_error);
      if (!size_error) total += size;
      if (root == _objects) {
        if (const auto id = object_id_from_file_name(name)) {
          if (!size_error && size == 0) {
            ObjectLock object_guard(_object_locks.mutex(*id));
            (void)prune_empty_loose(*id, it->path());
          } else if (size > 0) {
            // Under the object's lock and only if the file is still there: a
            // remove between this listing and here must not be undone once
            // presence is authoritative.
            ObjectLock object_guard(_object_locks.mutex(*id));
            std::error_code exists_error;
            if (std::filesystem::exists(it->path(), exists_error)) {
              Lock lock(_mutex);
              _presence.observed(*id);
              if (_ledger) _ledger->record(*id, true);
            }
          }
        }
      }
    }
    if (error) break;
  }
  if (error) {
    mark_scan_failed();
    _logger.warn("storage accounting scan failed path=" + _root.string() + " error=" + error.message());
    return;
  }
  if (_mode == LocalStoreMode::authoritative && _durability_domain) {
    try {
      const auto baseline = _durability_domain->complete_mutation();
      _durability_domain->await_durable(baseline, DurabilityUrgency::immediate);
      Lock lock(_mutex);
      _last_mutation_generation = std::max(_last_mutation_generation, baseline);
    } catch (const std::exception& ex) {
      mark_scan_failed();
      _logger.warn("storage accounting baseline durability failed path=" + _root.string() + " error=" + ex.what());
      return;
    }
  }
  {
    Lock lock(_mutex);
    // Writes admitted against the estimate during the walk may or may not
    // have been seen by it; keep the larger figure (over-counting is the safe
    // direction, and bounded by what was written meanwhile).
    const auto running = _used.load(std::memory_order_relaxed);
    _used.store(_accounting_estimate.load(std::memory_order_acquire) ? std::max(total, running) : total, std::memory_order_relaxed);
    _accounting_estimate.store(false, std::memory_order_release);
    _accounting_trusted.store(true, std::memory_order_release);
    if (_mode != LocalStoreMode::ephemeral) {
      // The clean checkpoint is written without _mutex, as
      // ensure_accounting_dirty writes its marker: a writer meanwhile finds
      // the store clean, waits for this write, then marks it dirty.
      _accounting_state_cv.wait(lock.native(), [this]() DANNAN_REQUIRES(_mutex) { return !_accounting_dirty_in_progress; });
      _accounting_dirty_in_progress = true;
      _accounting_dirty = false;
      const auto used = _used.load(std::memory_order_relaxed);
      lock.unlock();
      std::exception_ptr failure;
      try {
        persist_accounting(used, accounting_clean, ObjectId{}, 0, true);
      } catch (...) {
        failure = std::current_exception();
      }
      lock.lock();
      if (failure) _accounting_dirty = true;
      _accounting_dirty_in_progress = false;
      _accounting_state_cv.notify_all();
      if (failure) std::rethrow_exception(failure);
    }
    // Under the mutex a waiter checks it under, or the wake can fall between
    // a waiter's check and its sleep and be lost (Macha sets and notifies
    // outside it, so a put could wait for ever on a finished scan).
    _scan_complete.store(true, std::memory_order_release);
  }
  _accounting_cv.notify_all();
  flush_ledger();
  _logger.debug("storage accounting scan complete path=" + _root.string() + " used=" + std::to_string(total));
}

LocalStoreDiagnostics LocalStore::diagnostics() const noexcept {
  LocalStoreDiagnostics out;
  out.loose_reaffirmation_fast_paths = _loose_reaffirmation_fast_paths.load(std::memory_order_relaxed);
  out.loose_reaffirmation_full_validations = _loose_reaffirmation_full_validations.load(std::memory_order_relaxed);
  out.presence_index_entries = _presence_index_entries.load(std::memory_order_relaxed);
  out.pack_recovery_truncated_tails = _pack_recovery_truncated_tails.load(std::memory_order_relaxed);
  out.pack_recovery_skipped_regions = _pack_recovery_skipped_regions.load(std::memory_order_relaxed);
  out.pack_recovery_skipped_bytes = _pack_recovery_skipped_bytes.load(std::memory_order_relaxed);
  out.own_syncs = _own_syncs.load(std::memory_order_relaxed);
  out.seals = _seals.load(std::memory_order_relaxed);
  return out;
}

}  // namespace dagda::store
