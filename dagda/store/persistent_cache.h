//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <span>

#include "dagda/domain/storage_key.h"
#include "dagda/store/local_store.h"
#include "dagda/store/object_id.h"
#include "dannan/contract/thread_safety.h"

namespace dagda::store {

/// Macha's cache settings (config.hpp:48-52), with its defaults: no path or no
/// blocks is no cache.
struct CacheOptions {
  /// Its directory.
  std::filesystem::path path{};
  /// The most objects it holds.
  size_t max_blocks = 0;
  /// Whether a head owner may keep its recovery seed beside the cache
  /// (Macha's prefer_metadata).
  bool seed = true;
  /// The domain its objects are sealed for; v1 by default. The cache keeps no
  /// ledger: its index is rebuilt from its directory at every open.
  SealingScheme sealing{};
  /// The bytes it may hold besides; zero is no bound in bytes. A node sets max_blocks of
  /// its own extents, whatever is here, since a peer's objects may be larger.
  uint64_t max_bytes = 0;
};

/// A node-local, persistent read cache (requirement S19). Cached objects are
/// deliberately outside placement and replica accounting: losing the cache
/// never reduces durability. An ephemeral LocalStore of loose objects: no
/// durability domain, no barriers, no accounting checkpoint; least recently
/// used out past max_blocks or max_bytes; a corrupt entry removed on read (crash matrix
/// "Cache missing/corrupt": discard and rebuild).
///
/// The seed. Macha keeps the last committed metadata record beside the cache
/// (`<cache>/metadata/current.meta`, persistent_cache.cpp:325-390) to recover a
/// head set from. Reading and writing that record is the heads step's
/// (requirement H25, step 4), so the cache keeps none of it: with_seed() is
/// where the seed attaches. The seed is not charged against either.
///
/// Thread-safe. Lock order: the writer lock, then the seed lock, then the
/// state lock. A read never waits on the writer lock or on another read.
class PersistentBlockCache {
 public:
  /// What with_seed() hands the seed's owner: the directory it keeps its seed
  /// in (`<cache>/metadata`, not created), and the cache's opening, which
  /// changes whenever reconfigure() runs, so a seed remembered under an
  /// earlier opening is written again.
  struct SeedPlace {
    /// Where the seed is kept; the cache does not make it.
    std::filesystem::path directory;
    /// Which opening of the cache this is.
    uint64_t opening = 0;
  };

  /// Opens the cache at once; a cache that cannot open is logged and disabled,
  /// never an error. Waits on the device.
  PersistentBlockCache(CacheOptions options, std::shared_ptr<const domain::StorageKey> key, LocalStore::Services services);

  /// Takes effect at once: a new path reopens, fewer blocks or bytes evicts, no path or
  /// no blocks disables. Waits on the device.
  void reconfigure(CacheOptions options);
  /// Whether a cache is open now.
  bool enabled() const;

  /// Never fails: false if the cache is off or could not keep it, or the object is larger
  /// than the whole of max_bytes, which evicts nothing. Makes room first; issues no
  /// durability barrier.
  bool put(const ObjectId& id, std::span<const uint8_t> data);
  /// A hit marks it used; a corrupt entry is removed and counted a miss.
  std::optional<Bytes> get(const ObjectId& id);
  /// Whether it holds the object; marks nothing used. False when off.
  bool has(const ObjectId& id) const;
  /// Forgets the object; whether it was held.
  bool remove(const ObjectId& id);
  /// The objects it holds.
  size_t blocks() const;
  /// The objects' bytes it holds.
  uint64_t bytes() const;
  /// An object's bytes, from the index; zero when it is not held.
  uint64_t payload_size(const ObjectId& id) const;
  /// The blocks it may hold: zero when off.
  size_t max_blocks() const;

  /// Cumulative since start; entries is instantaneous. Sustained zero hits
  /// with high evictions is a defect.
  struct Stats {
    /// Reads answered.
    uint64_t hits = 0;
    /// Reads not answered, a corrupt entry's included; none is counted while off.
    uint64_t misses = 0;
    /// Objects put out to make room.
    uint64_t evictions = 0;
    /// The objects it holds now.
    uint64_t entries = 0;
  };
  /// The figures so far.
  Stats stats() const;

  /// The seed's attachment point. Calls `use` with the seed's place under the
  /// seed lock, which reconfigure() also takes, so the cache cannot move or
  /// close under it; true if it was called. Not called while the cache is off
  /// or `seed` is unset, as Macha neither remembers nor offers a seed then.
  /// Waits on whatever `use` waits on.
  bool with_seed(const std::function<void(const SeedPlace&)>& use) const;

 private:
  void open_locked() DANNAN_REQUIRES(_state_mutex);
  void rebuild_lru_locked() DANNAN_REQUIRES(_state_mutex);
  void mark_used(const std::shared_ptr<LocalStore>&, const ObjectId&) DANNAN_EXCLUDES(_state_mutex);
  void trim_to_limit(const std::shared_ptr<LocalStore>&) DANNAN_EXCLUDES(_state_mutex);
  struct Entry {
    std::list<ObjectId>::iterator at;
    uint64_t bytes = 0;
  };
  // Takes the least recently used out of the index, counted evicted, when `blocks` more
  // holding `bytes` would be past either bound; nothing when they fit. The caller removes
  // it from the store.
  std::optional<ObjectId> evict_locked(size_t blocks, uint64_t bytes) DANNAN_REQUIRES(_state_mutex);
  void forget_locked(const ObjectId& id) DANNAN_REQUIRES(_state_mutex);
  void clear_locked() DANNAN_REQUIRES(_state_mutex);

  const std::shared_ptr<const domain::StorageKey> _key;
  const LocalStore::Services _services;
  // Held across LocalStore puts and removes; serialises writers so two cannot
  // both take the last slot. Guards no state of its own.
  dannan::contract::IoMutex _writer_mutex;
  // Held across the seed's use and by reconfigure().
  mutable dannan::contract::IoMutex _seed_mutex DANNAN_ACQUIRED_AFTER(_writer_mutex);
  // Reads are on the playback path: never held while the store reads an
  // object, or a hit waits behind insertion and eviction. Held by open and
  // reconfigure across opening the cache store (its directory walk) and
  // dropping the old one.
  mutable dannan::contract::IoMutex _state_mutex DANNAN_ACQUIRED_AFTER(_writer_mutex, _seed_mutex);
  CacheOptions _options DANNAN_GUARDED_BY(_state_mutex);
  uint64_t _opening DANNAN_GUARDED_BY(_state_mutex) = 0;
  std::shared_ptr<LocalStore> _store DANNAN_GUARDED_BY(_state_mutex);
  std::list<ObjectId> _lru DANNAN_GUARDED_BY(_state_mutex);
  std::map<ObjectId, Entry> _lru_index DANNAN_GUARDED_BY(_state_mutex);
  std::atomic<size_t> _block_count{0};
  std::atomic<uint64_t> _byte_count{0};
  // Since process start; monotonic, never reset, so consumers diff two reads.
  std::atomic<uint64_t> _hits{0};
  std::atomic<uint64_t> _misses{0};
  std::atomic<uint64_t> _evictions{0};
};

}  // namespace dagda::store
