//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "dagda/contract/claim_store.h"
#include "dagda/contract/object_ledger.h"
#include "dagda/export.h"
#include "dagda/store/object_id.h"
#include "dagda/store/persistent_cache.h"
#include "dagda/store/storage_pool.h"
#include "dannan/contract/time_source.h"
#include "dannan/identity/node_id.h"
#include "dannan/sched/work.h"

// The instant delete (the maintainer, 2026-11-04 night, "Claims and space"): a caller that has
// observed the claims on some DATA objects asks every node that may hold them to release those
// claims and drop its copy at once. Safe across a partition because a replica releases only the
// claims the caller's observed clock dominates (the claims' observed-remove rule,
// ClaimStore::release_observed) and keeps its copy while any other claim on it remains or the
// inventory it last published refers to it. A replica with neither an owner registered nor a
// register space open has no state to ask: its claims alone decide, and what no claim ever named
// here it keeps. That inventory is published at the start of each
// collector pass (Node::publish_inventory), never at a commit, so an object a commit has just
// stopped naming is kept until the next pass. What is kept is named, node by node.
namespace dagda::ledger {
class DeleteRecords;
}

namespace dagda::store {

/// What one node did with one object in an instant delete.
enum class RemoveState : uint8_t {
  /// Its copy was deleted now: no claim on it remained, and its inventory did not refer to it or, with
  /// no owner registered and no register space open there, it had been claimed there.
  removed = 0,
  /// It held no copy; the claims the clock dominates were released and none remains.
  absent = 1,
  /// A claim the caller's clock does not dominate remains: the copy stays until the collector releases
  /// it against the owner's head. RemovedObject::claims names each that names no space, and
  /// RemovedObject::named each that names one, which no caller's clock ends.
  kept_by_claim = 2,
  /// The inventory the node last published refers to it, is incomplete, or none has been published;
  /// or, with no owner registered and no register space open there, no claim ever named it there:
  /// the copy stays and the collector decides. A commit does not republish it; the next collector
  /// pass does.
  kept_referenced = 3,
  /// The node refused the caller's scope and changed nothing.
  refused = 4,
  /// The node did not answer, or is a member of the object's replication set that is not present:
  /// nothing is known of its copy.
  unreachable = 5,
};
/// The state's name, as Status and logs give it.
DAGDA_EXPORT const char* remove_state_name(RemoveState) noexcept;

/// One object's fate on one node.
struct DAGDA_EXPORT RemovedObject {
  ObjectId id{};                                 ///< The object.
  RemoveState state = RemoveState::unreachable;  ///< What the node did with it.
  std::vector<contract::RetentionDot> claims;    ///< For kept_by_claim: the claims that remain and name no space, by origin and sequence.
  /// For kept_by_claim: the claims that remain and name their space. No caller's clock ends one, so
  /// none is listed in `claims`, whatever the ledger keeps to stand for it.
  std::vector<contract::NamedClaim> named;
};

/// One node's answer. For refused, `why` is the scope source's reason and `scope_generation` the
/// generation of the scope data it read; for unreachable, why no answer came.
struct DAGDA_EXPORT NodeRemoval {
  dannan::identity::NodeId node{};     ///< The node.
  std::vector<RemovedObject> objects;  ///< One entry per object, in id order.
  std::string why;                     ///< Why it refused or did not answer; empty otherwise.
  uint64_t scope_generation = 0;       ///< For refused: the generation of the scope data it read.
  /// The entry for `id`; null when this node's answer does not name it.
  const RemovedObject* object(const ObjectId& id) const noexcept;
};

/// What an instant delete did, on every node it concerns: every node present (the local one first,
/// then in id order), then the members of an object's replication set that are not present.
/// `finished`: it ran to its end before the deadline; otherwise `why` says what stopped it, and a
/// delete still running may yet land on some nodes (asking again is harmless: the delete is
/// idempotent). Never a bare boolean.
struct DAGDA_EXPORT RemoveEvidence {
  std::vector<ObjectId> sought;    ///< The objects asked for.
  bool finished = false;           ///< It ran to its end before the deadline.
  std::string why;                 ///< What stopped it, or that the deadline passed.
  std::vector<NodeRemoval> nodes;  ///< Each node's answer.

  /// The answer of `node`; null when the evidence does not name it.
  const NodeRemoval* on(const dannan::identity::NodeId& node) const noexcept;
  /// The object's state on `node`; unreachable when the evidence does not name the pair.
  RemoveState state(const dannan::identity::NodeId& node, const ObjectId& id) const noexcept;
  /// Copies deleted by this call, over every node.
  size_t removed() const noexcept;
};

/// A node's answer as its replica gives it: refused (its scope check said no, nothing changed), or
/// one entry per object.
struct DAGDA_EXPORT ReplicaRemoval {
  bool refused = false;                ///< The scope check said no, and nothing changed.
  uint64_t scope_generation = 0;       ///< The generation of the scope data the check read.
  std::string why;                     ///< The scope source's reason, when refused.
  std::vector<RemovedObject> objects;  ///< One entry per object, when not refused.
};

/// Whether a published inventory still describes the owner's state: one behind it is never used
/// destructively (contract/reachability.h). Thread-safe; waits on nothing.
class InventoryCurrency {
 public:
  virtual ~InventoryCurrency() = default;
  /// Nothing when `inventory` describes the owner's state as it is now; otherwise why it may not
  /// be used to delete.
  virtual std::optional<std::string> behind(const contract::InventoryHorizon& inventory) const = 0;
  /// Whether an owner answers for the state. With none, nothing says that an object never claimed
  /// here is not an owner's yet to come.
  virtual bool owned() const { return true; }
  /// Whether there is no state at all to describe, neither an owner's nor an open register
  /// space's: any inventory published is a gone one's and is not read, and the claims alone decide.
  virtual bool by_claims() const { return false; }
};

/// Where a node records what its deletes named (ledger::DeleteRecords), so that a claim made before a delete and
/// delivered after it does not bring the object back. Both or neither; what they point at outlives their user.
struct DAGDA_EXPORT DeleteNotes {
  ledger::DeleteRecords* records = nullptr;           ///< The records; none keeps none.
  const dannan::contract::WallClock* wall = nullptr;  ///< What dates one.
};

/// What a replica works on: this node's DATA pool, its claims, the ledger whose published inventory
/// says what the owner's state refers to (none, or none published: every copy is kept, unless
/// `currency` answers by_claims()), the cache, whose copy goes with the pool's, and the record of what its
/// deletes named.
struct DAGDA_EXPORT RemoveReplica {
  StoragePool& data;                               ///< This node's DATA pool.
  contract::ClaimStore& claims;                    ///< Its claims.
  const contract::ObjectLedger* ledger = nullptr;  ///< Its published inventory; none keeps every copy, as above.
  PersistentBlockCache* cache = nullptr;           ///< The cache whose copy goes with the pool's; none for no cache.
  /// Whether the published inventory is current; none takes it as current.
  const InventoryCurrency* currency = nullptr;
  DeleteNotes deletes{};  ///< Where the delete is recorded; none for no record.
};

/// What remove_here() waits on: the state device (the claims' journal and the delete's record) and the DATA device.
inline constexpr dannan::sched::Waits remove_here_waits = dannan::sched::Waits::state_device | dannan::sched::Waits::data_device;
/// The replica's half, after its scope check: under each object's claim guard
/// (StoragePool::claim_locks), records the delete for every object named, held here or not (one that cannot be
/// recorded throws, with no claim released and no copy gone), releases the DATA claims `observed` dominates (never one that names its
/// space: the clock names none), then removes the local
/// copy of each object no claim of either kind remains on and a complete published inventory does not refer to;
/// one entry per distinct id, in id order. An inventory `currency` says is behind the owner's state
/// keeps every copy, asked once before deciding and again, with the deletions marked, before any
/// goes; `why`, when given, says so. While it answers by_claims(), asked at the same two points, no
/// inventory is read: a copy goes when it was claimed here and every claim is released. Idempotent. `late`, when given, is asked once under the
/// guard before anything is done: true, and nothing is, the answer being empty. It must not wait. Waits as remove_here_waits says; the caller holds
/// the device's admission. Thread-safe.
DAGDA_EXPORT std::vector<RemovedObject> remove_here(const RemoveReplica& replica, std::vector<ObjectId> ids, const contract::RetentionClock& observed,
                                                    std::string* why = nullptr, const std::function<bool()>& late = {});

}  // namespace dagda::store
