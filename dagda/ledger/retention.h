//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "dagda/contract/claim_store.h"
#include "dagda/domain/storage_key.h"
#include "dagda/export.h"
#include "dagda/ledger/object_trie.h"
#include "dagda/ledger/sealed_journal.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/status/log.h"

namespace dagda::ledger {

using contract::NodeId;
using contract::RetentionClass;
using contract::RetentionClock;
using contract::RetentionDot;

/// The claims as bytes, Macha's layout v18's (requirements 4.1, "Retention
/// WAL" and the claims tries), sealed under the node-local key. Pure; pinned
/// by known answers.
namespace retention_format {

/// claims.log's associated data. The WAL has no file magic: it is a sealed
/// journal (sealed_journal.h).
inline constexpr std::array<uint8_t, 8> journal_aad{'M', 'A', 'C', 'H', 'R', 'T', 'J', '1'};
/// Frames are written at most this large, and read up to max_read_frame (an
/// older writer's limit).
inline constexpr uint32_t max_journal_frame = 4U * 1024U * 1024U;
/// The largest frame read.
inline constexpr uint32_t max_read_frame = 64U * 1024U * 1024U;
/// The operation byte of an add frame.
inline constexpr uint8_t op_add = 1;
/// The operation byte of a release frame.
inline constexpr uint8_t op_release = 2;
/// The operation byte of a prune frame.
inline constexpr uint8_t op_prune = 3;
/// The operation byte of a put again frame.
inline constexpr uint8_t op_put_again = 4;

/// One object's observed-remove state: per origin, the highest undominated
/// add, and the highest remove context seen of an origin whose add a release
/// took.
struct DAGDA_EXPORT ObjectState {
  /// Per origin, the highest add no remove has seen.
  std::map<NodeId, uint64_t> adds;
  /// Per origin, the highest sequence a release that took one of its adds had seen.
  std::map<NodeId, uint64_t> removed;
  /// When this node's host last put the object again, Unix ms; zero for never. Kept beside a claim or
  /// a release, never alone.
  uint64_t put_again_ms = 0;
  /// Nothing kept: the object needs no record.
  bool empty() const noexcept { return adds.empty() && removed.empty(); }
  /// Equal when both sides are.
  bool operator==(const ObjectState&) const = default;
};

/// A claims trie record: u16 n | (origin, u64 sequence) x n, for the adds
/// and then the removes, each in origin order; then, only for an object put
/// again, u64 Unix ms. Throws std::runtime_error for a record past
/// ObjectTrie::value_max: 682 origins, both sides together.
DAGDA_EXPORT Bytes encode_state(const ObjectState&);
/// Throws dannan::net::DecodeError for a zero origin or sequence, a repeated
/// origin, a put again time of zero, or truncated or trailing bytes.
DAGDA_EXPORT ObjectState decode_state(std::span<const uint8_t>);
/// Whether a record holds any claim: its adds' count leads it.
DAGDA_EXPORT bool claimed(std::span<const uint8_t> record) noexcept;

/// The WAL's frames, plaintext: op | class | ...
/// add: origin 16 | u64 sequence | u32 n | id x n.
DAGDA_EXPORT Bytes encode_add(RetentionClass, const RetentionDot&, std::span<const ObjectId>);
/// release: u32 n | (node 16, u64 sequence) x n | u32 m | id x m.
DAGDA_EXPORT Bytes encode_release(RetentionClass, const RetentionClock&, std::span<const ObjectId>);
/// prune: u32 n | id x n.
DAGDA_EXPORT Bytes encode_prune(RetentionClass, std::span<const ObjectId>);
/// put again: u64 Unix ms | u32 n | id x n.
DAGDA_EXPORT Bytes encode_put_again(RetentionClass, uint64_t unix_ms, std::span<const ObjectId>);

}  // namespace retention_format

/// Whether `root` (<state>/retention) holds a checkpoint from before the claims
/// ledger, which RetentionStore refuses to open without its ledger marker.
DAGDA_EXPORT bool retention_holds_unmoved_checkpoint(const std::filesystem::path& root);

/// Durable local evidence of which objects this node has promised to keep
/// (requirements L12, L13): the claims as an observed-remove set per object
/// and class. For each object and origin only the highest undominated add
/// sequence and the highest remove context observed are kept, so a release
/// erases only the claims visible to the clock that released them, and a
/// concurrent branch's claim survives it. A record names only origins that
/// claimed its object, never the rest of the clock that released it.
///
/// Each class's claims live in an object trie (`retention/ledger-data` and
/// `retention/ledger-control` under the state directory), one record an
/// object, so memory is the tries' caches whatever the number of claims.
/// `retention/claims.log` is the write-ahead log: every add, release and
/// prune is worked out, journaled and fsynced, then applied to the trie in
/// memory, so a change the trie would refuse is never in the log; a
/// checkpoint saves both tries and empties the log, at 8,192 changed objects
/// or a 4 MiB log. Replaying the log over a checkpoint is idempotent. The
/// file `retention/ledger` ("1\n") says the tries are the claims; tries that
/// hold claims under no such file are refused, never rebuilt empty.
///
/// Macha read two older checkpoint forms once, to move them into the tries
/// (`claims.meta`, MRTS0001; `claims.current` naming `checkpoints/gen-*`,
/// MRTS0002). Their readers are not here (the maintainer, 2026-11-04): a state holding
/// one that was never moved is refused, never read as empty. Their names stay
/// reserved, and the first checkpoint removes them as Macha's does.
///
/// Thread-safe; the release and prune walks each have one owner.
class DAGDA_EXPORT RetentionStore final : public contract::ClaimStore {
 public:
  /// Opens or creates the claims under `state`/retention, replaying the log.
  /// `cache_bytes` is shared by the two tries, three quarters to the DATA one.
  /// Throws std::runtime_error for a state with an unmoved older checkpoint,
  /// or if the tries cannot be opened; SealedJournal::Refused, changing
  /// nothing, for a log frame that opens but this version cannot read (a newer
  /// writer's operation or bound). Waits on the state device. `files` makes its
  /// journals and markers durable; its owner keeps it alive.
  RetentionStore(const std::filesystem::path& state, std::shared_ptr<const domain::StorageKey> key, dannan::status::ScopedLogger logger,
                 dannan::storage::FileSystem& files, size_t cache_bytes = 8ULL * 1024 * 1024, JournalRead read = read_journal_file);

  /// Claims one object; on the log, synced, when it returns.
  void retain(RetentionClass, const ObjectId&, const RetentionDot&) override;
  /// Claims them all under one dot, a log frame of ids at a time, each synced. Throws
  /// std::invalid_argument for a dot with no origin or sequence.
  void retain_batch(RetentionClass, const std::vector<ObjectId>&, const RetentionDot&) override;
  /// Claims each dot's objects under it. All are on the log under one sync when it returns; a claim
  /// already held, or already released, is not written. Throws std::invalid_argument for a dot with no
  /// origin or sequence, and what the log throws; then none of them was made.
  void retain_dots(RetentionClass, const std::map<RetentionDot, std::vector<ObjectId>>& by_dot) override;
  /// Claims each claim's objects for its space, all under one sync; the objects refused.
  std::vector<ObjectId> retain_named(RetentionClass, const std::map<contract::NamedClaim, std::vector<ObjectId>>&) override;
  /// Whether any claim on the object stands.
  bool retained(RetentionClass, const ObjectId&) const override;
  /// The object's adds and removes, each origin with its sequence; empty without a record.
  Claims claims(RetentionClass, const ObjectId&) const override;
  /// Everything kept of the claims that name a space on one object, by space, kind and author.
  std::vector<contract::NamedClaimState> named_claims(RetentionClass, const ObjectId&) const override;
  /// Records when this node's host put a known object again; one synced log frame, and none when
  /// nothing changes. Throws std::invalid_argument for a time of zero, and what the log throws.
  bool put_again(RetentionClass, const ObjectId&, uint64_t unix_ms) override;
  /// Every object with a claim, in id order: the whole class in memory, for tests and small stores.
  std::vector<ObjectId> retained_ids(RetentionClass) const override;
  /// The next object with a claim after `cursor`, which moves to it. None at the end: `complete` is
  /// set and the cursor cleared.
  std::optional<ObjectId> next_retained(RetentionClass, std::optional<ObjectId>& cursor, bool& complete) const override;
  /// Releases the claims `observed` has seen on objects not in `live` (sorted and unique, or a
  /// membership test), `operation_budget` objects at most, over a bounded stretch that goes on from
  /// the last call's; how many changed.
  size_t release_unreferenced(RetentionClass, const contract::IdLookup& live, const RetentionClock& observed, size_t operation_budget) override;
  /// Releases the claims `observed` has seen on the objects named; how many changed.
  size_t release_observed(RetentionClass, const std::vector<ObjectId>& ids, const RetentionClock& observed) override;
  /// Releases one space's claims the mark has seen on the objects named; how many objects changed.
  size_t release_named(RetentionClass, const std::vector<ObjectId>& ids, const contract::SpaceMark&) override;
  /// How many objects hold a claim: walks the whole class.
  size_t claim_objects(RetentionClass) const override;
  /// Checkpoints once the log holds `record_threshold` frames or 64 MiB.
  bool compact_if_needed(size_t record_threshold = 4096) override;
  /// Forgets the records of objects that hold no claim and that `exists` denies, looking at
  /// `operation_budget` records; how many it forgot. `exists` is called without the lock. The walk
  /// keeps its place, so a small budget cannot starve later records.
  size_t prune_unclaimed(RetentionClass, const std::function<bool(const ObjectId&)>& exists, size_t operation_budget) override;

 private:
  struct ClassLedger {
    std::unique_ptr<ObjectTrie> trie;
    std::optional<ObjectId> release_after;
    std::optional<ObjectId> prune_after;
  };

  ClassLedger& class_for(RetentionClass) DANNAN_REQUIRES(_mutex);
  const ClassLedger& class_for(RetentionClass) const DANNAN_REQUIRES(_mutex);
  // What each operation would change, changing nothing; throws
  // std::runtime_error for a record past its bound.
  std::vector<ObjectTrie::Change> add_changes_locked(RetentionClass, const RetentionDot&, std::vector<ObjectId>) const DANNAN_REQUIRES(_mutex);
  std::vector<ObjectTrie::Change> release_changes_locked(RetentionClass, const RetentionClock&, std::vector<ObjectId>) const DANNAN_REQUIRES(_mutex);
  std::vector<ObjectTrie::Change> prune_changes_locked(RetentionClass, std::vector<ObjectId>) const DANNAN_REQUIRES(_mutex);
  std::vector<ObjectTrie::Change> put_again_changes_locked(RetentionClass, uint64_t unix_ms, std::vector<ObjectId>) const DANNAN_REQUIRES(_mutex);
  // Applies them to the trie in memory; how many there were.
  size_t install_locked(RetentionClass, const std::vector<ObjectTrie::Change>&) DANNAN_REQUIRES(_mutex);
  void checkpoint_locked() DANNAN_REQUIRES(_mutex);
  void checkpoint_if_due_locked() DANNAN_REQUIRES(_mutex);
  // Visits records from after `cursor`, wrapping to the first once, until
  // `visit` returns false, `limit` are visited or it is back where it began.
  void scan_locked(const ClassLedger&, std::optional<ObjectId>& cursor, size_t limit,
                   const std::function<bool(const ObjectId&, std::span<const uint8_t>)>& visit) const DANNAN_REQUIRES(_mutex);
  void create_locked() DANNAN_REQUIRES(_mutex);
  void load_journal_locked() DANNAN_REQUIRES(_mutex);
  void load(size_t cache_bytes, const JournalRead& read);

  const std::filesystem::path _root;
  const std::shared_ptr<const domain::StorageKey> _key;
  const dannan::status::ScopedLogger _logger;
  dannan::storage::FileSystem& _files;
  // Held across the log's fsync, a lookup's node read and a checkpoint's
  // writes.
  mutable dannan::contract::IoMutex _mutex;
  ClassLedger _data DANNAN_GUARDED_BY(_mutex);
  ClassLedger _control DANNAN_GUARDED_BY(_mutex);
  // Objects changed since the last checkpoint: what the tries hold unsaved.
  uint64_t _changed DANNAN_GUARDED_BY(_mutex) = 0;
  // claims.log: the add, release and prune frames since the last checkpoint.
  SealedJournal _journal DANNAN_GUARDED_BY(_mutex);
};

}  // namespace dagda::ledger
