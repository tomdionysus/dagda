//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "dagda/domain/domain_id.h"
#include "dagda/domain/storage_key.h"
#include "dagda/export.h"
#include "dagda/heads/cache_seed.h"
#include "dagda/heads/exchange.h"
#include "dagda/heads/node_pack.h"
#include "dagda/heads/space.h"
#include "dagda/ledger/holds.h"
#include "dagda/store/distributed_store.h"
#include "dagda/store/local_store.h"
#include "dagda/store/persistent_cache.h"
#include "dannan/context.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/sched/work.h"

namespace dagda::heads {

/// A commit's claims on the node's store, as Macha's retain_metadata_publication makes them.
class DAGDA_EXPORT StoreClaimBarrier final : public ClaimBarrier {
 public:
  /// Claims through `store`; `on_claimed` is told after each commit's claims are made.
  StoreClaimBarrier(store::DistributedStore& store, std::function<void()> on_claimed) : _store(store), _on_claimed(std::move(on_claimed)) {}
  /// Tells `on_claimed`.
  void claimed() override {
    if (_on_claimed) _on_claimed();
  }
  /// Claims each DATA object on this node; returns those it does not hold.
  std::vector<ObjectId> retain_data_here(const std::vector<ObjectId>& ids, const Dot& dot) override;
  /// Claims each DATA object where it is held; returns those no node present holds.
  std::vector<ObjectId> retain_data(const std::vector<ObjectId>& ids, const Dot& dot) override;
  /// Claims each CONTROL object on this node, fetching what it lacks; says which no node present gave.
  ControlClaimed retain_control_here(const std::vector<ObjectId>& ids, const Dot& dot) override;
  /// Makes each CONTROL object on this node young; returns those it does not hold.
  std::vector<ObjectId> renew_control_here(const std::vector<ObjectId>& ids) override;
  /// Makes each DATA object on this node young; returns those it does not hold.
  std::vector<ObjectId> renew_data_here(const std::vector<ObjectId>& ids) override;
  /// Marks every other member behind in the store's record; HeadsNotReady when that is full.
  uint64_t owe_peers(const Dot& dot, const std::vector<ObjectId>& elsewhere) override;
  /// Leaves each member still owed to the store's walk.
  void leave_to_walk(uint64_t ticket) noexcept override { _store.leave_claims_to_walk(ticket); }
  /// Makes the commit's claims on each member present.
  void retain_on_peers(const SpaceId& space, const Dot& dot, const CommitClaims& claims, uint64_t ticket) override;

 private:
  store::DistributedStore& _store;
  const std::function<void()> _on_claimed;
};

/// A node-local space's claims (D3). Its tree nodes are in its own pack, which the space collects
/// itself, so it claims no CONTROL object, and nothing goes to a peer. Its values and its head name
/// no DATA and no CONTROL object: a claim made here under a node-local dot would have nothing to
/// release it, so every object is answered as not held, and a commit that names one afresh is
/// refused, saying which.
class DAGDA_EXPORT NodeLocalClaimBarrier final : public ClaimBarrier {
 public:
  /// Nothing to tell.
  void claimed() override {}
  /// Every DATA object is unheld.
  std::vector<ObjectId> retain_data_here(const std::vector<ObjectId>& ids, const Dot&) override { return ids; }
  /// Every DATA object is unheld.
  std::vector<ObjectId> retain_data(const std::vector<ObjectId>& ids, const Dot&) override { return ids; }
  /// No CONTROL claim is made, and every object is absent. The commit refuses those among them that it
  /// names afresh (Introduced::brought); the tree's own nodes, which the space's pack holds, are not.
  ControlClaimed retain_control_here(const std::vector<ObjectId>& ids, const Dot&) override { return {true, ids}; }
  /// Nothing goes to a peer.
  void retain_on_peers(const SpaceId&, const Dot&, const CommitClaims&, uint64_t) override {}
};

/// Where a space's tree nodes come from when this node lacks one: a peer's history push applied in
/// its handler, maintenance's import under a space's mutation lock, and a caller's commit or read.
/// Every peer is asked at once and the whole fetch waits `bound` at most, so a peer that does not
/// answer holds none of them (the maintainer, 2026-12-02). A node not fetched in time fails that
/// import, commit or read, saying which node; the next pass, or the caller, asks again.
class DAGDA_EXPORT BoundedTreeNodeSource final : public store::ControlObjectSource {
 public:
  /// Fetches through `store`, each fetch `bound` at most, and what is `left` when that is less: with
  /// none left no peer is asked.
  BoundedTreeNodeSource(store::DistributedStore& store, std::chrono::milliseconds bound, std::function<std::chrono::milliseconds()> left = {})
      : _store(store), _bound(bound), _left(std::move(left)) {}
  /// True when the node is local on return.
  bool ensure_control_local(const ObjectId& id) override {
    const auto bound = _left ? std::min(_bound, _left()) : _bound;
    if (bound <= std::chrono::milliseconds::zero()) return false;
    return _store.ensure_control_local_within(id, bound, dannan::sched::FrameType::control);
  }

 private:
  store::DistributedStore& _store;
  const std::chrono::milliseconds _bound;
  const std::function<std::chrono::milliseconds()> _left;
};

/// The node's head spaces, at `state/heads/<space id in hex>/` under the node's state directory, and the one thread the Context's
/// asynchronous forms run on: commits wait on devices and locks, which the io context's threads must
/// not. Replay's node store writes every node it is given and fetches what it reads through the
/// store's ensure_control_local.
///
/// What peers ask of a space comes in here and goes to its Exchange, whichever space the message's
/// id names, and the handler bound for each type is told who asked.
///
/// A history push, a commit offer and an acceptance run on a thread of their own, `dagda.heads.handle`,
/// and are answered when they end: applying one may fetch a tree node from a peer, which must not hold
/// the io thread that delivered it.
///
/// Thread-safe. Lock order: _mutex, then a space's; the queues' locks nest in nothing.
class DAGDA_EXPORT Spaces {
 public:
  /// Every operation is thread-safe.
  static constexpr dannan::sched::ThreadSafety safety = dannan::sched::ThreadSafety::thread_safe;
  /// open(): a replay, which waits as Space::open_waits.
  static constexpr dannan::sched::Waits open_waits = Space::open_waits;
  /// find() and exchange(): nothing.
  static constexpr dannan::sched::Waits find_waits = dannan::sched::Waits::none;

  /// What the spaces run on; the node fills it.
  struct Services {
    dannan::Context& context;                                              ///< The node's Dannan context.
    store::LocalStore& control;                                            ///< The CONTROL store tree nodes are kept in.
    store::DistributedStore& store;                                        ///< The node's store, for claims and fetches.
    const store::PersistentBlockCache& cache;                              ///< The cache a node is read through.
    ledger::Holds& holds;                                                  ///< What the node's running operations hold: a commit's tree nodes.
    std::shared_ptr<const domain::StorageKey> content_key;                 ///< The domain's key, sealing a shared space.
    std::shared_ptr<const domain::StorageKey> local_key;                   ///< The node-local key, sealing a node-local space.
    domain::DomainId domain{};                                             ///< The domain every space's id is made in.
    std::filesystem::path state;                                           ///< The node's state directory.
    const dannan::contract::WallClock* wall = nullptr;                     ///< Dates a set-aside head. Required.
    dannan::storage::FileSystem* files = nullptr;                          ///< Makes every space's files durable. Required.
    ExchangeOptions exchange;                                              ///< What each space's exchange runs under.
    std::chrono::milliseconds garbage_grace{std::chrono::hours(24 * 30)};  ///< A set-aside head's wait, the domain's.
    const dannan::contract::TimeSource* time = nullptr;                    ///< What repair's turns are timed by; none: the node's.
    /// In front of the handlers, as the node's Front is of the storage server's.
    std::function<std::optional<dannan::net::Handled>(const dannan::membership::NodeRecord& peer, dannan::sched::FrameType frame,
                                                      const dannan::net::Message& request)>
        front;
    std::function<void()> wake;                           ///< Told that a repair turn may be due.
    dannan::status::NodeEvents::Kind metadata_event = 0;  ///< The node event a metadata change raises.
    dannan::status::NodeEvents::Kind claims_event = 0;    ///< The node event a commit's claims raise.
    FileIdentityReader file_identity;                     ///< Tells a space's files from a copy put back; none: it cannot tell.
    /// The node's maintenance is off, so no convergence loop runs: each exchange fetches what its
    /// caught-up signal learns by a catch-up read on the spaces' thread (Exchange::note_behind).
    bool catch_up = false;
  };

  /// Starts the spaces' thread and binds the routes; no space is open yet.
  explicit Spaces(Services services);
  /// Stops it.
  ~Spaces();
  /// Not copyable.
  Spaces(const Spaces&) = delete;
  /// Not copyable.
  Spaces& operator=(const Spaces&) = delete;

  /// Opens a space and replays it. Throws std::invalid_argument for a policy that waits on another
  /// session or a name already open, and what Replica throws, naming the file, for primary state
  /// that fails with no valid seed. A node-local space (D3) has no exchange: nothing is advertised,
  /// no route answers for it, and its replica and tree nodes are sealed under the node-local key.
  Space& open(SpaceSpec spec) DANNAN_EXCLUDES(_mutex);

  /// Each node-local space's upkeep (Space::upkeep_node_local), its pack compacted to what its heads
  /// reach. The node's maintenance runs it beside history truncation. Waits on the state device.
  /// Returns how many packs were compacted.
  size_t upkeep_node_local() DANNAN_EXCLUDES(_mutex);
  /// The open space; null for one not open.
  Space* find(const SpaceId& space) const DANNAN_EXCLUDES(_mutex);
  /// Its exchange; null for one not open, or a node-local one.
  Exchange* exchange(const SpaceId& space) const DANNAN_EXCLUDES(_mutex);
  /// Every exchange, in opening order. Each lives as long as this.
  std::vector<Exchange*> exchanges() const DANNAN_EXCLUDES(_mutex);
  /// The id `name` has in this node's domain. Waits on nothing.
  SpaceId id_of(std::string_view name) const { return space_id(_services.domain, name); }

  /// Runs `job` on the spaces' thread, unless stopping: false then, and it never runs.
  bool submit(std::function<void()> job) DANNAN_EXCLUDES(_queue_mutex);
  /// Ends the thread; what is queued runs, told by `stopping()`. Waits on what is running.
  /// Idempotent.
  void stop() DANNAN_EXCLUDES(_queue_mutex);
  /// Whether stop() has begun.
  bool stopping() const noexcept { return _stopping.load(std::memory_order_acquire); }

  /// The node's check on what a caller's work may wait on, which the spaces' calls enter.
  dannan::sched::WaitGuard& guard() noexcept { return _guard; }

 private:
  Space& open_node_local_locked(SpaceSpec spec, const SpaceId& id) DANNAN_REQUIRES(_mutex);
  void worker(std::stop_token stop) DANNAN_EXCLUDES(_queue_mutex);
  // A peer's history push, commit offer or acceptance: queued for the handlers' thread and answered
  // when it ends, since applying one may fetch a tree node from a peer (law 4: the io thread that
  // delivered it never waits on the network). 503 once stopping.
  dannan::net::Handled defer(const dannan::membership::NodeRecord& peer, dannan::sched::FrameType frame, dannan::net::Message request,
                             dannan::net::Answer& answer) DANNAN_EXCLUDES(_handle_mutex);
  void handle_worker(std::stop_token stop) DANNAN_EXCLUDES(_handle_mutex);
  // Ends the handlers' thread: what is queued is refused (its Answer dropped), what runs is waited on.
  void stop_handling() DANNAN_EXCLUDES(_handle_mutex);
  // What a peer's request does.
  dannan::net::Handled handle(const dannan::membership::NodeRecord& peer, dannan::sched::FrameType frame, const dannan::net::Message& request);
  // The exchange a message's space id names, or the space that takes unaddressed ones.
  Exchange* addressed_to(const std::optional<SpaceId>& space) const DANNAN_EXCLUDES(_mutex);
  void bind_routes();
  void unbind_routes();

  const Services _services;
  StoreClaimBarrier _barrier;
  NodeLocalClaimBarrier _node_local_barrier;
  BoundedTreeNodeSource _tree_source;
  // The spaces the state held as this node started: one not open yet is held, not absent.
  const std::set<std::string> _held;
  dannan::sched::WaitGuard _guard;
  const dannan::status::ScopedLogger _logger;

  // Held across a replay: spaces open one at a time.
  mutable dannan::contract::IoMutex _mutex;
  // Node-local spaces' generations and node packs: declared before the spaces, so they
  // outlive them. No generations without the node-local key.
  std::unique_ptr<NodeLocalGenerations> _generations;
  std::map<SpaceId, std::unique_ptr<NodePack>> _packs DANNAN_GUARDED_BY(_mutex);
  std::map<SpaceId, std::unique_ptr<Space>> _spaces DANNAN_GUARDED_BY(_mutex);
  std::map<SpaceId, std::unique_ptr<CacheSeed>> _seeds DANNAN_GUARDED_BY(_mutex);
  std::map<SpaceId, std::unique_ptr<Exchange>> _exchanges DANNAN_GUARDED_BY(_mutex);
  std::vector<Exchange*> _opened DANNAN_GUARDED_BY(_mutex);
  Exchange* _unaddressed DANNAN_GUARDED_BY(_mutex) = nullptr;
  std::vector<dannan::net::MessageType> _bound;

  dannan::contract::Mutex _queue_mutex;
  std::condition_variable_any _queue_changed;
  std::deque<std::function<void()>> _queue DANNAN_GUARDED_BY(_queue_mutex);
  std::atomic_bool _stopping{false};
  std::jthread _thread;

  // The handlers' thread: one, so a peer's pushes apply in the order they were delivered, and not
  // the spaces' thread, which runs commits that wait on these peers' answers.
  dannan::contract::Mutex _handle_mutex;
  std::condition_variable_any _handle_changed;
  std::deque<std::function<void()>> _handling DANNAN_GUARDED_BY(_handle_mutex);
  bool _handle_stopping DANNAN_GUARDED_BY(_handle_mutex) = false;
  std::jthread _handle_thread;
};

}  // namespace dagda::heads
