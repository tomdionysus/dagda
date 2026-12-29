//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "dagda/agree/space_founding.h"
#include "dagda/contract/reachability.h"
#include "dagda/contract/time_budget.h"
#include "dagda/contract/turn_order.h"
#include "dagda/contract/work_share.h"
#include "dagda/domain/domain.h"
#include "dagda/domain/storage_key.h"
#include "dagda/domain/wrap.h"
#include "dagda/domain/wrap_keys.h"
#include "dagda/export.h"
#include "dagda/heads/head_check.h"
#include "dagda/heads/head_checker.h"
#include "dagda/heads/own_files.h"
#include "dagda/heads/register_reachability.h"
#include "dagda/heads/register_spaces.h"
#include "dagda/heads/space.h"
#include "dagda/heads/spaces.h"
#include "dagda/lease/head_records.h"
#include "dagda/lease/keeper.h"
#include "dagda/lease/local_records.h"
#include "dagda/lease/membership.h"
#include "dagda/ledger/collector.h"
#include "dagda/ledger/holds.h"
#include "dagda/ledger/reference_counts.h"
#include "dagda/ledger/retention.h"
#include "dagda/ledger/retention_ledger.h"
#include "dagda/ledger/union_reachability.h"
#include "dagda/ledger/unplaced_claims.h"
#include "dagda/ledger/unreferenced_since.h"
#include "dagda/maintenance_gates.h"
#include "dagda/store/availability.h"
#include "dagda/store/control_store.h"
#include "dagda/store/data_work.h"
#include "dagda/store/distributed_store.h"
#include "dagda/store/local_store.h"
#include "dagda/store/persistent_cache.h"
#include "dagda/store/repair.h"
#include "dagda/store/storage_pool.h"
#include "dagda/store/storage_server.h"
#include "dagda/store/unkept.h"
#include "dannan/context.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_source.h"
#include "dannan/sched/cpu_pacing.h"
#include "dannan/supervise/startup.h"

namespace dagda {

class Context;
namespace detail {
class NodeAlive;

// Whether the Context may reach a node's parts, and how many of its calls are inside them. Owned by
// the node and by each call while it is inside: the last call out wakes a stop that may already have
// seen the count at zero and gone, and the node with it.
struct ContextCalls {
  std::atomic<bool> alive{false};
  std::atomic<uint64_t> inside{0};
  // Only for stop()'s wait for `inside`; the last call out notifies under it. Taken holding nothing.
  dannan::contract::IoMutex mutex;
  std::condition_variable none_inside;
};
}  // namespace detail

/// The node's DATA admission (Macha's data_inflight_bytes and its foreground
/// reserve, its background concurrency and no-progress window) and its device
/// I/O reserve. Given in NodeOptions::admission; with none there, the node
/// admits everything and has neither the DATA credit arbiter nor the reserve.
struct DAGDA_EXPORT AdmissionOptions {
  /// DATA bytes the credit arbiter admits in flight at once, every class
  /// together: 128 MiB.
  uint64_t data_inflight_bytes = 128ULL * 1024 * 1024;
  /// Of data_inflight_bytes, the bytes only foreground work may take: 32 MiB.
  /// It must be above zero and below data_inflight_bytes, or the node is refused.
  uint64_t foreground_reserve_bytes = 32ULL * 1024 * 1024;
  /// Loader and speculative leases admitted at once; zero: no cap.
  uint64_t background_concurrency = 4;
  /// How long a wait with no deadline of its own lasts while no credit is
  /// released anywhere in the arbiter, then fails: Macha's
  /// dht.data_credit_no_progress_deadline_ms, two minutes by default.
  /// Positive: a facade given Macha's 0 passes the value named in S.3 of
  /// TODO/2026-11-05-second-cutover.md.
  std::chrono::milliseconds no_progress = store::default_no_progress;
  /// Background work admitted while the DATA device is slow, so it trickles
  /// rather than stops.
  uint64_t min_background_under_pressure = 1;
  /// What counts as slow, Macha's dht.io_pressure_*. A zero slowdown_percent turns the
  /// gate off, as Macha's does: admission does not watch the device.
  store::DiskServiceThresholds device_pressure{};
  /// Whether the node runs the device I/O reserve (io). Macha has no device reserve:
  /// its facade turns this off, so a Macha node's DATA work is not capped by it.
  bool device_reserve = true;
  /// The device I/O reserve's slots and the share only control work may take.
  store::IoReserveOptions io{};
};

/// The node's maintenance (the maintainer, 2026-11-04 night: maintenance moves into the
/// node): a repair pass and a GC pass, each on its own schedule on the node's
/// steady time (context.time().source()), on one supervised thread. Macha's
/// pass is one loop every `interval` (config.hpp MaintenanceConfig); repair
/// runs every pass, paced inside by its duty share (RepairOptions), and GC
/// runs every pass until its sweep completes with nothing deferred, then
/// rests gc_interval (Macha's no_progress_backoff, the pause after a pass
/// with nothing to do).
///
/// User access comes first, and background work must happen (docs/principles-and-laws.md,
/// law 2). With neither user access nor bulk writes present (repair's foreground_quiet) nothing
/// here is limited. While either is, the collector, repair and the local stages together have
/// one budget of the thread's time, NodeOptions::share of what passes: they take turns on it,
/// the one refused longest first, and what a run uses past it is paid for before the next.
///
/// After them each pass runs Macha's local stages in its order: rebalance onto
/// the preferred backend, the claims' compaction past 4096 records, DATA pack
/// compaction of one victim per backend, the scrub when its campaign is due,
/// and the held ledgers' verify. Beside user access or bulk writes all but the
/// verify wait for their turn, and rebalance and scrub end with their part of it;
/// begun with neither present, those two yield as soon as one arrives. The verify is
/// paced, never stopped: 4 directories a second, the share of that when busy and
/// never less than 0.25, a pass then a day's rest. Rebalance and scrub spend
/// byte credit: the link's rate times the fraction below, shrunk by the rest of
/// the process's CPU and never below the share, banked to five seconds of the link
/// or an extent.
struct DAGDA_EXPORT MaintenanceOptions {
  /// Whether the node runs its maintenance thread. Off, only
  /// run_maintenance_once() runs a pass: a test's deterministic passes.
  bool automatic = true;
  /// The pass's period: repair and the local stages run once an interval, and GC
  /// every interval until it settles. The thread wakes at least this often to read
  /// the clock again. Floored at a millisecond.
  std::chrono::milliseconds interval{1000};
  /// GC's rest once a pass settles (its sweep complete, nothing deferred): five
  /// minutes. Never less than interval.
  std::chrono::milliseconds gc_interval{300000};
  /// The collector's budgets and retry window, Macha's defaults. The wait is
  /// the domain's (NodeOptions::garbage_grace).
  ledger::CollectorBudgets collector;
  /// Rebalance's and scrub's part of the link while idle: the fraction of the store's
  /// estimated network rate (repair's initial_bandwidth before there is one, capped at
  /// its max_bandwidth) they earn as byte credit. All of it, by default. Never less than
  /// background work's share (NodeOptions::share), whatever is given.
  double idle_bandwidth_fraction = 1.0;
  /// The same while foreground or loader work is present: the share, or this where it is more.
  double busy_bandwidth_fraction = 0.0;
  /// Of that, the scrub's; zero: no scrub.
  double scrub_fraction = 0.02;
  /// A full scrub's period. The next due date is kept at
  /// `<state>/maintenance/scrub.next`, Macha's file, so neither a restart nor the
  /// migration postpones it.
  std::chrono::milliseconds scrub_interval{std::chrono::hours(24 * 30)};
  /// The rest of the process's CPU, as a fraction of one core, above which the
  /// local stages' credit shrinks in proportion (dannan::sched::background_cpu_scale).
  double cpu_target = 0.10;
  /// Where that CPU is read: the process's and the maintenance thread's own seconds,
  /// the real clocks by default. Null: the credit is never shrunk.
  dannan::sched::CpuSource cpu = dannan::sched::system_cpu_sample;
  /// The clocks a pass runs on, for an owner with its own (Macha's MaintenanceClock,
  /// which its trace fixtures move by hand): the steady one is what the pass's
  /// schedule and credit, the collector, repair (unless RepairOptions::time says
  /// otherwise), the survey (AvailabilityOptions::time likewise), the verify's rest
  /// and the activity clocks read; the wall one dates the sightings, the retirements'
  /// ages and the scrub's campaigns. The stores keep NodeOptions::wall, as Macha's
  /// files keep real time. None: the node's, and NodeOptions::wall. Either, given,
  /// outlives the node.
  const dannan::contract::TimeSource* time = nullptr;
  /// The wall clock a pass runs on, as `time` says; null: NodeOptions::wall.
  const dannan::contract::WallClock* wall = nullptr;
  /// The decision trace, Macha's MaintenanceTraceHook: what the collector, repair's
  /// claim walks and the store's repair decide, in Macha's kinds and words. It
  /// reaches repair and the store unless RepairOptions::trace and
  /// DistributedStoreOptions::repair_trace name their own.
  ledger::Collector::Trace trace;
  /// Told each stage a pass reaches, in Macha's names ("metadata-repair", "head-repair",
  /// "history-truncate" and so on), on the thread running it: Macha's enter_stage and its
  /// maintenance_stage_hook. It may hold a stage; one that throws fails the stage.
  std::function<void(std::string_view)> stage;
};

/// What one pass of the local stages did. A `_ran` is false when its gate held
/// it: activity, credit, the schedule or having nothing left to do.
struct DAGDA_EXPORT LocalStages {
  /// Whether rebalance onto the preferred backend ran.
  bool rebalance_ran = false;
  /// What rebalance moved: its objects and bytes, and whether it yielded or completed.
  store::StoragePool::MaintenanceResult rebalance;
  /// Whether the claims' compaction was reached (only while idle).
  bool retention_ran = false;
  /// Whether the claims were compacted: they had passed 4096 records.
  bool retention_compacted = false;
  /// Whether DATA pack compaction ran.
  bool packs_ran = false;
  /// The packs compacted.
  size_t packs_compacted = 0;
  /// Whether the scrub ran.
  bool scrub_ran = false;
  /// What the scrub read: its objects and bytes, and whether it yielded or completed
  /// its campaign.
  store::StoragePool::MaintenanceResult scrub;
  /// Whether the held ledgers' verify ran.
  bool verify_ran = false;
  /// What the verify found, the DATA pool's and the control store's summed: the
  /// directories walked, what was recorded and lost, and whether the pass completed.
  store::LocalStore::VerifyResult verify;
  /// Between the claims' compaction and DATA packs, each in its own try. Head repair runs
  /// busy or not, a no-op unless a head is flagged; history truncation only when idle.
  /// Whether head repair ran: false only with heads off or when stopped first.
  bool heads_repair_ran = false;
  /// Heads re-anchored from a peer, over every space.
  size_t heads_repaired = 0;
  /// Whether history truncation ran.
  bool history_truncate_ran = false;
  /// The spaces whose history records truncation reduced.
  size_t history_truncated = 0;
};

/// What begins a pass's local stages, for an owner running them one by one.
struct DAGDA_EXPORT LocalTurnOptions {
  /// Macha's stop: a stage it reaches throws contract::MaintenanceStopping.
  std::stop_token stop;
  /// Whether a higher class is present, when the owner's pass has decided. None: the
  /// node's activity clocks say.
  std::optional<bool> busy;
  /// What to earn for when no time has passed, as Macha's pass earns a whole
  /// interval (maintenance.cpp:388-390). None earns nothing.
  std::optional<std::chrono::milliseconds> when_no_time_passed;
};

/// What has happened that a Macha pass wakes for, one monotonic count per kind:
/// Macha's four events. `topology` is Dannan's membership, the roster's changes less
/// its adverts, because Macha's own topology event never moved on a peer's storage
/// figures. Metadata and claims are the owner's to notify, under those names.
struct DAGDA_EXPORT MaintenanceEvents {
  /// Dannan events of the kind "storage".
  uint64_t storage = 0;
  /// Dannan events of the kind "metadata".
  uint64_t metadata = 0;
  /// Dannan's membership events.
  uint64_t topology = 0;
  /// Dannan events of the kind "claims".
  uint64_t claims = 0;
  /// The four counts summed: what begin_local_stages() measures rebalance's rest against.
  uint64_t total() const noexcept { return storage + metadata + topology + claims; }
};

/// One pass's local stages: what begin_local_stages() decided, and in `stages`
/// what the stages run on it did. A default one (the node not running) runs nothing.
struct DAGDA_EXPORT LocalTurn {
  /// Due whatever the activity, with full credit: run_maintenance_once()'s turn.
  bool forced = false;
  /// Whether foreground or loader work was present when the turn began.
  bool busy = false;
  /// Busy, and not the local stages' turn on background work's share: every stage but head
  /// repair and the verify is skipped.
  bool held = false;
  /// Whether a scrub campaign is due on the pass's wall clock (and scrub_fraction is above zero).
  bool scrub_due = false;
  /// When the turn began, on the pass's steady clock.
  dannan::contract::TimePoint now{};
  /// When the turn began, on the pass's wall clock, in Unix milliseconds.
  uint64_t wall_ms = 0;
  /// The count of events rebalance's rest is measured against.
  uint64_t events = 0;
  /// The turn's stop, from LocalTurnOptions::stop.
  std::stop_token stop;
  /// What the stages run on this turn did, filled as each runs.
  LocalStages stages;
};

/// The verify's credit in directories after `seconds` more (Macha's rate): 4 a
/// second, `share` of that while `busy` and never less than 0.25, banked to at most 256.
inline double ledger_verify_credit(double credit, double seconds, bool busy, double share = 0.0) noexcept {
  return std::min(256.0, credit + seconds * (busy ? std::max(0.25, 4.0 * share) : 4.0));
}

/// What one run_maintenance_once() did: the GC pass's report, or why none
/// ran (the provider's error),
/// and the repair pass.
struct DAGDA_EXPORT MaintenanceReport {
  /// What metadata repair did first, a turn per space.
  std::vector<heads::RepairTurn> metadata;
  /// The GC pass's report; none when no pass ran, and gc_skipped says why.
  std::optional<ledger::PassReport> gc;
  /// Why no GC pass ran, or why it failed: the provider's error, or metadata repair holding
  /// the pass. Empty when it ran, also with no provider registered and no register space open,
  /// when it is the DATA sweep on this node's claims alone.
  std::string gc_skipped;
  /// What the repair pass did; default when it failed (logged) or metadata repair held the pass.
  store::RepairPass repair;
  /// What the local stages did; nothing ran when metadata repair held the pass.
  LocalStages local;
};

/// What a node runs with: plain values an owner's config reader fills. The
/// node makes them agree where two parts must: the domain seals the pool, the
/// control store, the cache and the state layout and is the store's and the
/// server's; the extent size is the store's everywhere; every ledger is under
/// the node-local key, and the one ledger cache is divided as Macha divides it.
struct DAGDA_EXPORT NodeOptions {
  /// Dagda's state: the layout marker, the ledgers and, by default, the
  /// control store. For Macha the one state directory, Dannan's too (Macha's
  /// operator ruling, 2026-11-13: one state directory, Macha's state_path).
  /// Required: empty, the node is refused.
  std::filesystem::path state;
  /// The domain this node's store holds; until the catalogue (step 4) a node
  /// holds one domain, v1 (Macha's), whose key the node's constructor takes. A
  /// node of any role but member is refused until the catalogue.
  domain::Domain domain = domain::domain_v1_descriptor();
  /// The domain's wait (the maintainer, 2026-11-04 night: settable per domain): an
  /// unreferenced, unclaimed object goes only once this node has seen it so
  /// for this long on its own clock, and a retirement is collectable this
  /// long after it was stamped. Macha's 30 days. Carried here for the node's
  /// one domain until the catalogue (step 4), whose domain descriptor
  /// carries it.
  std::chrono::milliseconds garbage_grace{std::chrono::hours(24 * 30)};
  /// DATA backends, packing and the durability window. Its sealing, role, ledger
  /// key and ledger cache share are the node's, whatever is given.
  store::StoragePoolOptions pool;
  /// The control store; its sealing is the domain's.
  store::ControlStoreOptions control;
  /// The persistent block cache; its sealing is the domain's. A cache root another
  /// process holds turns the cache off rather than refusing the node.
  store::CacheOptions cache;
  /// The one ledger cache, in bytes, divided among the DATA pool's, the control
  /// store's, the claims' and the reference counts' ledgers as Macha divides it.
  uint64_t ledger_cache_bytes = store::default_ledger_cache_bytes;
  /// The DATA admission and device reserve. Nothing: the node admits everything.
  std::optional<AdmissionOptions> admission = AdmissionOptions{};
  /// The storage server; its extent size and domain are the store's.
  store::StorageServerOptions server;
  /// The distributed store; its domain is the node's, and its repair trace
  /// MaintenanceOptions::trace unless it names its own.
  store::DistributedStoreOptions store;
  /// The availability survey; its time is MaintenanceOptions::time unless it names its own.
  store::AvailabilityOptions availability;
  /// What background work and bulk writes are promised beside user access. An idle node gives
  /// background work everything, whatever this says.
  contract::WorkShareOptions share;
  /// Repair; its extent size is the store's, its share the node's, and its time and trace
  /// MaintenanceOptions' unless it names its own. Its foreground_quiet is the
  /// window in which foreground or loader work counts as present, everywhere in the node.
  store::RepairOptions repair;
  /// The node's maintenance thread and its passes.
  MaintenanceOptions maintenance;
  /// The lease keeper's.
  lease::LeaseOptions leases;
  /// The times an act of founding an agreement space keeps (Node::space_founding()).
  agree::SpaceFoundingOptions founding;
  /// How often the node's figures are published to Dannan's Status surface.
  std::chrono::milliseconds status_interval{10000};
  /// The clock dates on disk are written by; the steady clock is the node's,
  /// from context.time().source(). Required: it outlives the node.
  const dannan::contract::WallClock* wall = nullptr;
  /// The file system every durable write and directory sync of the node goes through. Required:
  /// it outlives the node.
  dannan::storage::FileSystem* files = nullptr;
  /// The store's pack and object files are read and written through it: a store::PosixLocalStoreFiles
  /// the composition root makes, in a running node. Required: it outlives the node.
  store::LocalStoreFiles* store_files = nullptr;
  /// How a file is asked for its inode and birth time, by which a node opened on a state put back
  /// from a backup knows it. Nothing: it cannot tell.
  heads::FileIdentityReader file_identity = heads::host_file_identity;
  /// How the claims' journal is made durable: fsync(2) on the state device. Called under the claims' lock.
  ledger::JournalSync claims_sync = ledger::sync_journal_file;
  /// In front of the storage server: a request it answers is not passed on
  /// (an owner's fault injection or accounting). Nothing: the server answers.
  /// It sees the head spaces' requests too, on the threads handling requests.
  std::function<std::optional<dannan::net::Handled>(const dannan::membership::NodeRecord& peer, dannan::sched::FrameType frame,
                                                    const dannan::net::Message& request)>
      front;
  /// Each stage as it opens and stops ("open storage-pool", "stop
  /// storage-pool"), as the node logs it, on the thread opening or stopping the
  /// node. An open stage is told before its work, and the node waits for the
  /// call: Macha's StartupStageHook, which may hold a stage to stall a startup.
  std::function<void(std::string_view)> trace;
  /// Macha's StartupStageHook in Macha's stage names: "data-storage" on the thread
  /// recovering the DATA pool, and "control-storage", "cache", "retention" and,
  /// with heads, "metadata" on the thread opening the node, the two recovering side
  /// by side (Macha's local_state.cpp:57-79 at f0597a4). Each is told before its
  /// plane's work and the node waits for the call, so a stage may be held. Called
  /// from both threads at once: it must be thread-safe.
  std::function<void(std::string_view)> startup_stage;
  /// Ticked by each unit of recovery as the stores open: an owner's, outliving
  /// the node, for its stall gate over the construction (Macha's
  /// service_startup_no_progress). Nothing: only the node sees them.
  dannan::supervise::StartupProgress* startup_progress = nullptr;
  /// Whether the node runs head spaces. Off, it declares no "metadata" plane and runs
  /// no head stage, so an owner whose own replica still runs (Macha through the first
  /// stage of the port) declares and marks that plane itself; a Heads noun refuses
  /// whatever it is asked, saying why. On is the library's default. On, a node whose
  /// state or cache still holds Macha's metadata, not yet moved, is refused.
  bool heads = true;
  /// The spaces whose replay readiness waits on: opened in the "open heads" stage, and
  /// the "metadata" plane marked after them, so at once with none. Context::Heads opens
  /// further spaces at any time, and those gate nothing. One that cannot open refuses the node.
  std::vector<heads::SpaceSpec> spaces;
  /// What the spaces exchange under, the names of their messages among it
  /// (heads::message::Types). An owner whose own registration of these types stands sets
  /// `heads` off, and no type is registered here; one that calls them by names of its own
  /// passes those here.
  heads::ExchangeOptions exchange;
};

/// What a node takes while running: Macha's live reload (LocalState::reconfigure),
/// its DATA backends and its cache. Everything else in NodeOptions takes a restart,
/// as Macha's replicas and intervals do. Given to Node::reconfigure().
struct DAGDA_EXPORT NodeReload {
  /// The DATA backends wanted now, in place of NodeOptions::pool's.
  std::vector<store::StorageBackendOptions> backends;
  /// The cache wanted now, in place of NodeOptions::cache; its sealing is the domain's.
  store::CacheOptions cache;
};

/// Why a node did not open. Nothing it opened is left open, and nothing on a
/// disk is changed by a refusal before the state layout is accepted. what() is
/// the reason, in words an operator reads.
class DAGDA_EXPORT NodeRefused final : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

/// A node's store, assembled: what a hosted system starts on a Dannan node to
/// have Dagda there, and the dagda::Context it hands that system.
///
/// Construction checks the Dannan contract's version, registers Dagda's
/// message types on context.routes() (so it must come before the Dannan node
/// starts), takes the storage lock on the state path and every store root, and
/// then opens, in order: the state layout (a v18 state or backend is refused
/// with a reason naming dagda-migrate, and nothing is changed), the node-local
/// key and the wrap key (a node without custody is refused; one without a
/// certificate opens and advertises no wrap key), the DATA pool and
/// its admission, the control store, the cache, the claims and the reference
/// counts, the distributed store, the head spaces, availability, repair and the
/// storage server. Each readiness plane is reported ready as its part opens; a pool
/// that holds nothing it should (every backend offline) is ready but degraded
/// (dagda.storage.degraded). The node then publishes its figures to Dannan's Status surface,
/// at once and every status_interval. stop() closes it in the reverse order,
/// admission first so a waiting request gives up, and releases the locks
/// last.
///
/// Maintenance is the node's (MaintenanceOptions): the collector and repair
/// run on its maintenance thread, and no hosted system runs its own. The
/// collector reads the union of the node's own reachability provider, over the
/// register spaces opened here (Context::registers()), and the owner's provider
/// for the domain when one is registered; the inventory repair and the survey
/// work from is built from that union. With no owner, the DATA sweep removes
/// only objects claimed on this node and fully released, and no CONTROL is
/// swept. With neither an owner nor a register space open the collector does
/// nothing and says so in Status (dagda.gc.state); repair still runs on
/// whatever inventory was last published. stop() stops the thread first.
///
/// Construction and stop() wait on the devices and must not run on one of the
/// io context's threads; everything else is thread-safe unless it says so. The
/// Dannan context outlives the node.
class DAGDA_EXPORT Node {
 public:
  /// The storage server's front, NodeOptions::front.
  using Front = decltype(NodeOptions::front);

  /// Opens the node at once. Throws NodeRefused, with a reason, for a Dannan contract of another
  /// version, a Dannan node already started, a held lock, a refused layout, a
  /// node without custody, or a part that cannot open. Declares its own
  /// readiness planes (data_storage, control_storage, cache, retention, and
  /// metadata unless NodeOptions::heads is off). A refusal is also logged and
  /// marked failed on readiness, and the node is stopped before it is thrown.
  ///
  /// `crypto` is the ports the node's key wrap uses (domain::WrapSuite), chosen by the owner's
  /// root, the same adapters it gives Dannan; each outlives the node. `key` is the domain's
  /// storage key, shared with the parts that seal under it; the root makes it from the cluster
  /// key file loaded as version 1 (domain::storage_key_label_v1). Required: null, the node is
  /// refused.
  Node(dannan::Context& context, const domain::WrapSuite& crypto, std::shared_ptr<const domain::StorageKey> key, NodeOptions options);

  /// In two parts, for an owner whose node must answer peers and Status while the
  /// store recovers, as Macha's does (service.cpp:582-586): this constructor checks
  /// the contract, declares the planes and registers the message types, which must
  /// come before the Dannan node starts, and opens nothing, so it waits on no device.
  /// open_store() is everything else, after the Dannan node starts, on a thread of
  /// the owner's: a request meanwhile finds no handler, as a peer's would on a node
  /// still recovering. Each throws NodeRefused as the constructor above does; once
  /// refused, the node is stopped. open_store() twice throws std::logic_error.
  struct OpenLater {};
  /// Prepares the node and opens nothing, as OpenLater says.
  Node(dannan::Context& context, const domain::WrapSuite& crypto, std::shared_ptr<const domain::StorageKey> key, NodeOptions options, OpenLater);
  /// Opens the store, as OpenLater says. Waits on the devices; not on an io thread.
  /// A stop() from another thread meanwhile ends it refused at its next startup stage.
  void open_store();
  /// Stops the node, as stop().
  ~Node();
  /// Not copyable.
  Node(const Node&) = delete;
  /// Not copyable.
  Node& operator=(const Node&) = delete;

  /// Closes the node; idempotent. Waits on the devices and on requests in
  /// flight, and on an open_store() running on another thread, which then ends
  /// refused at its next startup stage. Not on an io thread.
  void stop();
  /// Whether the store is open: from the end of the open until stop().
  bool running() const noexcept { return _server != nullptr; }

  /// The API a hosted system holds, made with the node and valid for as long as it lives.
  /// Before the store opens and from the start of stop(), every call that reaches the
  /// store is refused through its own outcome, "the node is stopping", and never crashes;
  /// a call already inside the store when stop() begins finishes first.
  Context& context() noexcept { return *_api; }
  /// The Dannan node's context the node was made on.
  dannan::Context& dannan() noexcept { return _context; }
  /// The options the node runs with, as reconfigure() last updated them.
  const NodeOptions& options() const noexcept { return _options; }

  /// The parts, for an owner's maintenance and for tests. Valid while
  /// running(). The DATA pool.
  store::StoragePool& data() noexcept { return *_data; }
  /// The control store.
  store::LocalStore& control() noexcept { return *_control; }
  /// The persistent block cache.
  store::PersistentBlockCache& cache() noexcept { return *_cache; }
  /// The claims (the retention store).
  ledger::RetentionStore& claims() noexcept { return *_claims; }
  /// The retention ledger, over the claims and both stores.
  ledger::RetentionLedger& ledger() noexcept { return *_ledger; }
  /// What this node's running operations hold, which its sweeps keep.
  ledger::Holds& holds() noexcept { return *_holds; }
  /// The same, for a host's hold, whose end may come after this node's.
  std::shared_ptr<ledger::Holds> shared_holds() noexcept { return _holds; }
  /// The reference counts.
  ledger::ReferenceCounts& references() noexcept { return *_references; }
  /// The distributed store.
  store::DistributedStore& store() noexcept { return *_store; }
  /// The availability survey.
  store::AvailabilityService& availability() noexcept { return *_availability; }
  /// The CONTROL objects' survey: what each member lacks of them.
  store::AvailabilityService& control_availability() noexcept { return *_control_availability; }
  /// Repair.
  store::Repair& repair() noexcept { return *_repair; }
  /// The storage server.
  store::StorageServer& server() noexcept { return *_server; }
  /// The DATA credit arbiter. Null when the node admits everything.
  store::DataResourceArbiter* credit() noexcept { return _credit.get(); }
  /// The device I/O reserve. Null with no device reserve.
  store::IoReserve* io() noexcept { return _io.get(); }
  /// When work of each class was last present, in Macha's meaning: the object work the
  /// store notes and what the owner notes through Context::activity() (an API request is
  /// a viewer present), never Dannan's inbound traffic. Valid while running().
  dannan::status::ActivityClocks& activity() noexcept { return *_activity; }
  /// The node's wrap key, derived from its custody through the root's KEM. Valid while running().
  const domain::WrapKey& wrap_key() const noexcept { return *_wrap; }
  /// Peers' wrap keys, fetched from each node and checked against its advert. Valid while running().
  domain::WrapKeys& wrap_keys() noexcept { return *_wrap_keys; }
  /// Founds the agreement spaces a hosted system keeps in agree::DurableStore, over this node's
  /// Agreement. The host serves each space here too, with the store it gave the Agreement; a node
  /// that serves none answers for itself all the same. Valid while running().
  agree::SpaceFounding& space_founding() noexcept { return *_space_founding; }
  /// The lease keeper, over Dannan's roster. Valid while running().
  lease::LeaseKeeper& lease_keeper() noexcept { return *_keeper; }
  /// Where leases are recorded. In the node's head spaces, so every node holding a scope
  /// sees one record per lease; in this node's memory alone with NodeOptions::heads off.
  lease::LeaseRecords& lease_records() noexcept {
    if (_head_lease_records) return *_head_lease_records;
    return _lease_records;
  }
  /// The node's head spaces. Null with NodeOptions::heads off. Valid while running().
  heads::Spaces* spaces() noexcept { return _spaces.get(); }
  /// The register spaces opened through context().registers(), each with its map: what the
  /// node's own reachability provider reads. For tests. Thread-safe.
  heads::RegisterSpaces& register_spaces() noexcept { return _register_spaces; }

  /// The owner's reachability provider for a domain (requirement C3): what
  /// its state refers to, from which the inventory is built. One per domain
  /// until several are unioned (step 6, with the catalogue); registering
  /// again replaces it. Throws std::invalid_argument for a domain this node
  /// does not hold. The provider outlives the node or is unregistered first.
  /// Both wait for a maintenance pass in progress, so once unregister returns
  /// the node no longer reads the provider.
  static constexpr dannan::sched::Waits register_waits = ledger::Collector::pass_waits | store::Repair::pass_waits;
  /// Registers `provider` for `domain`, as register_waits says; the collector is
  /// made again over it at the next pass.
  void register_reachability(const domain::DomainId& domain, contract::ReachabilityProvider& provider);
  /// Unregisters the provider for `domain`, if any, as register_waits says.
  void unregister_reachability(const domain::DomainId& domain);
  /// Builds the inventory from the provider of the node's domain at its
  /// current generation and publishes it to the ledger, as the collector
  /// does at the start of its pass: what the survey and repair take as
  /// referenced. False when no provider is registered. Throws what the
  /// provider throws. Serialised with the maintenance passes.
  static constexpr dannan::sched::Waits publish_inventory_waits = contract::ReachabilityProvider::answer_waits | dannan::sched::Waits::locks;
  /// Publishes the inventory now, as publish_inventory_waits says; true once published.
  bool publish_inventory();

  /// For an owner whose own pass drives the steps, as Macha's does until stage 8c
  /// (MaintenanceOptions::automatic off, one thread: the steps are single owner, and
  /// repair() is the other half). The node's collector over the provider registered
  /// for its domain, null with none or with the node not running; registering or
  /// unregistering a provider ends the one handed out. It works from the node's
  /// sightings, its budgets, the domain's wait, the pass's clocks and the trace.
  /// dagda.gc.* count the node's own passes, not an owner's steps. Throws
  /// std::logic_error while MaintenanceOptions::automatic is on, the node's thread
  /// owning the collector. Waits for a maintenance pass in progress.
  static constexpr dannan::sched::ThreadSafety collector_safety = dannan::sched::ThreadSafety::single_owner;
  /// The collector, as collector_safety says.
  ledger::Collector* collector();
  /// The node's own sightings, Macha's files (requirement L22). Valid while running().
  /// Each waits for a maintenance pass in progress. The DATA pool's.
  ledger::UnreferencedSince& data_sightings();
  /// The control store's sightings, as data_sightings().
  ledger::UnreferencedSince& control_sightings();

  /// Whether the state directory is this node's own or a copy put back, and the restores found and
  /// not cleared, with heads or without; each space says so of its own directory too
  /// (heads::Replica::own_files). Valid while running().
  heads::OwnFiles& own_files() { return *_own_files; }

  /// The operator's check for heads that name what nobody holds, over the spaces open here and the state of an
  /// owner registered for the node's domain: every head of each, its tree walked and each object it names asked
  /// of the members. Run it on every node, or on a set of nodes that has every space open. It only reads: it
  /// claims, fetches, repairs and frees nothing, changes no head, and opens no store of its own beside the ones
  /// the node has open. It is background work and gives way as a survey does. `stop`, once requested, ends it
  /// with what it found so far, `finished` false. Throws std::invalid_argument for a call time not above zero,
  /// and std::logic_error while the node is not running. Thread-safe.
  static constexpr dannan::sched::Waits check_heads_waits = contract::ReachabilityProvider::answer_waits | dannan::sched::Waits::locks;
  /// Runs the check on the caller's thread, as check_heads_waits says.
  heads::HeadCheckReport check_heads(const heads::HeadCheckOptions& options = {}, std::stop_token stop = {});

  /// One GC pass, due whatever the schedule and the node's activity says, and
  /// one repair pass, on the caller's thread: what the maintenance thread
  /// runs, for a test that drives the passes itself (with automatic off) or
  /// an owner that wants a pass now. Serialised with the thread's passes.
  /// Throws nothing: a provider's error is the report's gc_skipped.
  static constexpr dannan::sched::Waits run_maintenance_waits = register_waits | dannan::sched::Waits::locks;
  /// Runs a pass now, as run_maintenance_waits says: metadata repair on each space,
  /// then GC, repair and the local stages. A space whose repair holds the pass (no head
  /// to stand on) ends it after metadata repair, saying why in gc_skipped; dirty metadata
  /// holds GC's marking. A space nobody could found does neither beside a founded one: Status
  /// names it (heads.unfounded). A failed repair pass is logged and its report left empty.
  /// The local stages are due as well, with full credit and a whole verify pass,
  /// though the scrub still only when its campaign is and the verify not during
  /// its day's rest. An empty report when the node is not running.
  MaintenanceReport run_maintenance_once();
  /// One pass of the local stages as the thread runs them: credit earned since
  /// the last, and held by activity. Serialised with the thread's passes. A failed
  /// stage is logged and ends the pass's stages; `stop`, once requested, throws
  /// contract::MaintenanceStopping out of the stage it reaches, and nothing here
  /// catches that.
  static constexpr dannan::sched::Waits local_stage_waits =
      dannan::sched::Waits::state_device | dannan::sched::Waits::data_device | dannan::sched::Waits::locks;
  /// Runs the local stages once, as local_stage_waits says; nothing ran when the node
  /// is not running.
  LocalStages run_local_stages(std::stop_token stop = {});

  /// The same stages one at a time, so an owner's pass can put its own between them
  /// in its own order, as Macha's puts head repair and history truncation between
  /// the claims' compaction and pack compaction (maintenance.cpp:1098-1225):
  /// begin_local_stages() earns the credit, then local_rebalance(),
  /// retention_compact(), compact_packs(), local_scrub() and ledger_verify(), each
  /// behind its gate as run_local_stages() has it. Each serialises with the thread's
  /// passes for its own length only, so what falls between them may take the node's
  /// locks. Unlike run_local_stages(), each throws what its stage throws. Rebalance's
  /// rest ends on Macha's four events (maintenance_events()); the composite's, on any
  /// event of the node's. A stage looks at the turn's stop as it starts and as it ends,
  /// and throws contract::MaintenanceStopping having counted what it did. Within a
  /// stage it falls where Macha's can, pack compaction's wait for the accounting walk
  /// and its step from one backend to the next, and also between the objects of
  /// rebalance and the scrub, which Macha's does not look at. A pack being rewritten and
  /// the claims' compaction run to their end, as Macha's do, so what a stop interrupts
  /// is whole, and the next run does the rest. With the node not running, the turn is
  /// a default one and each stage does nothing.
  LocalTurn begin_local_stages(const LocalTurnOptions& options = {});
  /// Macha's four events' counts now. Thread-safe; waits on nothing.
  MaintenanceEvents maintenance_events() const noexcept;
  /// When the local stages next have work, on the pass's clock, for an owner's pass that
  /// parks until then as Macha's did (maintenance.cpp:1306-1321 and :1366 at main):
  /// rebalance's credit reaching an extent at the last turn's rate, unless it rests until
  /// an event; while a scrub campaign is due, the scrub's credit reaching an extent at its
  /// share; otherwise the next campaign's date; and, the last turn held, when the share will
  /// have paid for one. None: only an event gives them work, or the node is not running. Read after a turn's stages. Serialised with the thread's passes;
  /// waits on nothing else.
  std::optional<dannan::contract::TimePoint> local_due();
  /// Rebalance onto the preferred backend, spending the turn's credit; not run in a held turn,
  /// short of an extent's credit, or resting until an event since it last found nothing.
  void local_rebalance(LocalTurn& turn);
  /// The claims' compaction, past 4096 records; not run in a held turn.
  void retention_compact(LocalTurn& turn);
  /// DATA pack compaction, one victim per backend; not run in a held turn.
  void compact_packs(LocalTurn& turn);
  /// The scrub, spending its credit; not run in a held turn, outside a campaign or short of an
  /// extent's credit. A campaign completed schedules the next scrub_interval on.
  void local_scrub(LocalTurn& turn);
  /// The held ledgers' verify, paced by ledger_verify_credit(); a complete pass rests a day.
  void ledger_verify(LocalTurn& turn);
  /// The heads' stages, as run_local_stages() has them, for an owner running them in its own
  /// pass. A failure is logged, as Macha's are; only a stop comes through. Head repair
  /// re-anchors from a peer each accepted head this replica cannot replay; busy or not.
  void head_repair(LocalTurn& turn);
  /// History truncation on each space, and the node-local spaces' upkeep; not run in a held turn.
  void history_truncate(LocalTurn& turn);
  /// One turn of metadata repair on each space, first in Macha's pass. Empty with
  /// NodeOptions::heads off. Serialised with the convergence thread's rounds.
  std::vector<heads::RepairTurn> metadata_repair(std::stop_token stop = {});

  /// Takes `reload` now: a new backend is locked and opened, a removed one goes
  /// offline and its lock with it, a changed limit reopens one, and the cache
  /// follows at once. Throws NodeRefused, with nothing changed, for a v18 backend,
  /// a backend named twice, a root another process holds, or the node not running.
  /// A cache root another process holds turns the cache off instead. Serialised with
  /// other reloads and with stop(), and runs beside the maintenance passes; not with a
  /// reader of options(), which it updates. Waits on the devices.
  static constexpr dannan::sched::Waits reconfigure_waits = run_maintenance_waits;
  /// Reloads, as reconfigure_waits says.
  void reconfigure(const NodeReload& reload);

  /// Publishes the node's figures to context.status() now (the names are
  /// listed in node.cpp, every one under "dagda."). Waits on the stores'
  /// locks only. Does nothing when the node is not running.
  void publish_status();

 private:
  struct StatusTimer;
  // The GC figures Status shows (dagda.gc.*).
  struct GcFigures {
    uint64_t passes = 0;
    uint64_t skipped = 0;
    uint64_t failures = 0;
    uint64_t inventories = 0;
    uint64_t released_data = 0;
    uint64_t released_control = 0;
    uint64_t removed_control = 0;
    uint64_t examined = 0;
    uint64_t reclaimed_bytes = 0;
    uint64_t pruned = 0;
    std::string state = "not yet run";
    std::string data_gate = "none";
    std::string merges_past_bound;
    std::string values_unsaid;
  };

  // The local stages' figures Status shows (dagda.maintenance.*).
  struct LocalFigures {
    uint64_t rebalance_objects = 0;
    uint64_t rebalance_bytes = 0;
    uint64_t retention_compactions = 0;
    uint64_t packs_compacted = 0;
    uint64_t scrub_objects = 0;
    uint64_t scrub_bytes = 0;
    uint64_t scrub_campaigns = 0;
    uint64_t scrub_due_unix_ms = 0;
    uint64_t verify_directories = 0;
    uint64_t verify_recorded = 0;
    uint64_t verify_lost = 0;
    uint64_t verify_passes = 0;
    uint64_t heads_repaired = 0;
    uint64_t history_truncations = 0;
    // Background work's share now, and the time it has taken beside user access.
    uint64_t share_per_mille = 0;
    uint64_t beside_users_us = 0;
  };

  void refusing(const std::function<void()>& part);
  // A plane's failure, logged in Macha's words and marked on readiness, from the
  // failing plane's own thread as it fails. Thread-safe.
  void tell_failure(bool data, const std::string& why);
  void prepare();
  void open();
  void step(std::string_view what);
  void ready(const std::string& plane);
  // The store's health as Dannan's readiness checks: "dagda.data" (no DATA backend online:
  // not_ready; one offline or the pool full: degraded) and "dagda.durability" (a barrier
  // failed in this process: degraded). Pushed when the pool says something changed and once
  // the pool is open, never polled. Waits on the pool's locks.
  void report_data_health();
  // "dagda.control": degraded while the CONTROL store's last put was refused for room.
  // Pushed when the store says so and once it is open, never polled.
  void report_control_health();
  // NodeOptions::startup_stage, when given.
  void startup_stage(std::string_view stage);
  void arm_status();
  void maintenance_loop(std::stop_token stop);
  // Joins both threads. The exchanges', the store's and the survey's begin_stop() come first.
  void stop_maintenance();
  // Head convergence, on a thread of its own: every space's repair_turn as it falls due, so a wait
  // of the collector's, the survey's or repair's on a peer never holds a space's convergence.
  void convergence_loop(std::stop_token stop);
  // What the rest of a maintenance pass needs to know of convergence's last round.
  struct ConvergenceState {
    // A space has no head to stand on: nothing that depends on the heads proceeds.
    bool hold_pass = true;
    // Demand stands in a space, or came since the round began.
    bool dirty = true;
    // The spaces nobody has founded, each as <name>:<why> (Exchange::unfounded()). Beside a founded one
    // they count in neither of the above.
    std::vector<std::string> unfounded{};
  };
  ConvergenceState convergence_state() const DANNAN_EXCLUDES(_converged_mutex);
  // The metadata and membership events so far: each is a round's demand.
  uint64_t convergence_events() const;
  // What this node answers from when asked whether it keeps a CONTROL object, its own collector included.
  store::UnkeptReplica unkept_replica() const;
  // How far a space's heads here have come, for the server's claims made again. Throws while the
  // spaces are not open, or when a head cannot be read.
  std::optional<contract::SpaceHeads> space_heads(const contract::SpaceId& space) const;
  // One GC pass on the provider registered now. `forced`: due whatever the node's
  // activity and quiet window; `metadata_dirty` holds garbage marking either way
  // (Macha's !metadata_dirty). Whether the collector is settled: its sweep complete
  // with nothing deferred, or nothing to run.
  bool gc_pass_locked(bool forced, MaintenanceReport& report, std::stop_token stop = {}, bool metadata_dirty = false) DANNAN_REQUIRES(_maintenance_mutex);
  // The registered owner's state for the check; nothing with no owner.
  std::optional<heads::HeadChecker::Owner> owners_state(const std::function<void()>& pause);
  contract::ReachabilityProvider* registered_provider() const;
  // Whether the collector has anything to ask: an owner's provider, or a register space open.
  // With neither, the claims here decide (Collector::claims_pass).
  bool reachability_present_locked() const DANNAN_REQUIRES(_maintenance_mutex);
  // The collector over the union, made when there is none. With no owner, the DATA sweep
  // removes only what was claimed here and is fully released.
  void ensure_collector_locked() DANNAN_REQUIRES(_maintenance_mutex);
  bool higher_class_active() const;
  // What rebalance and the scrub end on: the end of a turn taken beside a user, else a user's
  // arrival. `stages`: the local stages still to share the turn, this one among them.
  std::function<bool()> local_yield(const LocalTurn& turn, unsigned stages) const DANNAN_REQUIRES(_maintenance_mutex);
  // Earns background work's time to `now`, against `present` here or a user at a peer that
  // paces repair.
  void earn_background(dannan::contract::TimePoint now, bool present) DANNAN_REQUIRES(_maintenance_mutex);
  // How long until a stale inventory may be rebuilt, by its turn on the budget (zero: now), and the charge for a
  // build. Inside a collector's pass, which pays for its whole turn, zero and nothing. Called by
  // the collector alone, on the thread that runs its pass or its steps.
  std::chrono::nanoseconds inventory_wait();
  void inventory_built(contract::TimeBudget::Duration used);
  // When a turn begun now beside a user ends, with `stages` still to share the budget.
  dannan::contract::TimePoint turn_ends(unsigned stages) const DANNAN_REQUIRES(_maintenance_mutex);
  // Gives repair the space figures its share is worked out from, before its pass.
  void note_backlog_locked() DANNAN_REQUIRES(_maintenance_mutex);
  // The clocks a pass runs on (MaintenanceOptions::time and wall).
  const dannan::contract::TimeSource& pass_time() const;
  const dannan::contract::WallClock& pass_wall() const;
  // The local stages, in Macha's order. `forced` as run_maintenance_once says.
  // Throws only the stop: a failed stage is logged and the next pass tries again.
  LocalStages local_stages_locked(bool forced, std::stop_token stop) DANNAN_REQUIRES(_maintenance_mutex);
  LocalTurn begin_local_locked(bool forced, const LocalTurnOptions& options, uint64_t events) DANNAN_REQUIRES(_maintenance_mutex);
  void local_rebalance_locked(LocalTurn& turn) DANNAN_REQUIRES(_maintenance_mutex);
  void retention_compact_locked(LocalTurn& turn) DANNAN_REQUIRES(_maintenance_mutex);
  void compact_packs_locked(LocalTurn& turn) DANNAN_REQUIRES(_maintenance_mutex);
  void local_scrub_locked(LocalTurn& turn) DANNAN_REQUIRES(_maintenance_mutex);
  void ledger_verify_locked(LocalTurn& turn) DANNAN_REQUIRES(_maintenance_mutex);
  void head_repair_locked(LocalTurn& turn) DANNAN_REQUIRES(_maintenance_mutex);
  void history_truncate_locked(LocalTurn& turn) DANNAN_REQUIRES(_maintenance_mutex);
  // One round: a turn of every space, then what it left published for convergence_state().
  std::vector<heads::RepairTurn> convergence_round_locked(std::stop_token stop, bool forced) DANNAN_REQUIRES(_convergence_mutex)
      DANNAN_EXCLUDES(_converged_mutex);
  void enter_stage(std::string_view stage) const;
  // Wakes both threads: a head set moved, or a space opened.
  void wake_maintenance();
  // Wakes the maintenance thread alone.
  void kick_maintenance();
  void note_local(const std::function<void(LocalFigures&)>& change);
  void persist_scrub_due() DANNAN_REQUIRES(_maintenance_mutex);

  dannan::Context& _context;
  const domain::WrapSuite _crypto;
  // The DATA pool is opening: a refusal now is Macha's data storage recovery failing.
  bool _opening_data = false;
  // A plane has told its failure as it failed: the refusal does not tell it again.
  std::atomic<bool> _failure_told{false};
  // Held for the whole of open_store(), whose thread is `_opener` meanwhile: a stop from
  // another thread takes it, so waits for the open; a stop begun ends the open refused
  // at its next startup stage. Taken with no other lock held.
  std::mutex _open_mutex;
  std::atomic<std::thread::id> _opener{};
  std::atomic<bool> _stop_requested{false};
  // Whether the Context may reach the parts: true from the end of a successful open until
  // stop(). A Context call counts itself `inside`, then reads `alive`, and touches the parts
  // only if it is set (an asynchronous call while it submits, a blocking one that is not built on
  // its asynchronous form for its whole wait). stop() clears `alive`, then waits for `inside` to
  // reach zero before it tears anything down. No call ever waits to enter, so a call nested in
  // another, or one made while stop() waits, is answered at once (refused once the node stops).
  // stop() must not be called from inside a Context call: it would wait for itself.
  friend class detail::NodeAlive;
  const std::shared_ptr<detail::ContextCalls> _calls = std::make_shared<detail::ContextCalls>();
  const std::shared_ptr<const domain::StorageKey> _key;
  NodeOptions _options;
  const dannan::status::ScopedLogger _logger;
  dannan::supervise::StartupProgress _progress;
  std::vector<std::string> _opened;

  // Takes `root`'s StorageLock once and keeps it until stop; throws if another holds
  // it. Never called for a path that is not a directory: the lock would make it.
  void hold_root(const std::filesystem::path& root) DANNAN_EXCLUDES(_root_locks_mutex);

  std::vector<std::unique_ptr<store::StorageLock>> _locks;
  // The roots a reload can change, by path: the cache's, and each backend's once its
  // directory is there (the pool takes one through hold_root as a disk comes
  // online). Released with the rest at stop. A leaf lock: the pool calls hold_root
  // under a reload's _maintenance_mutex.
  mutable dannan::contract::Mutex _root_locks_mutex;
  std::map<std::filesystem::path, std::unique_ptr<store::StorageLock>> _reloadable_locks DANNAN_GUARDED_BY(_root_locks_mutex);
  // The roots configured now: hold_root takes no other.
  std::set<std::filesystem::path> _wanted_roots DANNAN_GUARDED_BY(_root_locks_mutex);
  std::shared_ptr<const domain::StorageKey> _node_local;
  std::optional<domain::WrapKey> _wrap;
  // Serves the wrap key and fetches peers'; gone before the key it serves.
  std::unique_ptr<domain::WrapKeys> _wrap_keys;
  // Whether the state directory itself is a copy put back, with heads or without them.
  std::unique_ptr<heads::OwnFiles> _own_files;
  std::unique_ptr<store::StoragePool> _data;
  // Over the pool's claim stripes: gone before it, and after everything that holds.
  // Shared with the hosts' holds, which may end after this node; only an add uses the stripes.
  std::shared_ptr<ledger::Holds> _holds;
  std::unique_ptr<store::DataResourceArbiter> _credit;
  std::unique_ptr<store::IoReserve> _io;
  std::unique_ptr<dannan::status::ActivityClocks> _activity;
  std::unique_ptr<store::LocalStore> _control;
  std::unique_ptr<store::PersistentBlockCache> _cache;
  std::unique_ptr<ledger::RetentionStore> _claims;
  std::unique_ptr<ledger::RetentionLedger> _ledger;
  std::unique_ptr<ledger::ReferenceCounts> _references;
  // Before the store, which drains it: it outlives the store.
  std::unique_ptr<ledger::OwedCopies> _owed;
  // The members that may lack claims made here; as _owed, it outlives the store.
  std::unique_ptr<ledger::ClaimDebts> _claim_debts;
  // What deletes here named, for the store, the server and the collector; it outlives them.
  std::unique_ptr<ledger::DeleteRecords> _deletes;
  // Counts the copies kept because their claim's space cannot be told; it outlives the collector.
  std::unique_ptr<ledger::UnplacedClaims> _unplaced;
  // Whether the inventory an instant delete reads is still the owner's state (store/remove.h).
  // With an owner registered it asks the union, which only a pass's lock may: a pass running
  // refuses the delete rather than wait on it. With none, the register spaces are asked
  // directly, which waits on no pass; with none of them open the claims decide. Outlives the store and the server, which ask it.
  class Currency final : public store::InventoryCurrency {
   public:
    explicit Currency(Node& node) : _node(node) {}
    std::optional<std::string> behind(const contract::InventoryHorizon& inventory) const override;
    bool owned() const override;
    bool by_claims() const override;

   private:
    Node& _node;
  };
  Currency _currency{*this};
  // While the spaces the currency reads are open: from the maintenance's open until the stop
  // begins to close them. Taken with no other lock held; the spaces' locks nest inside it.
  mutable dannan::contract::Mutex _currency_mutex;
  bool _currency_open DANNAN_GUARDED_BY(_currency_mutex) = false;
  std::unique_ptr<store::DistributedStore> _store;
  std::unique_ptr<heads::Spaces> _spaces;
  std::unique_ptr<store::AvailabilityService> _availability;
  std::unique_ptr<store::AvailabilityService> _control_availability;
  // Asks the members before a CONTROL object goes sooner than the grace. Outlives the collector.
  std::unique_ptr<store::UnkeptSurvey> _unkept_survey;
  // The operator's check. A run holds the mutex throughout, so the stop, which ends the run first, takes nothing
  // from under it. Taken with no other lock held; _maintenance_mutex nests inside it.
  dannan::contract::IoMutex _head_check_mutex;
  std::unique_ptr<heads::HeadChecker> _head_checker;
  // The maintenance thread's time beside user access, which the collector, repair and the local
  // stages share, and whose turn it is. Before repair, which is paid from it. Like repair, theirs
  // alone who hold _maintenance_mutex.
  contract::TimeBudget _background;
  contract::TurnOrder _turns;
  // A collector's pass of the node's own is running.
  bool _collector_pass = false;
  // What the heads name of CONTROL beside the inventory. Repair's alone, and outlives it.
  std::unique_ptr<heads::HeadsControl> _heads_control;
  std::unique_ptr<store::Repair> _repair;
  std::unique_ptr<store::StorageServer> _server;

  std::unique_ptr<agree::SpaceFounding> _space_founding;
  // The spaces whose state the status shows, and how many disks. Taken with no other lock held, and none is taken inside it
  // but the founding's and the surface's own.
  dannan::contract::Mutex _shown_mutex;
  std::set<std::string> _agree_shown DANNAN_GUARDED_BY(_shown_mutex);
  size_t _disks_shown DANNAN_GUARDED_BY(_shown_mutex) = 0;

  std::unique_ptr<lease::RosterMembership> _membership;
  std::unique_ptr<lease::LeaseKeeper> _keeper;
  lease::LocalLeaseRecords _lease_records;
  // Null with NodeOptions::heads off; gone before the spaces stop.
  std::unique_ptr<lease::HeadLeaseRecords> _head_lease_records;
  // The register spaces opened through the API, each with its map: what a register call
  // reads its space through and what the collector asks of them. Outlives _api.
  heads::RegisterSpaces _register_spaces;
  // Made in the constructor and never reset: a host's reference stays good across stop().
  std::unique_ptr<Context> _api;

  // The status timer's hold on the node: cleared, under its lock, at stop.
  std::shared_ptr<StatusTimer> _status;
  // The stores' health signals' hold on the node: a report posted as it stops finds
  // nothing, and one posted while a store is still being opened leaves that store alone
  // (each flag is set once the store is assigned, so the report reads it whole).
  struct HealthHold {
    dannan::contract::Mutex mutex;
    Node* node DANNAN_GUARDED_BY(mutex) = nullptr;
    bool data DANNAN_GUARDED_BY(mutex) = false;
    bool control DANNAN_GUARDED_BY(mutex) = false;
  };
  std::shared_ptr<HealthHold> _health = std::make_shared<HealthHold>();

  // Lock order: _maintenance_mutex, then _convergence_mutex, then _providers_mutex, then
  // _gc_figures_mutex. A pass holds _maintenance_mutex across the devices
  // and the provider. The convergence thread takes _convergence_mutex alone, and nothing that
  // holds it takes _maintenance_mutex. _converged_mutex is a leaf.
  mutable dannan::contract::Mutex _providers_mutex;
  std::map<domain::DomainId, contract::ReachabilityProvider*> _providers DANNAN_GUARDED_BY(_providers_mutex);

  dannan::status::NodeEvents::Kind _storage_event = 0;
  dannan::status::NodeEvents::Kind _metadata_event = 0;
  dannan::status::NodeEvents::Kind _claims_event = 0;

  // Reloads, one at a time, beside any maintenance pass (Macha's reload touched only
  // the pool's locks). The cache's configured size, which Status reads, and the count of
  // DATA backends, which the pool's health report reads on the io, are the options a
  // reload changes that anything reads after the open: each kept here, never _options.
  dannan::contract::IoMutex _reload_mutex;
  std::atomic<uint64_t> _cache_max_blocks{0};
  std::atomic<size_t> _data_backends{0};

  dannan::contract::IoMutex _maintenance_mutex;
  std::unique_ptr<ledger::UnreferencedSince> _data_sightings DANNAN_GUARDED_BY(_maintenance_mutex);
  std::unique_ptr<ledger::UnreferencedSince> _control_sightings DANNAN_GUARDED_BY(_maintenance_mutex);
  // The node's own reachability provider, what the register spaces refer to, and the union the
  // collector always runs on: it and an owner's, when one is registered (the maintainer's
  // ruling: Dagda always runs the collector). Made at open, gone before the spaces stop.
  std::unique_ptr<heads::RegisterReachability> _register_reachability DANNAN_GUARDED_BY(_maintenance_mutex);
  std::unique_ptr<ledger::UnionReachability> _reachability DANNAN_GUARDED_BY(_maintenance_mutex);
  // The collector over the union, remade when the owner's provider changes.
  std::unique_ptr<ledger::Collector> _collector DANNAN_GUARDED_BY(_maintenance_mutex);
  // The loop's destructive gates (maintenance_gates.h), made at open with the repair's
  // foreground quiet.
  std::unique_ptr<MaintenanceGates> _gates DANNAN_GUARDED_BY(_maintenance_mutex);

  mutable dannan::contract::Mutex _gc_figures_mutex;
  GcFigures _gc_figures DANNAN_GUARDED_BY(_gc_figures_mutex);
  LocalFigures _local_figures DANNAN_GUARDED_BY(_gc_figures_mutex);

  // The collector's last sweep did not get all the way round.
  bool _sweep_unfinished DANNAN_GUARDED_BY(_maintenance_mutex) = false;
  // The last local turn was held.
  bool _local_held DANNAN_GUARDED_BY(_maintenance_mutex) = false;

  // The local stages' pacing.
  std::optional<dannan::sched::CpuPacer> _local_cpu DANNAN_GUARDED_BY(_maintenance_mutex);
  std::optional<dannan::contract::TimePoint> _local_at DANNAN_GUARDED_BY(_maintenance_mutex);
  double _local_credit DANNAN_GUARDED_BY(_maintenance_mutex) = 0.0;
  // The rate the last turn earned at, bytes a second, for local_due().
  double _local_rate DANNAN_GUARDED_BY(_maintenance_mutex) = 0.0;
  double _scrub_credit DANNAN_GUARDED_BY(_maintenance_mutex) = 0.0;
  uint64_t _scrub_due_unix_ms DANNAN_GUARDED_BY(_maintenance_mutex) = 0;
  // Rebalance found nothing to do at this event count, and waits for another.
  std::optional<uint64_t> _local_quiescent_events DANNAN_GUARDED_BY(_maintenance_mutex);
  double _verify_credit DANNAN_GUARDED_BY(_maintenance_mutex) = 0.0;
  std::optional<dannan::contract::TimePoint> _verify_at DANNAN_GUARDED_BY(_maintenance_mutex);
  dannan::contract::TimePoint _verify_due DANNAN_GUARDED_BY(_maintenance_mutex){};

  // repair_turn()'s one owner is whoever holds this: the convergence thread, or a forced pass.
  // Held across its calls to peers, each bounded.
  dannan::contract::IoMutex _convergence_mutex;
  mutable dannan::contract::Mutex _converged_mutex;
  // The last round's, and the events it had seen as it began.
  ConvergenceState _converged DANNAN_GUARDED_BY(_converged_mutex);
  uint64_t _converged_events DANNAN_GUARDED_BY(_converged_mutex) = 0;
  // As _maintenance_kicked and its wait, for the convergence thread.
  std::atomic_bool _convergence_kicked{false};
  std::mutex _convergence_wait;
  std::condition_variable_any _convergence_wake;

  // A metadata event since the thread last looked: it wakes for those, and polls the rest.
  std::atomic_bool _maintenance_kicked{false};
  // Guards nothing; the maintenance thread waits on it.
  std::mutex _maintenance_wait;
  std::condition_variable_any _maintenance_wake;
  std::jthread _maintenance;
  std::jthread _convergence;
};

}  // namespace dagda
