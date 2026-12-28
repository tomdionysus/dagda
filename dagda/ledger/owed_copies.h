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
#include <tuple>
#include <vector>

#include "dagda/contract/claim_store.h"
#include "dagda/domain/storage_key.h"
#include "dagda/export.h"
#include "dagda/ledger/sealed_journal.h"
#include "dagda/store/object_id.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/status/log.h"

namespace dagda::ledger {

/// A CONTROL object's owed copies (the maintainer's decision, 2026-12-06, Ilmarinen's check 7):
/// an offer that reached fewer than every node known, or a claim that reached fewer than its
/// scope sought. Its key is the id, the kind, the dot and the put's claim; an offer has no dot, and a
/// claim no put.
struct DAGDA_EXPORT ControlDebt {
  /// What is owed.
  enum class Kind : uint8_t {
    /// The object, to every node known that does not hold it.
    offer = 1,
    /// The object and the claim under `dot`, until `sought` nodes hold it.
    claim = 2,
  };
  /// The object.
  store::ObjectId id{};
  /// What is owed.
  Kind kind = Kind::offer;
  /// The claim's dot; zero for an offer.
  contract::RetentionDot dot{};
  /// The nodes a claim seeks to hold it, the writer's own copy included; `every_node` for
  /// every node known. Unused for an offer.
  uint32_t sought = 0;
  /// The claim's writer, as the store encodes it, opaque here; empty for an offer.
  std::vector<uint8_t> writer;
  /// The claim the offer was made under, which a node must hold too; none for an offer that made
  /// none, and for a claim.
  std::optional<contract::PutClaim> put;

  /// A claim that seeks every node known, as a scope of every_node does.
  static constexpr uint32_t every_node = UINT32_MAX;
  /// Ordered by id, kind and dot first.
  auto operator<=>(const ControlDebt&) const = default;
};

/// A DATA object's owed copies. An object can owe them plainly and under each put that brought it: a
/// member then has to hold that put's claim beside the bytes. Each is paid by itself.
struct DAGDA_EXPORT DataDebt {
  /// The object.
  store::ObjectId id{};
  /// The claim the copies are owed under; none for a put that made none.
  std::optional<contract::PutClaim> claim;
  /// By id, the plain debt first, then by claim.
  auto operator<=>(const DataDebt&) const = default;
};

/// The objects whose copies this node still owes: a DATA write that ended with a member of
/// its replication set holding no copy (dead, cut off, or failing its put) is recorded here
/// before the write answers, and stays until every member of the object's set holds it
/// (Ilmarinen's live cluster, the maintainer's decision, 2026-12-03). The record survives a
/// restart: it is a sealed journal under the node-local key, one frame per change, compacted
/// into a fresh file once its frames outnumber what it holds by far. Which nodes are owed is
/// not kept: they are the object's set when the debt is drained, so a set that changed since
/// is the one served.
///
/// CONTROL debts (ControlDebt) share the journal and are kept apart from the DATA debts: an
/// id can owe both. Their frames are variable-length, so a node older than 0.8.0 refuses a
/// journal holding one, paid or not. Once the last CONTROL debt is paid their frames are taken
/// out: at once while 1024 DATA debts or fewer are held, or else by a later payment or the next
/// open. A DATA debt under a put's claim has a frame that a node older than layout v20 refuses.
///
/// What a member said before a debt was recorded says nothing of it. So who asks the members takes
/// mark() before it reads the debts, and pays with it: a debt recorded after the mark, again or for
/// the first time, stands. Marks are of this process and are not kept in the journal.
///
/// Thread-safe. owe(), paid(), owe_control(), paid_control() and forget_control() wait on the
/// state device when they change something; the reads wait on nothing.
class DAGDA_EXPORT OwedCopies {
 public:
  /// The journal's associated data: what it is, and its version.
  static constexpr std::array<uint8_t, 8> aad{'o', 'w', 'e', 'd', 'c', 'p', 'y', '1'};

  /// Opens the record at `path`, replaying it; creates nothing until the first debt. Throws
  /// std::invalid_argument without a key, and std::runtime_error for a file that cannot be read
  /// or holds a frame this reader refuses.
  /// `files` makes its compaction durable, and its owner keeps it alive; `read` is how the journal is read.
  OwedCopies(std::filesystem::path path, std::shared_ptr<const domain::StorageKey> key, dannan::status::ScopedLogger logger, dannan::storage::FileSystem& files,
             JournalRead read = read_journal_file);
  /// Not copyable.
  OwedCopies(const OwedCopies&) = delete;
  /// Not copyable.
  OwedCopies& operator=(const OwedCopies&) = delete;

  /// Records that `id` owes copies, under `claim` if one is given, durably before it returns. False
  /// when it already did, and nothing is written. Throws std::invalid_argument for a claim with no
  /// space, author or number, and std::runtime_error when the write fails.
  bool owe(const store::ObjectId& id, const std::optional<contract::PutClaim>& claim = std::nullopt) DANNAN_EXCLUDES(_mutex);
  /// Its debt under `claim`, or its plain one, is paid, or can no longer be: forgotten, durably. Its
  /// other debts stand. False when there was none. Throws std::runtime_error when the write fails.
  bool paid(const store::ObjectId& id, const std::optional<contract::PutClaim>& claim = std::nullopt) DANNAN_EXCLUDES(_mutex);
  /// Where the record stands: every debt recorded from now on, one it holds already included, comes after it.
  uint64_t mark() const DANNAN_EXCLUDES(_mutex);
  /// paid(), unless the debt was recorded, or recorded again, after `since`: it then stands, and the answer is false.
  bool paid(const store::ObjectId& id, const std::optional<contract::PutClaim>& claim, uint64_t since) DANNAN_EXCLUDES(_mutex);
  /// Every DATA debt, by id, the plain one of an object first.
  std::vector<DataDebt> debts() const DANNAN_EXCLUDES(_mutex);
  /// Every object that owes copies, in id order.
  std::vector<store::ObjectId> owed() const DANNAN_EXCLUDES(_mutex);
  /// Whether `id` owes copies, under any claim or none.
  bool contains(const store::ObjectId& id) const DANNAN_EXCLUDES(_mutex);
  /// How many objects owe copies.
  size_t size() const DANNAN_EXCLUDES(_mutex);
  /// Frames in the journal now, for tests of its compaction.
  size_t frames() const DANNAN_EXCLUDES(_mutex);

  /// Records the CONTROL debts not already recorded, durably before it returns, with one sync
  /// for them all; how many it recorded. A debt is already recorded when one of its id, kind,
  /// dot and put is. Throws std::invalid_argument for a writer longer than `max_writer`, a claim
  /// that names a put, or a put with no space, author or number, and std::runtime_error when the
  /// write fails.
  size_t owe_control(const std::vector<ControlDebt>& debts) DANNAN_EXCLUDES(_mutex);
  /// The debt of `debt`'s id, kind, dot and put is paid, or can no longer be: forgotten, durably.
  /// False when there was none. Throws std::runtime_error when the write fails.
  bool paid_control(const ControlDebt& debt) DANNAN_EXCLUDES(_mutex);
  /// paid_control(), unless the debt was recorded, or recorded again, after `since`: it then stands, and the answer is false.
  bool paid_control(const ControlDebt& debt, uint64_t since) DANNAN_EXCLUDES(_mutex);
  /// Every CONTROL debt of each of `ids` that `gone` answers true for is void, its object being
  /// gone: forgotten, durably, with one sync for them all; how many were. `gone` is asked under
  /// this record's lock, so a debt recorded after the object was put again stands: it takes only
  /// locks that are never held on a call here. Throws std::runtime_error when the write fails.
  size_t forget_control(const std::vector<store::ObjectId>& ids, const std::function<bool(const store::ObjectId&)>& gone) DANNAN_EXCLUDES(_mutex);
  /// Every CONTROL debt, ordered by id, kind, dot and put.
  std::vector<ControlDebt> owed_control() const DANNAN_EXCLUDES(_mutex);
  /// Whether `id` owes any CONTROL copies.
  bool control_contains(const store::ObjectId& id) const DANNAN_EXCLUDES(_mutex);
  /// How many CONTROL debts are held.
  size_t control_size() const DANNAN_EXCLUDES(_mutex);

  /// The longest writer a CONTROL debt keeps: an encoded principal of an id and a prefix of
  /// 4096 bytes each, with their kind and lengths.
  static constexpr size_t max_writer = 1 + 4 + 4096 + 4 + 4096;

 private:
  using ControlKey = std::tuple<store::ObjectId, ControlDebt::Kind, contract::RetentionDot, std::optional<contract::PutClaim>>;
  static ControlKey key_of(const ControlDebt& debt) { return {debt.id, debt.kind, debt.dot, debt.put}; }

  void append(std::span<const uint8_t> frame) DANNAN_REQUIRES(_mutex);
  void add(const DataDebt& debt) DANNAN_REQUIRES(_mutex);
  void remove(const DataDebt& debt) DANNAN_REQUIRES(_mutex);
  bool holds(const DataDebt& debt) const DANNAN_REQUIRES(_mutex);
  void compact_if_due() DANNAN_REQUIRES(_mutex);
  void compact() DANNAN_REQUIRES(_mutex);
  void apply(std::span<const uint8_t> frame) DANNAN_REQUIRES(_mutex);
  size_t held() const DANNAN_REQUIRES(_mutex) { return _data_debts + _control.size(); }

  const std::filesystem::path _path;
  const std::shared_ptr<const domain::StorageKey> _key;
  const dannan::status::ScopedLogger _logger;
  dannan::storage::FileSystem& _files;
  const JournalRead _read;
  mutable dannan::contract::Mutex _mutex;
  std::unique_ptr<SealedJournal> _journal DANNAN_GUARDED_BY(_mutex);
  // The mark each debt was last recorded at. Each object's are never empty: the claims they are owed under, none for the plain one.
  uint64_t _mark DANNAN_GUARDED_BY(_mutex) = 0;
  std::map<store::ObjectId, std::map<std::optional<contract::PutClaim>, uint64_t>> _owed DANNAN_GUARDED_BY(_mutex);
  size_t _data_debts DANNAN_GUARDED_BY(_mutex) = 0;
  struct HeldControl {
    ControlDebt debt;
    uint64_t recorded = 0;
  };
  std::map<ControlKey, HeldControl> _control DANNAN_GUARDED_BY(_mutex);
  size_t _frames DANNAN_GUARDED_BY(_mutex) = 0;
  // Whether the journal holds a frame of a CONTROL debt, paid ones included.
  bool _control_frames DANNAN_GUARDED_BY(_mutex) = false;
};

}  // namespace dagda::ledger
