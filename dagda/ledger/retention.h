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
/// The operation byte of a frame of claims that name their space.
inline constexpr uint8_t op_claim_named = 5;
/// The operation byte of a frame that releases one space's claims.
inline constexpr uint8_t op_release_named = 6;

/// One object's observed-remove state: per origin, the highest undominated
/// add, and the highest remove context seen of an origin whose add a release
/// took.
struct DAGDA_EXPORT ObjectState {
  /// Per origin, the highest add no remove has seen.
  std::map<NodeId, uint64_t> adds;
  /// Per origin, the highest sequence a release that took one of its adds had seen.
  std::map<NodeId, uint64_t> removed;
  /// When this node's host last put the object again, Unix ms; zero for never. Alone in a record only
  /// where every claim on the object names its space, which is kept apart.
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

/// What one object keeps of one author's claims of one kind for one space.
struct DAGDA_EXPORT NamedEntry {
  /// The object.
  ObjectId id{};
  /// The space, the kind, the author and how far each side has come.
  contract::NamedClaimState claim;
  /// Equal when both parts are.
  bool operator==(const NamedEntry&) const = default;
};
/// How many of an object's first bytes begin the key of each of its named claims.
inline constexpr uint8_t named_object_bytes = 16;
/// How many bytes of a key say which object and which space: a release reads no other space's.
inline constexpr uint8_t named_space_bytes = 24;
/// Where a named claim's record is kept: the object's first 16 bytes, 8 of the space's hash, 8 of the
/// kind's and author's. Claims whose keys are the same share a record, which names each in full.
DAGDA_EXPORT ObjectId named_key(const ObjectId&, const contract::SpaceId&, contract::ClaimKind, const NodeId&);
/// A named claims record: (the object's last 16 bytes | space 32 | u8 kind | author 16 | u64 claimed |
/// u64 released) x n, in the order of the object, space, kind and author. Throws std::runtime_error for
/// a record past ObjectTrie::value_max: 202 claims whose keys are all the same.
DAGDA_EXPORT Bytes encode_named(std::span<const NamedEntry>);
/// The entries of the record under `key`. Throws dannan::net::DecodeError for none, for a zero space or
/// author, an unknown kind, an entry with neither side, entries out of order or repeated, or truncated bytes.
DAGDA_EXPORT std::vector<NamedEntry> decode_named(const ObjectId& key, std::span<const uint8_t>);
/// claim: space 32 | u8 kind | author 16 | u64 sequence | u32 n | id x n.
DAGDA_EXPORT Bytes encode_claim_named(RetentionClass, const contract::NamedClaim&, std::span<const ObjectId>);
/// release: space 32 | commits | closed puts | u32 m | id x m, each clock u32 n | (author 16, u64 sequence) x n.
DAGDA_EXPORT Bytes encode_release_named(RetentionClass, const contract::SpaceMark&, std::span<const ObjectId>);

/// A frame of the WAL, read: only what its operation carries is set.
struct DAGDA_EXPORT JournalFrame {
  /// One of the operation bytes above.
  uint8_t op = 0;
  /// The class of every object it names.
  RetentionClass type = RetentionClass::data;
  /// An add's.
  RetentionDot dot;
  /// A release's clock.
  RetentionClock observed;
  /// A put again's time, Unix ms.
  uint64_t unix_ms = 0;
  /// A named claim's.
  contract::NamedClaim claim;
  /// A named release's.
  contract::SpaceMark mark;
  /// The objects it is of, in order, each once.
  std::vector<ObjectId> ids;
};
/// Throws dannan::net::DecodeError for an operation or class it does not know, or anything not whole.
DAGDA_EXPORT JournalFrame decode_frame(std::span<const uint8_t>);

/// What a frame does to one object, which the ledger's own changes, its replay at a start and a count of
/// the claims from a manifest (dagda/migrate/copies.h) all go by.

/// Whether the claim changed the object. One at or before what a release has seen is a delayed or
/// replayed old add, and is refused.
DAGDA_EXPORT bool add_claim(ObjectState&, const RetentionDot&);
/// Takes the adds the clock has seen; whether the object changed.
DAGDA_EXPORT bool release_claims(ObjectState&, const RetentionClock& observed);
/// What came of a named claim: made now, held already, or refused as at or below what a release has seen.
enum class Claiming { made, held, refused };
/// Makes the claim on `id` among `entries`, which are in the order encode_named() wants and stay so.
DAGDA_EXPORT Claiming add_named_claim(std::vector<NamedEntry>& entries, const ObjectId& id, const contract::NamedClaim&);
/// Takes the claim where it is of the mark's space and the mark has seen it: how far the mark had seen
/// its author, or nothing where the entry did not change.
DAGDA_EXPORT std::optional<uint64_t> release_named_claim(contract::NamedClaimState&, const contract::SpaceMark&);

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
/// Each class's claims with no space live in an object trie
/// (`retention/ledger-data` and `retention/ledger-control` under the state
/// directory), one record an object. Its claims that name their space live in
/// another (`retention/ledger-data-named` and `retention/ledger-control-named`),
/// a record for each object, space, kind and author, so nothing bounds how many
/// spaces or authors claim one object. Memory is the tries' caches whatever the
/// number of claims.
/// `retention/claims.log` is the write-ahead log: every add, release and
/// prune is worked out, journaled and fsynced, then applied to the trie in
/// memory, so a change the trie would refuse is never in the log. A deferred
/// claim alone is applied before its fsync, which sync_claims() owes it: if the
/// log gave its frame up meanwhile, the tries are saved instead. A
/// checkpoint saves the tries and empties the log, at 8,192 changed objects
/// or a 4 MiB log. Replaying the log over a checkpoint is idempotent. The
/// file `retention/ledger` ("2\n") says the tries are the claims; tries that
/// hold claims under no such file, and such a file with a trie missing, are
/// refused, never read as empty. "1\n" is a ledger from before claims named a
/// space: its claims are claims with none, and the file is brought up to "2\n".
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
  /// `cache_bytes` is shared by the four tries, three quarters to DATA's two.
  /// Throws std::runtime_error for a state with an unmoved older checkpoint, a
  /// trie missing or a marker unknown, or if the tries cannot be opened; SealedJournal::Refused, changing
  /// nothing, for a log frame that opens but this version cannot read (a newer
  /// writer's operation or bound). Waits on the state device. `files` makes its
  /// journals and markers durable; its owner keeps it alive. `sync` makes the log durable.
  RetentionStore(const std::filesystem::path& state, std::shared_ptr<const domain::StorageKey> key, dannan::status::ScopedLogger logger,
                 dannan::storage::FileSystem& files, size_t cache_bytes = 8ULL * 1024 * 1024, JournalRead read = read_journal_file,
                 JournalSync sync = sync_journal_file);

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
  /// The same, durable once sync_claims() has returned.
  std::vector<ObjectId> retain_named_deferred(RetentionClass, const std::map<contract::NamedClaim, std::vector<ObjectId>>&) override;
  /// Syncs the log, or saves the tries when a failed write dropped a claim from it.
  void sync_claims() override;
  /// Whether every claim made so far is durable.
  bool claims_synced() const override;
  /// Whether any claim on the object stands.
  bool retained(RetentionClass, const ObjectId&) const override;
  /// Whether the object was claimed here and no claim on it stands now.
  bool released(RetentionClass, const ObjectId&) const override;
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
  /// `operation_budget` records of each kind; how many objects it forgot. `exists` is called without the lock. The walk
  /// keeps its place, so a small budget cannot starve later records.
  size_t prune_unclaimed(RetentionClass, const std::function<bool(const ObjectId&)>& exists, size_t operation_budget) override;

 private:
  struct ClassLedger {
    // The claims with no space, and when the object was put again.
    std::unique_ptr<ObjectTrie> trie;
    // The claims that name their space, by named_key.
    std::unique_ptr<ObjectTrie> named;
    std::optional<ObjectId> release_after;
    std::optional<ObjectId> prune_after;
    std::optional<ObjectId> named_prune_after;
  };
  struct NamedRelease {
    std::vector<ObjectTrie::Change> changes;
    // The objects changed, and the part of the mark that changed them.
    size_t objects = 0;
    contract::SpaceMark used;
  };

  ClassLedger& class_for(RetentionClass) DANNAN_REQUIRES(_mutex);
  const ClassLedger& class_for(RetentionClass) const DANNAN_REQUIRES(_mutex);
  // What each operation would change, changing nothing; throws
  // std::runtime_error for a record past its bound.
  std::vector<ObjectTrie::Change> add_changes_locked(RetentionClass, const RetentionDot&, std::vector<ObjectId>) const DANNAN_REQUIRES(_mutex);
  std::vector<ObjectTrie::Change> release_changes_locked(RetentionClass, const RetentionClock&, std::vector<ObjectId>) const DANNAN_REQUIRES(_mutex);
  std::vector<ObjectTrie::Change> prune_changes_locked(RetentionClass, std::vector<ObjectId>) const DANNAN_REQUIRES(_mutex);
  std::vector<ObjectTrie::Change> put_again_changes_locked(RetentionClass, uint64_t unix_ms, std::vector<ObjectId>) const DANNAN_REQUIRES(_mutex);
  // For the named claims; the ids are sorted and unique.
  NamedRelease release_named_changes_locked(RetentionClass, const contract::SpaceMark&, std::span<const ObjectId>) const DANNAN_REQUIRES(_mutex);
  // Drops each named object's entries that hold no claim; an entry that holds one stays.
  std::vector<ObjectTrie::Change> prune_named_changes_locked(RetentionClass, std::span<const ObjectId>) const DANNAN_REQUIRES(_mutex);
  bool retained_locked(RetentionClass, const ObjectId&) const DANNAN_REQUIRES(_mutex);
  std::vector<ObjectId> retain_named_locked(RetentionClass, const std::map<contract::NamedClaim, std::vector<ObjectId>>&, bool deferred)
      DANNAN_REQUIRES(_mutex);
  void install_named_locked(RetentionClass, const std::vector<ObjectTrie::Change>&) DANNAN_REQUIRES(_mutex);
  // Applies them to the trie in memory; how many there were.
  size_t install_locked(RetentionClass, const std::vector<ObjectTrie::Change>&) DANNAN_REQUIRES(_mutex);
  void checkpoint_locked() DANNAN_REQUIRES(_mutex);
  void checkpoint_if_due_locked() DANNAN_REQUIRES(_mutex);
  // Makes the deferred claims durable. Throws while it cannot, and they stay owed.
  void settle_claims_locked() DANNAN_REQUIRES(_mutex);
  // Visits records from after `cursor`, wrapping to the first once, until
  // `visit` returns false, `limit` are visited or it is back where it began.
  void scan_locked(const ObjectTrie&, std::optional<ObjectId>& cursor, size_t limit,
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
  // Whether a deferred claim may not be durable yet, and the log's losses when the first of them was made.
  bool _unsynced DANNAN_GUARDED_BY(_mutex) = false;
  uint64_t _noted_losses DANNAN_GUARDED_BY(_mutex) = 0;
};

}  // namespace dagda::ledger
