//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include "dagda/contract/claim_store.h"
#include "dagda/contract/horizon.h"
#include "dagda/domain/storage_key.h"
#include "dagda/export.h"
#include "dagda/ledger/object_trie.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/status/log.h"

namespace dagda::ledger {

/// The DATA objects a caller's delete named on this node and the clock it was made under, kept so that a claim
/// made before the delete and delivered after it does not bring the object back. A claim is judged against the
/// record of its object: one the clock had seen is over, a later one is not.
///
/// A record is needed only until a listing says the same: an author whose commits the listing covers is left out
/// as a record is made, and a record none of whose authors are left ends at end().
///
/// One ObjectTrie of its own directory, under the node-local key. An object's record is the time of its first
/// delete and the number of a clock; a clock is kept once however many objects name it, in pages, and goes with the
/// last of them. A clock's keys begin with sixteen zero bytes, which no object's hash does.
///
/// Thread-safe. Every call but its figures may wait on the state device.
class DAGDA_EXPORT DeleteRecords {
 public:
  using ListingHandle = std::shared_ptr<const contract::ReleaseHorizon>;

  /// The most authors one clock may come to name, two deletes of an object merged: twice what one delete's may.
  static constexpr size_t clock_authors_max = 131072;

  /// What the last whole pass of end() found kept.
  struct Figures {
    /// Records kept.
    uint64_t objects = 0;
    /// Those of them made longer ago than the grace: no listing has covered them in all that time.
    uint64_t past_grace = 0;
    /// When the oldest was made, in Unix ms; zero with none.
    uint64_t oldest_unix_ms = 0;
    /// Equal when all three are.
    bool operator==(const Figures&) const = default;
  };

  /// Opens the records in `dir`, creating them if there are none. Throws as ObjectTrie's constructor does, and
  /// dannan::net::DecodeError for a schema it does not know. `files` outlives it.
  DeleteRecords(std::filesystem::path dir, std::shared_ptr<const domain::StorageKey> key, dannan::status::ScopedLogger logger,
                dannan::storage::FileSystem& files);

  /// Records that a delete under `observed` named each of `ids`, durable when it returns: called before anything of
  /// them is deleted, under their claim guard. An author `listing` (the last complete one, or none) shows to be over
  /// is left out, for an object it does not name; with none left nothing is written. An object recorded already keeps
  /// its first time, and each author the higher of the two numbers. Throws std::length_error for a clock past
  /// clock_authors_max, and as ObjectTrie::apply does; some of `ids` may be recorded by then, which only refuses
  /// claims the delete had seen.
  void note(std::span<const ObjectId> ids, const contract::RetentionClock& observed, const ListingHandle& listing, uint64_t now_unix_ms)
      DANNAN_EXCLUDES(_mutex);

  /// Whether a delete recorded for `id` had seen the claim `dot`.
  bool covers(const ObjectId& id, const contract::RetentionDot& dot) const DANNAN_EXCLUDES(_mutex);

  /// Looks at up to `limit` records from where the last call stopped, in turn, and ends each that `listing` makes
  /// needless; none ends without a listing. Returns how many ended. A pass that reaches the last record publishes
  /// its figures, a record older than `grace` at `now_unix_ms` counted apart.
  size_t end(const ListingHandle& listing, size_t limit, uint64_t now_unix_ms, std::chrono::milliseconds grace) DANNAN_EXCLUDES(_mutex);

  /// The records kept now.
  uint64_t size() const DANNAN_EXCLUDES(_mutex);
  /// The clocks kept now: the walk of them all, for tests.
  uint64_t clocks() const DANNAN_EXCLUDES(_mutex);
  /// What the last whole pass found; zeros before the first.
  Figures figures() const DANNAN_EXCLUDES(_mutex);

 private:
  struct Totals {
    uint64_t next_clock = 1;
    uint64_t objects = 0;
  };
  // An object's record.
  struct Entry {
    uint64_t noted_unix_ms = 0;
    uint64_t clock = 0;
  };
  // Changes not yet applied, whole in themselves whenever they are.
  struct Batch;
  // The authors a listing shows to be over: each one's highest commit, for those that are one space's own and
  // that no other space lists.
  struct Over {
    ListingHandle listing;
    contract::RetentionClock commits;
  };

  static Bytes encode(const Totals&);
  static Bytes encode(const Entry&);
  static Entry decode_entry(std::span<const uint8_t>);

  const Over& over(const ListingHandle& listing) DANNAN_REQUIRES(_mutex);
  contract::RetentionClock clock(uint64_t number) const DANNAN_REQUIRES(_mutex);
  void apply(Batch&) DANNAN_REQUIRES(_mutex);

  mutable dannan::contract::Mutex _mutex;
  ObjectTrie _trie DANNAN_GUARDED_BY(_mutex);
  Totals _totals DANNAN_GUARDED_BY(_mutex);
  // Of the last listing asked about.
  Over _over DANNAN_GUARDED_BY(_mutex);
  // Where end() goes on from; none at the start of a pass.
  std::optional<ObjectId> _cursor DANNAN_GUARDED_BY(_mutex);
  Figures _pass DANNAN_GUARDED_BY(_mutex);
  Figures _figures DANNAN_GUARDED_BY(_mutex);
};

}  // namespace dagda::ledger
