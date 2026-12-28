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
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "dagda/contract/in_flight.h"
#include "dagda/contract/object_ledger.h"
#include "dagda/export.h"
#include "dagda/ledger/availability.h"
#include "dannan/context.h"
#include "dannan/contract/published.h"
#include "dannan/contract/time_source.h"
#include "dannan/sched/retry.h"

namespace dagda::store {

/// What the survey runs with: Macha's figures (availability_service.hpp).
struct DAGDA_EXPORT AvailabilityOptions {
  /// Each question to a peer's trie: a presence probe in Macha's port (its
  /// call_deadline.hpp, the maintainer 2026-11-11), waited on synchronously, so it ends sooner
  /// when it moves no byte for call_no_progress (control_no_progress_deadline).
  std::chrono::milliseconds call{std::chrono::minutes(2)};
  /// How long such a question may go without moving a byte before it ends.
  std::chrono::milliseconds call_no_progress{30000};
  /// A survey reads the whole referenced set, so the next waits this many
  /// times the last one's cost: a twentieth of the node's time.
  unsigned share = 20;
  /// The copies an object is placed on, against which the survey counts what is short of them;
  /// under 2 nothing is short. A Node sets it to its store's.
  size_t replication = 0;
  /// While a disk is being seeded the holdings cannot be named: looked at
  /// again this often.
  std::chrono::milliseconds seed_retry{5000};
  /// A peer that could not answer is asked again after this, doubling to the
  /// ceiling; an answer clears it.
  std::chrono::milliseconds retry_floor{1000};
  /// The longest wait between two questions to a peer that does not answer.
  std::chrono::milliseconds retry_ceiling{300000};
  /// Each peer's trie diff: the prefixes one may make this node ask before it counts as unable to
  /// answer (a peer's counts steer the descent, so they are bounded).
  ledger::TrieDiffOptions diff{};
  /// The clock the survey's pacing and retries run on (a survey's cost is always
  /// real time, as Macha's is). None: the node's. An owner's pass on its own clock
  /// gives it, as Macha's refresh takes its pass's now.
  const dannan::contract::TimeSource* time = nullptr;
};

/// What a pass throws once its owner stops.
using ledger::MaintenanceStopping;

/// One survey's result: immutable once published.
struct DAGDA_EXPORT AvailabilitySnapshot {
  /// The inventory's generation it was made against.
  uint64_t generation = 0;
  /// When it ended, on the node's wall clock.
  uint64_t surveyed_unix_ms = 0;
  /// What is missing here, and what each peer lacks and holds.
  ledger::AvailabilitySurvey survey;
  /// How many of the referenced objects were short of copies when the peers were last asked.
  ledger::CopyCount copies;
};

/// The availability survey of one class (requirement L8; Macha's service/availability_
/// service.cpp, its path table left to Macha): what is referenced, as the
/// inventory the collector built from the owner's ReachabilityProvider says,
/// joined against this node's held trie for what it lacks (missing_here), and
/// diffed against the held trie of each peer that should hold the class over the network for
/// what each peer lacks (peer_lacks) and what no reachable node holds
/// (unavailable). Each diff runs its rounds against the one snapshot its root
/// question pinned on the peer (the storage server answers them). Repair
/// works from these lists: it never walks the store or probes a peer.
///
/// DATA is surveyed against the peers that host extents. CONTROL is held by every member, so it is
/// surveyed against every one that runs Dagda; there what a peer lacks is what it has still to be
/// sent, and the copies counted short are those under the copy count, not under every member.
///
/// Peers are asked again when the membership changed, a hosting peer joined
/// or left, a peer's DATA shrank (for the DATA survey), or after a backoff when one could not
/// answer. What the inventory or this node's holdings changed, or a peer's
/// storage growing while something is missing, waits for the duty share. A
/// gain alone asks nobody: what this node gained was already available.
/// The same diffs say where a peer's record of an object both hold names classes this node's does
/// not, or knows them where this node's does not: those it hands to `learn`, so holders come to
/// agree, each by its own surveys. It is no change that asks the peers again.
///
/// Nothing is surveyed while a disk is being seeded or, with an owner, before the first
/// inventory. With no owner everything held is surveyed, inventory or not, and
/// unnamed() says which of it counts: asked of an object as it is sent, not of each
/// difference found. The copies counted then take in what was released and is not yet
/// swept. A node whose owner registers late sends what the owner let go until it does;
/// the collector of a peer that has its owner sweeps it.
///
/// refresh() has one owner (the node's maintenance); every reader is
/// thread-safe and waits on nothing.
class DAGDA_EXPORT AvailabilityService {
 public:
  /// Object ids, sorted.
  using MissingHere = std::shared_ptr<const std::vector<ObjectId>>;
  /// By peer, what it lacked.
  using Lacks = std::shared_ptr<const ledger::PeerLacks>;
  /// By peer, what it held.
  using Holds = std::shared_ptr<const ledger::PeerHolds>;

  /// Records what other holders say of the classes of objects held here (StoragePool::learn_classes).
  using LearnClasses = std::function<void(std::span<const ledger::ObjectClasses>)>;
  /// What the class counts while no owner's provider says what is referenced: everything held, but for
  /// what was claimed here and is wholly released, which the collector may take.
  struct Unowned {
    /// Whether there is no owner now. Thread-safe; waits on nothing.
    std::function<bool()> now;
    /// Whether an object was claimed here and every claim is released (contract::ClaimStore::released).
    std::function<bool(const ObjectId&)> released;
  };
  /// The most objects one call of it is given.
  static constexpr size_t learn_batch = 256;

  /// `ledger` supplies the inventory and this node's held view; both outlive
  /// the service. `learn` is called within refresh(), and may wait on the state device; none, and
  /// nothing is learnt. `surveyed`: the class whose objects the survey is of.
  /// `unowned`: none, and only what an inventory names is ever surveyed.
  AvailabilityService(dannan::Context& context, const contract::ObjectLedger& ledger, LearnClasses learn, AvailabilityOptions options = {},
                      Unowned unowned = {}, contract::RetentionClass surveyed = contract::RetentionClass::data);
  /// Not copied: it is one node's.
  AvailabilityService(const AvailabilityService&) = delete;
  /// Not assigned.
  AvailabilityService& operator=(const AvailabilityService&) = delete;

  /// What refresh() waits on.
  static constexpr dannan::sched::Waits refresh_waits = dannan::sched::Waits::state_device | dannan::sched::Waits::network | dannan::sched::Waits::locks;
  /// Brings the survey up to date if something that could change the answer
  /// has happened since the last. Returns whether peers were asked. `pause`
  /// is called between pages and rounds. Single owner.
  bool refresh(const std::function<void()>& pause = {});
  /// The owner begins to stop: the question refresh() is waiting on ends at once and none is asked
  /// after, so a peer that does not answer never holds the stop (law 4). Idempotent; thread-safe;
  /// waits on nothing.
  void begin_stop() noexcept { _calls.stop(); }

  /// The last survey, or null before the first. A pointer copy.
  std::shared_ptr<const AvailabilitySnapshot> snapshot() const { return _snapshot.handle(); }
  /// What is referenced that this node lacked at the last survey, sorted;
  /// null before the first. Repair pulls from it.
  MissingHere missing_here() const { return _missing.handle(); }
  /// Per peer, what it lacked of what this node holds; repair pushes from it.
  Lacks peer_lacks() const { return _lacks.handle(); }
  /// Per peer, what it held of what this node lacks, from the same diffs; null
  /// before the first survey that asked. A survey that asks nobody (a gain alone)
  /// leaves the last one standing: what this node has gained since is no longer
  /// lacking, and a reader takes it with missing_here().
  Holds peer_holds() const { return _holds.handle(); }
  /// While no owner says what is referenced, whether an object no inventory names counts all the
  /// same; none while one does, when only what the inventory names counts. The answer is
  /// thread-safe and may wait on the state device.
  std::function<bool(const ObjectId&)> unnamed() const;
  /// The last survey found no reachable node holding it.
  bool unavailable(const ObjectId& id) const;
  /// When refresh() next has something to do with no new event.
  std::optional<dannan::contract::TimePoint> due() const noexcept { return _due; }
  /// refresh() was not called, held by its caller until `until`: due() says so.
  void defer(dannan::contract::TimePoint until) { _due = until; }

 private:
  dannan::Context& _context;
  const contract::ObjectLedger& _ledger;
  const LearnClasses _learn;
  const AvailabilityOptions _options;
  const Unowned _unowned;
  const contract::RetentionClass _class;
  const dannan::contract::TimeSource& _time;
  const dannan::status::ScopedLogger _logger;
  // The questions refresh() waits on, which the stop ends.
  contract::InFlightCalls _calls{"the node is stopping; the survey's call to the peer was cancelled"};
  dannan::contract::Published<AvailabilitySnapshot> _snapshot;
  dannan::contract::Published<ledger::PeerLacks> _lacks;
  dannan::contract::Published<ledger::PeerHolds> _holds;
  dannan::contract::Published<std::vector<ObjectId>> _missing;

  // refresh()'s own: what the last survey saw.
  bool _surveyed = false;
  bool _surveyed_everything = false;  // With no owner.
  contract::ObjectLedger::InventoryHandle _joined_inventory;
  contract::HeldIdentity _joined_identity;
  dannan::contract::TimePoint _surveyed_at{};
  dannan::contract::TimePoint::duration _surveyed_cost{};
  // A survey a peer could not finish: retried from retry_floor, doubling to
  // retry_ceiling, never parked; an answer clears it.
  dannan::sched::RetryState _retry;
  std::optional<dannan::contract::TimePoint> _retry_at;
  std::optional<dannan::contract::TimePoint> _due;
  // NodeEvents::membership at the last survey: joins, leaves, place,
  // capabilities, path class and incarnation, never an advert.
  uint64_t _surveyed_membership = 0;
  // Each peer asked and, for DATA, the storage it advertised.
  std::vector<std::pair<dannan::identity::NodeId, uint64_t>> _surveyed_peers;
};

}  // namespace dagda::store
