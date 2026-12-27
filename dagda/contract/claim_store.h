//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <vector>

#include "dagda/contract/id_lookup.h"
#include "dagda/export.h"
#include "dagda/store/object_id.h"
#include "dannan/identity/crypto.h"
#include "dannan/identity/node_id.h"
#include "dannan/sched/work.h"

// The claims a node holds: the objects it has durably promised to keep, each
// by causal dot (requirement L12). Owned by the store; above the ledger it is
// reached only through the ledger. Implemented by ledger::RetentionStore.
namespace dagda::contract {

using ObjectId = store::ObjectId;
using NodeId = dannan::identity::NodeId;

// The wire and disk values are layout v18's.
enum class RetentionClass : uint8_t {
  data = 1,
  control = 2,
};

// One claim's causal identity: the writing node and its sequence.
struct DAGDA_EXPORT RetentionDot {
  NodeId origin{};
  uint64_t sequence = 0;
  auto operator<=>(const RetentionDot&) const = default;
};

// What a head has observed of each node's claim writes.
using RetentionClock = std::map<NodeId, uint64_t>;

/// A space's identity, as heads::space_id gives it. Zero names no space.
using SpaceId = dannan::identity::Hash256;

/// What a claim that names its space stands for.
enum class ClaimKind : uint8_t {
  /// A commit named the object; the sequence is the commit's.
  commit = 1,
  /// An operation put the object and may still name it; the sequence is the put's number.
  put = 2,
};

/// A claim that names its space: whose it is and up to which sequence.
struct DAGDA_EXPORT NamedClaim {
  /// The space whose head names the object, or may; never zero.
  SpaceId space{};
  /// A commit's or a put's.
  ClaimKind kind = ClaimKind::commit;
  /// Who committed or put; never zero.
  NodeId author{};
  /// The commit's sequence or the put's number; never zero.
  uint64_t sequence = 0;
  /// By space, kind, author, then sequence.
  auto operator<=>(const NamedClaim&) const = default;
};

/// What a put says of itself to every holder: the space it is for, whose hold it is under and that
/// hold's number. The claim it makes keeps the object there until the number is closed.
struct DAGDA_EXPORT PutClaim {
  /// The space whose head may come to name the object; never zero.
  SpaceId space{};
  /// The writer whose hold it is; never zero.
  NodeId author{};
  /// The hold's number; never zero.
  uint64_t number = 0;
  /// The claim a holder makes of it.
  NamedClaim claim() const { return {space, ClaimKind::put, author, number}; }
  /// By space, author, then number.
  auto operator<=>(const PutClaim&) const = default;
};

/// How far one space's head has seen each author. A release takes the claims at or below these, of
/// this space alone.
struct DAGDA_EXPORT SpaceMark {
  /// The space released for; never zero.
  SpaceId space{};
  /// Each author's last commit the head has seen.
  RetentionClock commits;
  /// Each author's highest number at or below which every put is closed.
  RetentionClock closed_puts;
};

/// What is kept of one author's claims of one kind, on one object for one space.
struct DAGDA_EXPORT NamedClaimState {
  /// The space.
  SpaceId space{};
  /// A commit's or a put's.
  ClaimKind kind = ClaimKind::commit;
  /// The author.
  NodeId author{};
  /// The highest claim that stands; zero for none.
  uint64_t claimed = 0;
  /// The highest sequence a release that took a claim had seen; zero for none.
  uint64_t released = 0;
  /// Equal when every part is.
  bool operator==(const NamedClaimState&) const = default;
};

/// The claims a node holds: what it has durably promised to keep, whose claim each is, and what ended it.
class DAGDA_EXPORT ClaimStore {
 public:
  virtual ~ClaimStore() = default;

  // Every operation takes the store's lock, which writes, lookups (a ledger
  // node read) and compaction hold across their state-device I/O and nothing
  // holds across DATA or network I/O.

  // Claim writes: one durable journal frame per 65,536 ids. A dot with no
  // origin or a zero sequence throws std::invalid_argument.
  static constexpr dannan::sched::Waits write_waits = dannan::sched::local_waits;
  static constexpr dannan::sched::ThreadSafety write_safety = dannan::sched::ThreadSafety::thread_safe;
  virtual void retain(RetentionClass, const ObjectId&, const RetentionDot&) = 0;
  virtual void retain_batch(RetentionClass, const std::vector<ObjectId>&, const RetentionDot&) = 0;
  // Every claim of many dots, durable together: a journal frame a dot, and one sync.
  virtual void retain_dots(RetentionClass, const std::map<RetentionDot, std::vector<ObjectId>>&) = 0;
  /// Claims each claim's objects for its space, all durable under one sync when it returns. Returns the
  /// objects refused, sorted and unique: a release had already seen the sequence, so no claim of it
  /// stands. A claim already held is not written. Neither the spaces nor the authors that claim one
  /// object are bounded. Throws std::invalid_argument for a claim with no space, author or sequence;
  /// then none was made.
  virtual std::vector<ObjectId> retain_named(RetentionClass, const std::map<NamedClaim, std::vector<ObjectId>>&) = 0;
  /// As retain_named, but what it writes is durable only once sync_claims() has returned: for a deferred
  /// put, whose barrier answers for the claim and the bytes together. The claims stand at once.
  virtual std::vector<ObjectId> retain_named_deferred(RetentionClass, const std::map<NamedClaim, std::vector<ObjectId>>&) = 0;
  /// Makes every claim made so far durable, one a failed write dropped from the journal included.
  /// Throws std::runtime_error if it cannot, and goes on throwing until it can.
  virtual void sync_claims() = 0;
  /// Whether every claim made so far is durable. Waits for the lock, never the device.
  virtual bool claims_synced() const = 0;

  // Claim reads, from the class's ledger; `retained_ids` and `claim_objects`
  // are linear in the class's claims.
  static constexpr dannan::sched::Waits read_waits = dannan::sched::local_waits;
  static constexpr dannan::sched::ThreadSafety read_safety = dannan::sched::ThreadSafety::thread_safe;
  /// Whether any claim on the object stands, one that names its space or one that does not.
  virtual bool retained(RetentionClass, const ObjectId&) const = 0;
  /// Whether the object was claimed here and no claim on it stands now, over the claims that name a space
  /// and those that do not, read together. False for one never claimed here, and once its record is pruned.
  virtual bool released(RetentionClass, const ObjectId&) const = 0;
  // The next claimed object after `cursor`, which it moves; none, with
  // `complete` set and the cursor back at the start, at the end.
  virtual std::optional<ObjectId> next_retained(RetentionClass, std::optional<ObjectId>& cursor, bool& complete) const = 0;
  virtual std::vector<ObjectId> retained_ids(RetentionClass) const = 0;
  virtual size_t claim_objects(RetentionClass) const = 0;
  // Diagnostic: the observed-remove state of one object, `adds` and
  // `removed` keyed by origin. Empty when the object has no state.
  struct Claims {
    std::map<NodeId, uint64_t> adds;
    std::map<NodeId, uint64_t> removed;
    /// When this node's host last put the object again, Unix ms; zero for never (see `put_again`).
    uint64_t put_again_ms = 0;
  };
  virtual Claims claims(RetentionClass, const ObjectId&) const = 0;
  /// Everything kept of the claims that name a space on one object, by space, kind and author.
  virtual std::vector<NamedClaimState> named_claims(RetentionClass, const ObjectId&) const = 0;
  /// This node's host puts an object the claims already know, held or released: a commit may name it
  /// again, so it waits the whole grace from `unix_ms`, on this node's clock. Durable when it returns.
  /// Whether it was recorded: an object with no record keeps none, and an earlier time changes nothing.
  /// A claim or a release leaves the time as it is; it goes with the record.
  virtual bool put_again(RetentionClass, const ObjectId&, uint64_t unix_ms) = 0;

  // Releases the claims a complete horizon no longer refers to and whose
  // writes its clock has observed: a claim from a dot the clock does not
  // dominate survives. Bounded; one journal frame a slice. Single owner (the
  // collector): the store keeps the walk's position.
  static constexpr dannan::sched::Waits release_waits = write_waits;
  static constexpr dannan::sched::ThreadSafety release_safety = dannan::sched::ThreadSafety::single_owner;
  virtual size_t release_unreferenced(RetentionClass, const IdLookup& live, const RetentionClock& observed, size_t operation_budget) = 0;
  // Releases, on the named objects only, the claims `observed` dominates, by
  // the same observed-remove rule and journal frame as release_unreferenced:
  // a claim from a dot the clock does not dominate survives, and an add the
  // clock has already seen removed is refused when it arrives late. The
  // instant delete's release. Returns the objects whose state changed.
  static constexpr dannan::sched::Waits release_observed_waits = write_waits;
  static constexpr dannan::sched::ThreadSafety release_observed_safety = dannan::sched::ThreadSafety::thread_safe;
  virtual size_t release_observed(RetentionClass, const std::vector<ObjectId>& ids, const RetentionClock& observed) = 0;
  /// Releases, on the named objects, one space's claims the mark has seen: commits by its commits, puts
  /// by its closed puts. Another space's claims, and claims with no space, are left. Returns the
  /// objects whose state changed. Throws std::invalid_argument for a mark with no space.
  virtual size_t release_named(RetentionClass, const std::vector<ObjectId>& ids, const SpaceMark&) = 0;
  // Forgets causality tombstones once no claim remains and the object is
  // absent. Bounded; one journal frame. `exists` is called without the lock,
  // so this also waits on whatever `exists` waits on. Single owner (the
  // collector): the store keeps the walk's position.
  static constexpr dannan::sched::Waits prune_waits = dannan::sched::local_waits;
  static constexpr dannan::sched::ThreadSafety prune_safety = dannan::sched::ThreadSafety::single_owner;
  virtual size_t prune_unclaimed(RetentionClass, const std::function<bool(const ObjectId&)>& exists, size_t operation_budget) = 0;
  // Checkpoints the ledger and empties the journal past a threshold.
  static constexpr dannan::sched::Waits compact_waits = dannan::sched::local_waits;
  static constexpr dannan::sched::ThreadSafety compact_safety = dannan::sched::ThreadSafety::thread_safe;
  virtual bool compact_if_needed(size_t record_threshold = 4096) = 0;
};

}  // namespace dagda::contract
