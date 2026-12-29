//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/node.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <set>
#include <stdexcept>
#include <utility>

#include "dagda/context.h"
#include "dagda/contract/stopping.h"
#include "dagda/detail/deadline.h"
#include "dagda/heads/sealed_file.h"
#include "dagda/ledger/node_horizon_builder.h"
#include "dagda/store/messages.h"
#include "dagda/store/placement.h"
#include "dagda/store/sealing.h"
#include "dagda/store/slow_stage.h"
#include "dagda/store/state_layout.h"
#include "dannan/contract/time_wait.h"
#include "dannan/identity/durable_file.h"

namespace dagda {

namespace {

using store::ledger_cache_share;
using store::LedgerShare;

constexpr const char* plane_data = "data_storage";
constexpr const char* plane_control = "control_storage";
constexpr const char* plane_cache = "cache";
constexpr const char* plane_retention = "retention";
constexpr const char* plane_metadata = "metadata";

uint64_t u64(uint64_t value) { return value; }

const char* gate_name(store::RepairGate gate) noexcept {
  switch (gate) {
    case store::RepairGate::ran:
      return "ran";
    case store::RepairGate::share:
      return "share";
    case store::RepairGate::quiescent:
      return "quiescent";
    case store::RepairGate::credit:
      return "credit";
  }
  return "unknown";
}

// Why repair has more to do, in words an operator reads.
const char* owing_name(store::RepairOwing owing) noexcept {
  switch (owing) {
    case store::RepairOwing::nothing:
      return "nothing";
    case store::RepairOwing::credit:
      return "out of credit";
    case store::RepairOwing::higher_class:
      return "gave way to user access";
    case store::RepairOwing::in_flight:
      return "transfers in flight";
    case store::RepairOwing::pass:
      return "pass not ended";
    case store::RepairOwing::restored:
      return "a claimed object was restored";
    case store::RepairOwing::landed:
      return "a transfer landed";
    case store::RepairOwing::claim_walk:
      return "claims left to walk";
    case store::RepairOwing::claim_credit:
      return "a claim walk waits for credit";
    case store::RepairOwing::refill:
      return "CONTROL objects left to fetch";
    case store::RepairOwing::refill_credit:
      return "the CONTROL refill waits for credit";
    case store::RepairOwing::push:
      return "CONTROL objects left to send";
    case store::RepairOwing::push_credit:
      return "the CONTROL push waits for credit";
  }
  return "unknown";
}

// What the count of missing CONTROL objects rests on, in words an operator reads.
const char* basis_name(store::ControlBasis basis) noexcept {
  switch (basis) {
    case store::ControlBasis::none:
      return "none";
    case store::ControlBasis::incomplete:
      return "incomplete";
    case store::ControlBasis::complete:
      return "complete";
  }
  return "unknown";
}

// The readiness planes the node reports, Macha's names: the DATA pool, the
// CONTROL store, the cache, the claims with the reference counts, and the heads
// when the node runs them.
std::vector<std::string> readiness_planes(bool heads) {
  std::vector<std::string> planes{plane_data, plane_control, plane_cache, plane_retention};
  if (heads) planes.emplace_back(plane_metadata);
  return planes;
}

void throw_if_stopped(const LocalTurn& turn) {
  if (turn.stop.stop_requested()) throw contract::MaintenanceStopping{};
}

}  // namespace

// The status timer's hold on the node, so a timer that fires as the node
// stops finds nothing, and its wait, cancelled at the stop: Dannan 0.12's
// Time::after would leave the last one polling the node's clock after the node
// had gone (TSan, 0.5.0's gate).
struct Node::StatusTimer {
  dannan::contract::Mutex mutex;
  Node* node DANNAN_GUARDED_BY(mutex) = nullptr;
  std::shared_ptr<dannan::contract::TimeWait> wait DANNAN_GUARDED_BY(mutex);

  // The next status after the node's interval: publishes, then arms again. A TimeWait never
  // runs its function inline, so it is started under the mutex.
  void arm(const std::shared_ptr<StatusTimer>& self) DANNAN_REQUIRES(mutex) {
    std::weak_ptr<StatusTimer> weak = self;
    wait = detail::start_wait(node->_context.time(), node->_options.status_interval, [weak] {
      const auto held = weak.lock();
      if (!held) return;
      dannan::contract::Lock lock(held->mutex);
      if (!held->node) return;
      held->node->publish_status();
      held->arm(held);
    });
  }
};

Node::Node(dannan::Context& context, const domain::WrapSuite& crypto, std::shared_ptr<const domain::StorageKey> key, NodeOptions options)
    : Node(context, crypto, std::move(key), std::move(options), OpenLater{}) {
  open_store();
}

namespace {

// Background work's time beside user access, banked to a few seconds' worth.
constexpr std::chrono::seconds background_burst{5};
// Intervals without asking after which a group refused its turn holds nobody back.
constexpr int turn_lapse_intervals = 10;

// The ports the node's owner must hand it: there is no default wall clock or file system.
NodeOptions required_ports(NodeOptions options) {
  if (options.wall == nullptr) throw std::invalid_argument("a node needs a wall clock (NodeOptions::wall)");
  if (options.files == nullptr) throw std::invalid_argument("a node needs a file system (NodeOptions::files)");
  if (options.store_files == nullptr) throw std::invalid_argument("a node needs its store's files (NodeOptions::store_files)");
  return options;
}

}  // namespace

Node::Node(dannan::Context& context, const domain::WrapSuite& crypto, std::shared_ptr<const domain::StorageKey> key, NodeOptions options, OpenLater)
    : _context(context),
      _crypto(crypto),
      _key(std::move(key)),
      _options(required_ports(std::move(options))),
      _logger(context.logger("dagda.node")),
      _background(background_burst),
      _turns(turn_lapse_intervals * std::max<contract::TurnOrder::Duration>(_options.maintenance.interval, std::chrono::seconds(1))) {
  // First, so a host may hold it from here: it refuses until the open ends.
  _api = std::make_unique<Context>(*this, _register_spaces);
  refusing([this] { prepare(); });
}

void Node::open_store() {
  if (_server) throw std::logic_error("the store is open already");
  // A stop from another thread waits for this open, which ends refused at its next stage.
  std::unique_lock opening(_open_mutex);
  _opener.store(std::this_thread::get_id(), std::memory_order_release);
  struct Opened {
    std::atomic<std::thread::id>& opener;
    ~Opened() { opener.store(std::thread::id{}, std::memory_order_release); }
  } opened{_opener};
  refusing([this] {
    if (_stop_requested.load(std::memory_order_acquire)) throw NodeRefused("the node was stopped before its store opened");
    open();
  });
}

void Node::tell_failure(bool data, const std::string& why) {
  // Macha's words for the part that failed (local_state.cpp:127, :183 at 98b816d), from
  // the failing plane's own thread as it fails, so a node with one plane failed and the
  // other still recovering already says failed, and why. Readiness keeps the first.
  _logger.error(std::string(data ? "node data storage recovery failed: " : "node local state recovery failed: ") + why);
  _context.readiness().fail("dagda: " + why);
  _failure_told.store(true, std::memory_order_release);
}

void Node::refusing(const std::function<void()>& part) {
  try {
    part();
  } catch (const std::exception& error) {
    const std::string why = error.what();
    // Unless a plane told it as it failed.
    if (!_failure_told.load(std::memory_order_acquire)) tell_failure(_opening_data, why);
    stop();
    if (dynamic_cast<const NodeRefused*>(&error)) throw;
    throw NodeRefused(why);
  }
}

Node::~Node() { stop(); }

void Node::step(std::string_view what) {
  // Dagda's own steps: below Macha's lines, which say what an operator reads.
  _logger.debug(std::string(what));
  if (_options.trace) _options.trace(what);
}

void Node::ready(const std::string& plane) { _context.readiness().ready(plane); }

void Node::report_control_health() {
  if (!_control) return;
  using dannan::status::Health;
  auto& readiness = _context.readiness();
  if (_control->space_refused())
    readiness.set("dagda.control", Health::degraded,
                  "the CONTROL store refused a put for room: " + std::to_string(_control->used()) + " of " + std::to_string(_control->limit()) + " bytes used");
  else
    readiness.set("dagda.control", Health::ready);
}

void Node::report_data_health() {
  if (!_data) return;
  using dannan::status::Health;
  auto& readiness = _context.readiness();
  // On the io, beside a reload: the count a reload keeps, not _options.
  const auto backends = _data_backends.load(std::memory_order_relaxed);
  std::string offline;
  for (const auto& backend : _data->backend_states())
    if (!backend.online) offline += "; " + backend.path.string() + ": " + backend.why;
  if (backends == 0) {
    // An edge node hosts no extents: nothing to report.
    readiness.clear("dagda.data");
  } else if (_data->degraded()) {
    readiness.set("dagda.data", Health::not_ready, "no DATA backend is online of " + std::to_string(backends) + offline);
  } else if (!_data->every_backend_online()) {
    readiness.set("dagda.data", Health::degraded,
                  "a DATA backend is offline: " + std::to_string(_data->online_backends()) + " of " + std::to_string(backends) + " online" + offline);
  } else if (const auto limit = _data->limit(); limit && _data->used() >= limit) {
    readiness.set("dagda.data", Health::degraded, "the DATA pool is full: " + std::to_string(_data->used()) + " of " + std::to_string(limit) + " bytes");
  } else {
    readiness.set("dagda.data", Health::ready);
  }
  if (_data->durability_failed())
    readiness.set("dagda.durability", Health::degraded, "a durability barrier failed in this process: writes it had not made durable are put again");
  else
    readiness.set("dagda.durability", Health::ready);
}

void Node::startup_stage(std::string_view stage) {
  if (_options.startup_stage) _options.startup_stage(stage);
  if (_stop_requested.load(std::memory_order_acquire)) throw NodeRefused("the node was stopped while its store opened (at " + std::string(stage) + ")");
}

void Node::prepare() {
  if (_context.version() != dannan::context_version)
    throw NodeRefused("the Dannan node serves dannan::Context version " + std::to_string(_context.version()) + " and Dagda was built against version " +
                      std::to_string(dannan::context_version));
  if (_options.state.empty()) throw NodeRefused("no state path: the node's state is a directory of its own");
  _storage_event = _context.events().kind("storage");
  _metadata_event = _context.events().kind("metadata");
  _claims_event = _context.events().kind("claims");
  // Every plane the node will report is known before the Dannan node starts,
  // so it never reports ready without them.
  try {
    for (const auto& plane : readiness_planes(_options.heads)) _context.readiness().declare(plane);
  } catch (const std::logic_error&) {
    throw NodeRefused("the Dannan node has started: a dagda::Node opens before the Dannan node starts");
  }
  if (_options.domain.role != domain::Role::member)
    throw NodeRefused("a blind node's store waits on the catalogue (step 4): domain " + domain::to_string(_options.domain.id) + " is " +
                      domain::role_name(_options.domain.role) + " here");
  if (!_key) throw NodeRefused("no key for domain " + domain::to_string(_options.domain.id) + ", of which this node is a member");

  // Before the node starts, so a hosted system cannot forget it (C5).
  step("open message-types");
  try {
    store::message::register_types(_context.routes());
    domain::message::register_wrap_types(_context.routes());
    agree::message::register_founding_types(_context.routes());
    if (_options.heads) heads::message::register_types(_context.routes(), _options.exchange.types);
  } catch (const std::invalid_argument& error) {
    throw NodeRefused(std::string("Dagda's message types are registered already, so a store runs on this Dannan node: ") + error.what());
  } catch (const std::logic_error& error) {
    throw NodeRefused(std::string("Dagda's message types are registered before the Dannan node starts: ") + error.what());
  }
  // The payload's owner by its name, so the node's memory figures give it by name.
  _context.budget().add_owner(std::string(store::object_payload_owner_name));
  // In this node's first record, so a peer that hears of it while its store opens owes it copies.
  if (_options.server.hosts_extents) _context.nodes().advertise(store::hosting_advert, {1});
  // That this build reads the keep-both form, which a peer asks before founding or reforming a space to it.
  // With heads off and no head space in the state it says that too, so a keep-both sweep does not wait for it; a
  // state that has one, or cannot be read, may hold what a sweep must wait for.
  auto forms = heads::forms_keep_both;
  try {
    if (!_options.heads && heads::space_directories(_options.state).empty()) forms |= heads::forms_no_heads;
  } catch (const std::filesystem::filesystem_error& error) {
    _logger.warn(std::string("the head spaces in the state could not be listed, so this node is taken to hold them: ") + error.what());
  }
  _context.nodes().advertise(heads::forms_advert, dannan::membership::u64_advert(forms));
}

void Node::open() {
  const auto scheme = store::SealingScheme::v19(_options.domain.id);
  // The bridges (the SHA-384 cut's design, "The store key"; TODO/ACTIVE.md, "the node-local
  // bridge"): until the cut, the store's ledgers are sealed under 0.14's HKDF-SHA256
  // node-local key. The store key is whatever the root gave, so the line claims no master.
  _logger.warn("store " + _options.state.string() + " is layout v" + std::to_string(store::layout_version) +
               ", sealed under the storage key the root gave and its ledgers under the node-local bridge key (HKDF-SHA256); "
               "the move to the v2 keys comes with a later layout");

  // The state first: its lock, then nothing else on it until its layout is
  // accepted. A v18 backend is refused here too, before anything is written.
  step("open state-layout");
  const auto lock = [&](const std::filesystem::path& root) {
    try {
      _locks.push_back(std::make_unique<store::StorageLock>(root, *_options.files));
    } catch (const std::exception& error) {
      throw NodeRefused(root.string() + " is in use (another node, or dagda-migrate, holds it): " + error.what());
    }
  };
  lock(_options.state);
  // A DATA disk refused is the DATA storage failing, in Macha's words.
  _opening_data = true;
  for (const auto& backend : _options.pool.backends)
    if (const auto why = store::backend_refusal_v18(_options.state, backend.path)) throw NodeRefused(*why);
  _opening_data = false;
  const bool begun_here = !std::filesystem::exists(_options.state / "storage-layout");
  try {
    store::open_state_layout(_options.state, scheme, *_options.files);
  } catch (const std::exception& error) {
    throw NodeRefused(error.what());
  }
  // Macha's metadata not yet moved: its spaces would start empty beside it.
  if (_options.heads) {
    std::error_code ec;
    for (const auto& macha : {heads::machas_metadata_directory(_options.state),
                              _options.cache.path.empty() ? std::filesystem::path() : heads::machas_metadata_seed(_options.cache.path)})
      if (!macha.empty() && std::filesystem::exists(macha, ec))
        throw NodeRefused(macha.string() + " is Macha's metadata, not yet moved to its head space: move it first with `dagda-migrate --heads --state " +
                          _options.state.string() + " ...`, or open the node with heads off while Macha's own replica runs");
  }
  const auto lock_reloadable = [&](const std::filesystem::path& root) {
    try {
      hold_root(root);
    } catch (const std::exception& error) {
      throw NodeRefused(root.string() + " is in use (another node, or dagda-migrate, holds it): " + error.what());
    }
  };
  {
    dannan::contract::Lock roots(_root_locks_mutex);
    _wanted_roots.clear();
    for (const auto& backend : _options.pool.backends) _wanted_roots.insert(backend.path);
    if (!_options.cache.path.empty()) _wanted_roots.insert(_options.cache.path);
  }
  _opening_data = true;
  // A backend whose directory is not there is a disk not mounted: nothing is made in
  // its place (the lock would make it), and the pool leaves it offline until it is.
  for (const auto& backend : _options.pool.backends)
    if (std::error_code ec; std::filesystem::is_directory(backend.path, ec)) lock_reloadable(backend.path);
  _opening_data = false;
  lock(store::control_store_path(_options.state, _options.control));
  // A cache that cannot be had is a cache turned off, not a node refused (Macha's
  // "persistent cache disabled: ", persistent_cache.cpp:73-84 at f0597a4).
  bool cache_disabled = false;
  if (!_options.cache.path.empty()) {
    try {
      hold_root(_options.cache.path);
    } catch (const std::exception& error) {
      _logger.warn("persistent cache disabled: " + std::string(error.what()));
      cache_disabled = true;
    }
  }

  step("open node-local-key");
  try {
    _node_local = std::make_shared<const domain::StorageKey>(domain::StorageKey::require_node_local(_context.identity()));
  } catch (const std::exception& error) {
    throw NodeRefused(error.what());
  }
  try {
    // In the ledger's directory: the state directory's own names are its host's too.
    const auto ledger = _options.state / "ledger";
    std::filesystem::create_directories(ledger);
    _own_files = std::make_unique<heads::OwnFiles>(heads::OwnFiles::Options{
        .directory = ledger,
        .key = _node_local,
        .aad = heads::replica_aad(domain::node_local_domain(_context.identity().id()), heads::SpaceId{}),
        .identity = _options.file_identity,
        .wall = _options.wall,
        .replace_file = [&files = *_options.files](const std::filesystem::path& path,
                                                   std::string_view bytes) { dannan::identity::durable_replace_file(path, bytes, files); },
        .logger = _context.logger("dagda.restored"),
        .files = _options.files,
    });
    // No author writes here: each space's directory has its own.
    (void)_own_files->settle(begun_here, [] { return std::optional<heads::NodeId>(); }, [](const heads::NodeId&) {});
  } catch (const std::exception& error) {
    throw NodeRefused("whether this state is a copy put back cannot be recorded: " + std::string(error.what()));
  }
  _wrap = domain::WrapKey::derive(_context.identity(), _crypto);
  if (!_wrap) throw NodeRefused("this node has no key custody, so no wrap key: a store needs custody");
  // The advert names the key by its digest; a peer fetches the key from this node over a session
  // that authenticates it (TODO/2026-12-06-wrap2.md), so every node publishes it.
  domain::advertise_wrap_key(_context, _crypto, *_wrap);
  _wrap_keys = std::make_unique<domain::WrapKeys>(_context, _crypto, *_wrap);

  const auto services = [&](std::string scope) {
    auto& progress = _options.startup_progress ? *_options.startup_progress : _progress;
    return store::LocalStore::Services{_context.threads(),       _context.observations(), progress,        _context.logger(std::move(scope)),
                                       _context.time().source(), *_options.wall,          *_options.files, *_options.store_files,
                                       _context.buffers()};
  };
  const auto cache_bytes = _options.ledger_cache_bytes;
  const auto& self = _context.identity();

  _activity = std::make_unique<dannan::status::ActivityClocks>(&pass_time());

  // The DATA pool and the control chain recover side by side, as Macha's do
  // (local_state.cpp:57-79 at f0597a4): a large pool takes a while, and one plane
  // stalled or failed leaves the other to come up and be reported ready. The
  // pool's thread touches only the pool; what reads it waits for its join below.
  step("open storage-pool");
  auto pool = _options.pool;
  _data_backends.store(pool.backends.size(), std::memory_order_relaxed);
  pool.sealing = scheme;
  pool.role = _options.domain.role;
  pool.ledger_key = _node_local;
  pool.ledger_cache_bytes = ledger_cache_share(cache_bytes, LedgerShare::data_held);
  pool.lock_root = [this](const std::filesystem::path& root) { hold_root(root); };
  {
    dannan::contract::Lock held(_health->mutex);
    _health->node = this;
  }
  // Posted, never run inline: the pool may be mid-operation when it tells.
  pool.health_changed = [hold = _health, executor = _context.time().executor()] {
    boost::asio::post(executor, [hold] {
      dannan::contract::Lock held(hold->mutex);
      if (hold->node && hold->data) hold->node->report_data_health();
    });
  };
  if (_options.admission && _options.admission->device_pressure.slowdown_percent) pool.service_thresholds = _options.admission->device_pressure;
  auto pool_services = services("dagda.pool");
  auto data_recovery = std::async(std::launch::async, [this, &pool, &pool_services, &self] {
    try {
      startup_stage("data-storage");
      _data = std::make_unique<store::StoragePool>(_options.state, self.id(), self.durability_epoch(), pool, _key, pool_services);
      // A pool whose every backend is offline holds nothing it should: ready, but
      // degraded, and it says so (the maintainer, 2026-11-05), so a node whose only disk is
      // offline does not crash-loop on its startup timeout.
      if (_options.admission && _options.admission->device_pressure.slowdown_percent) {
        const auto& gate = _options.admission->device_pressure;
        _logger.info("data io pressure gate enabled expected_ms=" + std::to_string(gate.overhead.count()) + "+" + std::to_string(gate.per_mib.count()) +
                     "/MiB slowdown_percent=" + std::to_string(gate.slowdown_percent) + " release_percent=" + std::to_string(gate.release_percent) +
                     " outlier_percent=" + std::to_string(gate.outlier_percent) +
                     " min_background=" + std::to_string(_options.admission->min_background_under_pressure));
      }
      // Macha's lines (local_state.cpp:117-123 at 98b816d). An edge node runs an
      // empty pool, and says so, or capacity=0 reads like a missing disk.
      _logger.info("node data storage ready used=" + std::to_string(_data->used()) + " capacity=" + std::to_string(_data->limit()) +
                   (_options.pool.backends.empty() ? " (hosts no extents)" : ""));
      if (_data->degraded())
        _logger.warn("node data storage degraded: no disk online of " + std::to_string(_options.pool.backends.size()) +
                     "; running without one until it returns");
      {
        dannan::contract::Lock held(_health->mutex);
        _health->data = true;
        report_data_health();
      }
      ready(plane_data);
    } catch (const std::exception& error) {
      // Told from this thread as it fails, not at the join (Macha's, local_state.cpp:127).
      tell_failure(true, error.what());
      throw;
    }
  });
  // The control chain's failure is the one thrown when both fail, as Macha's; each is
  // told as it happens.
  std::exception_ptr chain_failure;
  try {
    if (_options.admission) {
      step("open admission");
      const auto& admission = *_options.admission;
      const auto quiet = _options.repair.foreground_quiet;
      auto& activity = *_activity;
      _credit = std::make_unique<store::DataResourceArbiter>(
          admission.data_inflight_bytes, admission.foreground_reserve_bytes, admission.background_concurrency, admission.no_progress, _context.time().source(),
          [&activity, quiet] { return activity.recently_active(dannan::sched::WorkClass::foreground, quiet); }, _context.logger("dagda.credit"));
      _credit->share(_options.share);
      // When that window closes, so a waiter turned away for the user looks again then.
      _credit->foreground_presence_ends([&activity, quiet]() -> std::optional<std::chrono::milliseconds> {
        const auto idle = std::chrono::duration_cast<std::chrono::milliseconds>(activity.idle_for(dannan::sched::WorkClass::foreground));
        const auto window = std::chrono::duration_cast<std::chrono::milliseconds>(quiet);
        if (idle >= window) return std::nullopt;
        return window - idle;
      });
      // Device-pressure admission (observing the pool once it is open, below).
      if (admission.device_reserve) _io = std::make_unique<store::IoReserve>(admission.io, _context.time().source());
    }

    step("open control-store");
    startup_stage("control-storage");
    auto control = _options.control;
    control.sealing = scheme;
    control.health_changed = [hold = _health, executor = _context.time().executor()] {
      boost::asio::post(executor, [hold] {
        dannan::contract::Lock held(hold->mutex);
        if (hold->node && hold->control) hold->node->report_control_health();
      });
    };
    _control = store::open_control_store(_options.state, control, _key, _node_local, services("dagda.control"),
                                         ledger_cache_share(cache_bytes, LedgerShare::control_held));
    {
      dannan::contract::Lock held(_health->mutex);
      _health->control = true;
      report_control_health();
    }
    ready(plane_control);

    step("open cache");
    startup_stage("cache");
    auto cache = _options.cache;
    cache.sealing = scheme;
    if (cache_disabled) cache.path.clear();
    _cache = std::make_unique<store::PersistentBlockCache>(cache, _key, services("dagda.cache"));
    _cache_max_blocks.store(_options.cache.max_blocks, std::memory_order_relaxed);
    ready(plane_cache);

    step("open claims");
    startup_stage("retention");
    _claims = std::make_unique<ledger::RetentionStore>(_options.state, _node_local, _context.logger("dagda.claims"), *_options.files,
                                                       ledger_cache_share(cache_bytes, LedgerShare::claims), ledger::read_journal_file, _options.claims_sync);

    step("open reference-counts");
    _references = std::make_unique<ledger::ReferenceCounts>(_options.state / "ledger" / "referenced", _node_local,
                                                            ledger_cache_share(cache_bytes, LedgerShare::references), _context.logger("dagda.references"),
                                                            *_options.files);
  } catch (const std::exception& error) {
    // Told as it fails, while the pool may still be recovering (local_state.cpp:183).
    tell_failure(false, error.what());
    chain_failure = std::current_exception();
  } catch (...) {
    chain_failure = std::current_exception();
  }
  // Both joined before either failure is told, so nothing runs on after the open.
  try {
    data_recovery.get();
  } catch (...) {
    if (!chain_failure) {
      _opening_data = true;
      throw;
    }
  }
  if (chain_failure) std::rethrow_exception(chain_failure);

  // What reads both.
  _holds = std::make_shared<ledger::Holds>(_data->claim_locks());
  _ledger = std::make_unique<ledger::RetentionLedger>(*_claims, *_data, *_control, _context.time().source());
  ready(plane_retention);
  // Device-pressure admission; a zero target turns it off, as Macha's does.
  if (_credit && _options.admission->device_pressure.slowdown_percent)
    _credit->observe_device(&_data->service_monitor(), _options.admission->min_background_under_pressure);

  step("open distributed-store");
  auto store_options = _options.store;
  store_options.domain = _options.domain;
  if (_options.exchange.joiner) store_options.founder = false;
  if (!store_options.repair_trace) store_options.repair_trace = _options.maintenance.trace;
  // The copies this node's writes still owe, kept across a restart (none without the
  // node-local key that seals it).
  if (_node_local && store_options.owed_copies)
    _owed = std::make_unique<ledger::OwedCopies>(_options.state / "ledger" / "owed-copies.bin", _node_local, _context.logger("dagda.owed"), *_options.files);
  // The claims owed to the members, whatever owed_copies says: a claim lost is never made again.
  if (_node_local)
    _claim_debts =
        std::make_unique<ledger::ClaimDebts>(_options.state / "ledger" / "claim-debts.bin", _node_local, _context.logger("dagda.claim-debts"), *_options.files);
  if (_node_local)
    _deletes = std::make_unique<ledger::DeleteRecords>(_options.state / "retention" / "ledger-deleted", _node_local, _context.logger("dagda.deletes"),
                                                       *_options.files);
  _unplaced = std::make_unique<ledger::UnplacedClaims>(*_claims, *_data, *_control);
  const store::DeleteNotes deletes{_deletes.get(), &pass_wall()};
  _store = std::make_unique<store::DistributedStore>(
      _context,
      store::DistributedStore::Stores{*_data, *_control, *_cache, *_claims, _credit.get(), _io.get(), _ledger.get(), _activity.get(), _owed.get(), &_currency,
                                      _claim_debts.get(), deletes, [this](const contract::SpaceId& space) { return space_heads(space); }},
      store_options);
  // Said and served: refusing to open would leave a node down that ran before its upgrade.
  if (const auto short_of = store::memory_never_fits(_context.budget().stats(), store_options.extent_size); !short_of.empty())
    _logger.error("reads of these classes are refused: the memory budget can never hold one extent for them: " + short_of);

  if (_options.heads) {
    // A space replays with the owner's codec, so its plane cannot be marked until it
    // has: no peer is asked unless a node of the tree is missing here.
    step("open heads");
    startup_stage("metadata");
    auto exchange = _options.exchange;
    // Both hear of a stage: the owner's pass and the exchange's own.
    exchange.stage = [this, own = exchange.stage](std::string_view stage) {
      if (own) own(stage);
      enter_stage(stage);
    };
    decltype(heads::Spaces::Services::front) front;
    if (_options.front)
      front = [this](const dannan::membership::NodeRecord& peer, dannan::sched::FrameType frame, const dannan::net::Message& request) {
        return _options.front(peer, frame, request);
      };
    _spaces = std::make_unique<heads::Spaces>(heads::Spaces::Services{_context,
                                                                      *_control,
                                                                      *_store,
                                                                      *_cache,
                                                                      *_holds,
                                                                      _key,
                                                                      _node_local,
                                                                      _options.domain.id,
                                                                      _options.state,
                                                                      _options.wall,
                                                                      _options.files,
                                                                      std::move(exchange),
                                                                      _options.garbage_grace,
                                                                      &pass_time(),
                                                                      std::move(front),
                                                                      [this] { wake_maintenance(); },
                                                                      _metadata_event,
                                                                      _claims_event,
                                                                      _options.file_identity,
                                                                      !_options.maintenance.automatic});
    for (auto spec : _options.spaces) {
      const auto name = spec.name;
      try {
        _spaces->open(std::move(spec));
      } catch (const std::exception& error) {
        throw NodeRefused("head space " + name + " cannot open: " + error.what());
      }
      (_options.startup_progress ? *_options.startup_progress : _progress).note();
    }
    ready(plane_metadata);
  }

  step("open availability");
  auto availability = _options.availability;
  if (!availability.time) availability.time = _options.maintenance.time;
  availability.replication = _options.store.replication;
  _availability = std::make_unique<store::AvailabilityService>(
      _context, *_ledger, [this](std::span<const ledger::ObjectClasses> learnt) { _data->learn_classes(learnt); }, availability,
      store::AvailabilityService::Unowned{[this] { return registered_provider() == nullptr; },
                                          [this](const store::ObjectId& id) { return _claims->released(contract::RetentionClass::data, id); }});
  _control_availability = std::make_unique<store::AvailabilityService>(
      _context, *_ledger, store::AvailabilityService::LearnClasses{}, availability,
      store::AvailabilityService::Unowned{[this] { return registered_provider() == nullptr; },
                                          [this](const store::ObjectId& id) { return _claims->released(contract::RetentionClass::control, id); }},
      contract::RetentionClass::control);

  _unkept_survey = std::make_unique<store::UnkeptSurvey>(_context, _options.store.control_call);

  step("open repair");
  auto repair = _options.repair;
  repair.extent_size = store_options.extent_size;
  if (!repair.time) repair.time = _options.maintenance.time;
  if (!repair.trace) repair.trace = _options.maintenance.trace;
  repair.share = _options.share;
  repair.control_copies = _options.store.replication;
  _heads_control = std::make_unique<heads::HeadsControl>(_register_spaces, _spaces.get(), *_control);
  // One budget only on one clock: a repair given its own keeps its own.
  _repair = std::make_unique<store::Repair>(
      _context, *_store, *_availability, *_ledger, repair, _activity.get(), repair.time == _options.maintenance.time ? &_background : nullptr,
      [this](bool answered_too, const std::function<void()>& pause) { return _heads_control->named(answered_too, pause); }, _control_availability.get());

  step("open storage-server");
  auto server = _options.server;
  server.extent_size = store_options.extent_size;
  server.domain = _options.domain;
  _server = std::make_unique<store::StorageServer>(
      _context,
      store::StorageServer::Stores{*_data, *_control, *_claims, _cache.get(), _ledger.get(), _activity.get(), &_store->offers(), &_currency, unkept_replica(),
                                   [this](const contract::SpaceId& space) { return space_heads(space); }, deletes},
      server, store::StorageServerAdmission{_credit.get(), _io.get()});
  if (_options.front) {
    // The server outlives its routes: its destructor unbinds them, waiting
    // for the calls in flight, before it goes.
    auto* serving = _server.get();
    for (const auto type : store::StorageServer::served())
      _context.routes().bind(type,
                             [this, serving](const dannan::membership::NodeRecord& peer, dannan::sched::FrameType frame, const dannan::net::Message& request) {
                               if (auto answer = _options.front(peer, frame, request)) return std::move(*answer);
                               return serving->handle(peer, frame, request);
                             });
  }

  _space_founding = std::make_unique<agree::SpaceFounding>(
      agree::SpaceFounding::Parts{_context.identity().id(), [this] { return _context.nodes().members(); }, _context.agreement().table().genesis.nodes,
                                  [this](const dannan::identity::NodeId& to, dannan::net::MessageType type, dannan::net::Bytes payload,
                                         std::chrono::milliseconds deadline, agree::SpaceFounding::Answer done) {
                                    for (const auto& peer : _context.nodes().roster()) {
                                      if (peer.id != to) continue;
                                      (void)_context.routes().call(
                                          peer, type, std::move(payload), dannan::sched::FrameType::control, deadline, _context.time().executor(),
                                          [done = std::move(done)](dannan::net::CallOutcome outcome) {
                                            if (!outcome.reply) return done(std::nullopt, outcome.failure);
                                            if (const auto refusal = dannan::net::refusal_of(*outcome.reply))
                                              return done(std::nullopt, std::to_string(refusal->status) + " " + refusal->code + ": " + refusal->message);
                                            done(std::move(outcome.reply->payload), {});
                                          });
                                      return;
                                    }
                                    done(std::nullopt, "this node has never heard from it");
                                  },
                                  [this](std::chrono::milliseconds delay, std::function<void()> task) { _context.time().after(delay, std::move(task)); },
                                  [this] { return _context.time().now(); },
                                  [this](std::string space, std::chrono::milliseconds deadline, std::function<void(dannan::agree::Outcome)> done) {
                                    _context.agreement().found(std::move(space), deadline, _context.time().executor(), std::move(done));
                                  },
                                  _context.time().executor(), _crypto.entropy, _context.logger("dagda.founding")},
      _options.founding);
  _context.routes().bind_deferred(agree::message::founding, [founding = _space_founding.get()](const dannan::membership::NodeRecord&, dannan::sched::FrameType,
                                                                                               dannan::net::Message request, dannan::net::Answer& answer) {
    const auto later = std::make_shared<dannan::net::Answer>(std::move(answer));
    try {
      founding->handle(request.payload, [later](dannan::net::Bytes reply) { (*later)({agree::message::founding_reply, std::move(reply), {}}); });
    } catch (const dannan::net::DecodeError& error) {
      later->fail(400, "invalid_request", error.what());
    }
    return dannan::net::Handled::deferred();
  });

  _membership = std::make_unique<lease::RosterMembership>(_context.nodes(), _context.time().source());
  _keeper = std::make_unique<lease::LeaseKeeper>(*_membership, _context.time().source(), *_options.wall, _options.leases);
  if (_spaces) _head_lease_records = std::make_unique<lease::HeadLeaseRecords>(*_spaces, _context.time());

  _status = std::make_shared<StatusTimer>();
  {
    dannan::contract::Lock held(_status->mutex);
    _status->node = this;
  }
  // The collector's sightings, Macha's files (requirement L22); the thread
  // last, once everything it reaches is open.
  step("open maintenance");
  {
    dannan::contract::Lock held(_maintenance_mutex);
    _data_sightings = std::make_unique<ledger::UnreferencedSince>(_options.state / "retention" / "unreferenced-data.bin", _node_local,
                                                                  _context.logger("dagda.gc"), *_options.files);
    _control_sightings = std::make_unique<ledger::UnreferencedSince>(_options.state / "retention" / "unreferenced-control.bin", _node_local,
                                                                     _context.logger("dagda.gc"), *_options.files);
    _local_cpu.emplace(_options.maintenance.cpu);
    _gates = std::make_unique<MaintenanceGates>(_options.repair.foreground_quiet);
    _register_reachability = std::make_unique<heads::RegisterReachability>(
        _register_spaces, _spaces.get(),
        [this] {
          std::vector<dannan::identity::NodeId> known{_context.identity().id()};
          for (const auto& node : _context.nodes().roster()) known.push_back(node.id);
          return known;
        },
        &pass_time(), _options.maintenance.collector.retry_window);
    _reachability = std::make_unique<ledger::UnionReachability>(*_register_reachability);
    {
      dannan::contract::Lock providers(_providers_mutex);
      const auto owner = _providers.find(_options.domain.id);
      if (owner != _providers.end()) _reachability->set_owner(owner->second);
    }
    {
      dannan::contract::Lock currency(_currency_mutex);
      _currency_open = true;
    }
    // The scrub's next campaign: kept across a restart, and from a date
    // Macha's maintenance left. A schedule that cannot be read starts afresh;
    // one past a whole interval from now is damage, capped so the scrub is not
    // stopped by it.
    {
      const uint64_t latest = pass_wall().unix_ms() + static_cast<uint64_t>(std::max<int64_t>(1, _options.maintenance.scrub_interval.count()));
      std::ifstream in(_options.state / "maintenance" / "scrub.next");
      uint64_t due = 0;
      if (in >> due && due) {
        _scrub_due_unix_ms = due;
        if (due > latest) {
          _logger.warn("scrub schedule " + std::to_string(due) + " is past one interval from now; capped at " + std::to_string(latest));
          _scrub_due_unix_ms = latest;
          persist_scrub_due();
        }
      }
      if (!_scrub_due_unix_ms) {
        _scrub_due_unix_ms = latest;
        persist_scrub_due();
      }
    }
    dannan::contract::Lock figures(_gc_figures_mutex);
    _local_figures.scrub_due_unix_ms = _scrub_due_unix_ms;
  }
  {
    dannan::contract::Lock checking(_head_check_mutex);
    _head_checker = std::make_unique<heads::HeadChecker>(
        heads::HeadChecker::Services{_context, _spaces.get(), _register_spaces, *_control,
                                     [this](contract::RetentionClass object_class, std::span<const contract::ObjectId> ids) {
                                       return _server->look_at(object_class, ids, dannan::sched::FrameType::speculative);
                                     },
                                     [this](const std::function<void()>& pause) { return owners_state(pause); }, _options.state});
  }
  publish_status();
  arm_status();
  if (_options.maintenance.automatic) {
    _convergence = std::jthread([this](std::stop_token stop) { _context.threads().loop("dagda.convergence", stop, [this, stop] { convergence_loop(stop); }); });
    _maintenance = std::jthread([this](std::stop_token stop) { _context.threads().loop("dagda.maintenance", stop, [this, stop] { maintenance_loop(stop); }); });
  }
  _logger.debug("node open: domain " + _options.domain.name + " (" + domain::to_string(_options.domain.id) + "), " + std::to_string(_data->online_backends()) +
                " backends online, used " + std::to_string(_data->used()) + " of " + std::to_string(_data->limit()));
  // The Context serves from here, unless a stop has begun: it ends this open refused.
  if (!_stop_requested.load()) _calls->alive.store(true);
}

void Node::stop() {
  // An open in progress on another thread ends first, refused at its next stage, so
  // nothing is torn down under it; on its own thread, the open's refusal is this stop.
  _stop_requested.store(true, std::memory_order_release);
  // The Context refuses from here.
  _calls->alive.store(false);
  std::unique_lock opening(_open_mutex, std::defer_lock);
  if (_opener.load(std::memory_order_acquire) != std::this_thread::get_id()) opening.lock();
  // An open that read no stop before it ended may have set it again; it has ended now. Then the
  // calls already inside the parts finish, each by its own deadline; an admission waiting for
  // credit or a slot is refused now rather than at its deadline (stopping twice is harmless).
  _calls->alive.store(false);
  if (_credit) _credit->stop();
  if (_io) _io->stop();
  {
    dannan::contract::Lock calls(_calls->mutex);
    _calls->none_inside.wait(calls.native(), [this] { return _calls->inside.load() == 0; });
  }
  // The convergence and maintenance threads first: nothing they reach has gone yet. Their calls to
  // peers, through the head exchanges, the store and the survey, are answered as stopping before
  // they are joined, so a peer that does not answer holds neither them nor the stop (law 4). The
  // head replicator's claims, on a thread of the spaces', end with the store's.
  if (_spaces)
    for (auto* exchange : _spaces->exchanges()) exchange->begin_stop();
  if (_store) _store->begin_stop();
  if (_availability) _availability->begin_stop();
  if (_control_availability) _control_availability->begin_stop();
  if (_unkept_survey) _unkept_survey->begin_stop();
  if (_head_checker) _head_checker->begin_stop();
  stop_maintenance();
  {
    // A check under way ends first: it reads the spaces and the stores.
    dannan::contract::Lock checking(_head_check_mutex);
    _head_checker.reset();
  }
  {
    dannan::contract::Lock lock(_health->mutex);
    _health->node = nullptr;
    _health->data = false;
    _health->control = false;
  }
  {
    // A delete asks the spaces no more: it keeps what it finds.
    dannan::contract::Lock currency(_currency_mutex);
    _currency_open = false;
  }
  {
    dannan::contract::Lock lock(_maintenance_mutex);
    // The collector, then what it reads, before the spaces stop.
    _collector.reset();
    _reachability.reset();
    _register_reachability.reset();
    if (_data_sightings || _control_sightings) step("stop maintenance");
    _data_sightings.reset();
    _control_sightings.reset();
  }
  if (_status) {
    std::shared_ptr<dannan::contract::TimeWait> wait;
    {
      dannan::contract::Lock lock(_status->mutex);
      _status->node = nullptr;
      wait = std::move(_status->wait);
    }
    if (wait) wait->cancel();
  }
  _status.reset();
  // Admission first: a request waiting for it gives up rather than hold the
  // server's unbinding.
  if (_credit) _credit->stop();
  if (_io) _io->stop();
  const auto close = [&](std::string_view what, auto& part) {
    if (!part) return;
    part.reset();
    step("stop " + std::string(what));
  };
  // A reload in progress finishes before what it changes goes, and none starts after.
  dannan::contract::Lock reloading(_reload_mutex);
  if (_space_founding) _context.routes().unbind(agree::message::founding);
  close("space-founding", _space_founding);
  _keeper.reset();
  _head_lease_records.reset();
  _membership.reset();
  close("storage-server", _server);
  close("repair", _repair);
  close("control-availability", _control_availability);
  close("availability", _availability);
  if (_spaces) _spaces->stop();
  close("heads", _spaces);
  close("distributed-store", _store);
  close("reference-counts", _references);
  _ledger.reset();
  close("claims", _claims);
  close("cache", _cache);
  close("control-store", _control);
  _holds.reset();
  // The admission parts stay, stopped above, until the node is destroyed: a DataAdmission the
  // host still holds from Context::devices().admit_data names them, and gives back into them.
  close("storage-pool", _data);
  _own_files.reset();
  _node_local.reset();
  close("wrap-keys", _wrap_keys);
  close("node-local-key", _wrap);
  if (!_locks.empty()) {
    {
      dannan::contract::Lock roots(_root_locks_mutex);
      _reloadable_locks.clear();
    }
    _locks.clear();
    step("stop state-layout");
  }
}

void Node::hold_root(const std::filesystem::path& root) {
  dannan::contract::Lock lock(_root_locks_mutex);
  if (_reloadable_locks.contains(root)) return;
  // A refresh racing a reload that let this root go does not take it back.
  if (!_wanted_roots.contains(root)) throw std::runtime_error(root.string() + " is no longer configured");
  _reloadable_locks.emplace(root, std::make_unique<store::StorageLock>(root, *_options.files));
}

void Node::arm_status() {
  const auto timer = _status;
  if (!timer) return;
  dannan::contract::Lock lock(timer->mutex);
  if (timer->node) timer->arm(timer);
}

void Node::register_reachability(const domain::DomainId& domain, contract::ReachabilityProvider& provider) {
  if (domain != _options.domain.id) throw std::invalid_argument("this node does not hold domain " + domain::to_string(domain));
  // After a pass in progress; the collector is made again over the union with this owner.
  dannan::contract::Lock maintenance(_maintenance_mutex);
  _collector.reset();
  if (_reachability) _reachability->set_owner(&provider);
  dannan::contract::Lock lock(_providers_mutex);
  _providers[domain] = &provider;
}

void Node::unregister_reachability(const domain::DomainId& domain) {
  dannan::contract::Lock maintenance(_maintenance_mutex);
  _collector.reset();
  if (_reachability && domain == _options.domain.id) _reachability->set_owner(nullptr);
  dannan::contract::Lock lock(_providers_mutex);
  _providers.erase(domain);
}

contract::ReachabilityProvider* Node::registered_provider() const {
  dannan::contract::Lock lock(_providers_mutex);
  const auto found = _providers.find(_options.domain.id);
  return found == _providers.end() ? nullptr : found->second;
}

std::optional<std::string> Node::Currency::behind(const contract::InventoryHorizon& inventory) const {
  if (_node.registered_provider()) {
    // Only a pass's lock may ask the owner, and one running may be publishing: refused, not
    // waited on, and a delete kept may be asked again.
    if (!_node._maintenance_mutex.try_lock()) return "a maintenance pass is running; the inventory may be behind the owner's state";
    std::optional<std::string> why;
    try {
      if (!_node._reachability)
        why = "the node's collector is not running";
      else if (_node._reachability->known_generation() > inventory.generation())
        why = "the inventory is behind the owner's state";
    } catch (const std::exception& error) {
      why = std::string("the owner's state could not be read: ") + error.what();
    }
    _node._maintenance_mutex.unlock();
    return why;
  }
  dannan::contract::Lock currency(_node._currency_mutex);
  if (!_node._currency_open) return "the node's register spaces are not open";
  return heads::registers_behind(_node._register_spaces, _node._spaces.get(), inventory.generation());
}

bool Node::Currency::owned() const { return _node.registered_provider() != nullptr; }

bool Node::Currency::by_claims() const {
  if (_node.registered_provider()) return false;
  dannan::contract::Lock currency(_node._currency_mutex);
  return _node._currency_open && heads::open_register_spaces(_node._register_spaces, _node._spaces.get()) == 0;
}

bool Node::reachability_present_locked() const { return _reachability && (_reachability->has_owner() || _register_reachability->open_spaces() > 0); }

std::optional<contract::SpaceHeads> Node::space_heads(const contract::SpaceId& space) const {
  dannan::contract::Lock currency(_currency_mutex);
  if (!_currency_open) throw std::runtime_error("the node's spaces are not open");
  return heads::space_heads(_register_spaces, _spaces.get(), space);
}

store::UnkeptReplica Node::unkept_replica() const {
  return {*_claims, *_ledger, _currency, [holds = _holds.get()](const store::ObjectId& id) { return holds->held(id); }, _options.garbage_grace, pass_wall()};
}

void Node::ensure_collector_locked() {
  if (_collector) return;
  ledger::CollectorOptions options;
  static_cast<ledger::CollectorBudgets&>(options) = _options.maintenance.collector;
  options.garbage_grace = _options.garbage_grace;
  options.held_here = [holds = _holds.get()](const store::ObjectId& id) { return holds->held(id); };
  // What was claimed here and is wholly released may go sooner, once no other member keeps it; what
  // no claim here ever named waits its grace.
  options.control_sooner = [mine = unkept_replica()](const store::ObjectId& id) {
    return mine.claims.released(contract::RetentionClass::control, id) &&
           !store::put_again_within(mine.claims.claims(contract::RetentionClass::control, id), mine.put_again_grace,
                                    static_cast<uint64_t>(mine.wall.unix_ms()));
  };
  options.control_unkept = [survey = _unkept_survey.get()](const std::vector<store::ObjectId>& ids) { return survey->unkept(ids); };
  // With no owner, nothing says an object this node never claimed is not an owner's yet to
  // come: only what was claimed here and is now released goes.
  if (!_reachability->has_owner()) {
    const auto released_here = [this](contract::RetentionClass type) {
      return [claims = _claims.get(), type](const store::ObjectId& id) { return claims->released(type, id); };
    };
    options.data_sweepable = released_here(contract::RetentionClass::data);
    options.control_sweepable = released_here(contract::RetentionClass::control);
  }
  if (_owed)
    options.control_removed = [this](const store::ObjectId& removed) {
      try {
        (void)_owed->forget_control({removed}, [this](const store::ObjectId& id) { return !_control->has(id); });
      } catch (const std::exception& error) {
        // It stays owed until every node known says it does not hold it.
        _context.logger("dagda.gc").warn("owed copies: cannot forget what is owed of a collected object: " + std::string(error.what()));
      }
    };
  _collector = std::make_unique<ledger::Collector>(
      *_ledger, *_reachability, *_data, *_control, *_data_sightings, *_control_sightings, options,
      ledger::CollectorServices{_context.logger("dagda.gc"), _context.observations(), pass_time(), pass_wall(), _context.identity().id(),
                                [this] { return inventory_wait(); }, [this](std::chrono::nanoseconds used) { inventory_built(used); }, _deletes.get(),
                                _unplaced.get()},
      _cache.get(), _options.maintenance.trace);
}

ledger::Collector* Node::collector() {
  if (_options.maintenance.automatic) throw std::logic_error("the node's maintenance thread owns its collector: an owner's pass needs automatic off");
  dannan::contract::Lock maintenance(_maintenance_mutex);
  if (!_repair || !reachability_present_locked()) return nullptr;
  ensure_collector_locked();
  return _collector.get();
}

ledger::UnreferencedSince& Node::data_sightings() {
  dannan::contract::Lock maintenance(_maintenance_mutex);
  return *_data_sightings;
}

ledger::UnreferencedSince& Node::control_sightings() {
  dannan::contract::Lock maintenance(_maintenance_mutex);
  return *_control_sightings;
}

bool Node::publish_inventory() {
  dannan::contract::Lock maintenance(_maintenance_mutex);
  if (!reachability_present_locked()) return false;
  ledger::NodeHorizonBuilder builder(*_reachability, _context.logger("dagda.horizon"));
  _ledger->publish(builder.inventory());
  return true;
}

// ---- Maintenance ------------------------------------------------------------

const dannan::contract::TimeSource& Node::pass_time() const { return _options.maintenance.time ? *_options.maintenance.time : _context.time().source(); }

const dannan::contract::WallClock& Node::pass_wall() const { return _options.maintenance.wall ? *_options.maintenance.wall : *_options.wall; }

namespace {
// The least a stage run beside a user is charged, so one shorter than the clock's step still costs.
constexpr std::chrono::milliseconds least_stage{1};

// Charges the time from its making to its end to `budget`, whatever ended it; none: free.
class StageTime {
 public:
  StageTime(contract::TimeBudget* budget, const dannan::contract::TimeSource& time, contract::TimeBudget::Duration least)
      : _budget(budget), _time(time), _least(least), _begun(time.now()) {}
  StageTime(const StageTime&) = delete;
  StageTime& operator=(const StageTime&) = delete;
  ~StageTime() {
    if (_budget) _budget->spend(std::max<contract::TimeBudget::Duration>(_time.now() - _begun, _least));
  }

 private:
  contract::TimeBudget* const _budget;
  const dannan::contract::TimeSource& _time;
  const contract::TimeBudget::Duration _least;
  const dannan::contract::TimePoint _begun;
};
}  // namespace

// The owner of the pass calls these two through the collector: the node's own loop under
// _maintenance_mutex, or an owner's thread, which alone runs the steps then.
std::chrono::nanoseconds Node::inventory_wait() DANNAN_NO_THREAD_SAFETY_ANALYSIS {
  if (_collector_pass) return {};
  const auto now = pass_time().now();
  const bool beside = higher_class_active();
  earn_background(now, beside);
  if (_turns.take(contract::BackgroundGroup::inventory, now, beside, _background.open())) return {};
  // With nothing owed another group goes first: asked again after a turn's length.
  return std::max<std::chrono::nanoseconds>(_background.wait(), _options.repair.slice);
}

void Node::inventory_built(contract::TimeBudget::Duration used) DANNAN_NO_THREAD_SAFETY_ANALYSIS {
  if (_collector_pass || !higher_class_active()) return;
  earn_background(pass_time().now(), true);
  _background.spend(std::max<contract::TimeBudget::Duration>(used, least_stage));
}

void Node::earn_background(dannan::contract::TimePoint now, bool present) {
  // A user at a peer paces repair too: earned as if nobody were present, its debt would be forgotten.
  _background.earn(now, _repair->promised(), present || _repair->paced_by() != 0);
  if (_credit) _credit->promise_background(_repair->promised());
}

dannan::contract::TimePoint Node::turn_ends(unsigned stages) const {
  const auto length =
      std::max<contract::TimeBudget::Duration>(_options.repair.slice, std::min<contract::TimeBudget::Duration>(_background.slice(stages), background_burst));
  return pass_time().now() + std::chrono::duration_cast<dannan::contract::TimePoint::duration>(length);
}

void Node::note_backlog_locked() {
  const auto limit = _data->limit();
  const auto used = _data->used();
  _repair->note_space(_sweep_unfinished, limit > used ? limit - used : 0, limit);
}

std::function<bool()> Node::local_yield(const LocalTurn& turn, unsigned stages) const {
  if (turn.busy) return [this, ends = turn_ends(stages), stop = turn.stop] { return stop.stop_requested() || pass_time().now() >= ends; };
  return [this, forced = turn.forced, stop = turn.stop] { return stop.stop_requested() || (!forced && higher_class_active()); };
}

bool Node::higher_class_active() const {
  auto& activity = *_activity;
  const auto quiet = _options.repair.foreground_quiet;
  return activity.recently_active(dannan::sched::WorkClass::foreground, quiet) || activity.recently_active(dannan::sched::WorkClass::loader, quiet);
}

namespace {
// Status's word for a node with nothing to ask.
std::string claims_alone(const domain::DomainId& domain) {
  return "no reachability provider registered for domain " + domain::to_string(domain) + ": the sweep frees by the claims here alone";
}
}  // namespace

bool Node::gc_pass_locked(bool forced, MaintenanceReport& report, std::stop_token stop, bool metadata_dirty) {
  const auto note = [&](const std::function<void(GcFigures&)>& change) {
    dannan::contract::Lock lock(_gc_figures_mutex);
    change(_gc_figures);
  };
  if (!_reachability) {
    report.gc_skipped = "the node's collector is not running";
    note([&](GcFigures& figures) {
      ++figures.skipped;
      figures.state = report.gc_skipped;
    });
    return true;
  }
  // With neither an owner nor a register space to ask, a holder still frees: by its claims.
  const bool by_claims = !reachability_present_locked();
  ensure_collector_locked();
  const auto now = pass_time().now();
  // Beside a user the pass takes its turn on background work's share, and out of it is held.
  const bool beside = !forced && higher_class_active();
  bool held = false;
  if (!forced) {
    earn_background(now, beside);
    held = !_turns.take(contract::BackgroundGroup::collector, now, beside, _background.open());
  }
  struct Within {
    explicit Within(bool& flag) : _flag(flag) { _flag = true; }
    Within(const Within&) = delete;
    Within& operator=(const Within&) = delete;
    ~Within() { _flag = false; }

   private:
    bool& _flag;
  };
  const Within within(_collector_pass);
  const StageTime paid(beside && !held ? &_background : nullptr, pass_time(), least_stage);
  // The loop's gates (Macha's): garbage waits for metadata to converge, the sweep for
  // the quiet window. A forced pass is due whatever the activity and the window, but
  // dirty metadata holds its marking all the same.
  ledger::PassDue due =
      forced || !_gates ? MaintenanceGates(std::chrono::milliseconds(0)).due(now, false, metadata_dirty) : _gates->due(now, held, metadata_dirty);
  if (beside && !held)
    due.should_yield = [this, ends = turn_ends(3)] { return pass_time().now() >= ends; };
  else if (!forced)
    due.should_yield = [this] { return higher_class_active(); };
  due.pause = [stop] {
    if (stop.stop_requested()) throw contract::MaintenanceStopping{};
  };
  try {
    if (by_claims)
      report.gc =
          _collector->claims_pass(due, [this, registers = _register_reachability.get()] { return registered_provider() || registers->open_spaces() > 0; });
    else
      report.gc = _collector->pass(due);
  } catch (const contract::MaintenanceStopping&) {
    throw;
  } catch (const std::exception& error) {
    report.gc_skipped = std::string("the reachability provider could not answer: ") + error.what();
    _logger.debug("garbage collection: " + report.gc_skipped);
    note([&](GcFigures& figures) {
      ++figures.failures;
      figures.state = report.gc_skipped;
    });
    return false;
  }
  const auto& pass = *report.gc;
  // Swept, in the pass that built it, only for what the inventory before it agrees on: the rest
  // waits for a pass after the window.
  if (pass.rebuilt_inventory && _gates) _gates->rebuilt_inventory(pass_time().now());
  // One that yielded has not had its turn: it stays due.
  if (pass.data && pass.data->permitted && !pass.swept_data.yielded && _gates) _gates->swept();
  // What a grace put off cannot be freed yet: only a sweep not yet round counts as waiting.
  if (pass.data && pass.data->permitted)
    _sweep_unfinished = pass.swept_data.yielded || !pass.swept_data.complete;
  else if (pass.rebuilt_inventory)
    _sweep_unfinished = true;
  const auto listed = [](const std::vector<std::string>& names) {
    std::string out;
    for (const auto& name : names) out += (out.empty() ? "" : ", ") + name;
    return out;
  };
  const auto past_bound = listed(_register_reachability->merges_past_bound());
  const auto unsaid = listed(_register_reachability->values_unsaid());
  note([&](GcFigures& figures) {
    ++figures.passes;
    figures.merges_past_bound = past_bound;
    figures.values_unsaid = unsaid;
    figures.inventories += pass.rebuilt_inventory ? 1 : 0;
    figures.released_data += pass.released_data;
    figures.released_control += pass.released_control;
    figures.removed_control += pass.removed_control;
    figures.examined += pass.swept_data.objects;
    figures.reclaimed_bytes += pass.swept_data.bytes;
    figures.pruned += pass.pruned_data + pass.pruned_control;
    figures.state = held ? "busy: foreground or loader work present, waiting for its turn" : by_claims ? claims_alone(_options.domain.id) : "ran";
    figures.data_gate = !pass.data ? "not reached" : pass.data->permitted ? "open" : pass.data->reason;
  });
  // Settled: the sweep went all the way round with nothing left waiting.
  return !held && !pass.rebuilt_inventory && pass.data && pass.data->permitted && pass.swept_data.complete && !pass.swept_data.deferred &&
         !pass.swept_data.yielded;
}

void Node::reconfigure(const NodeReload& reload) {
  // Reloads one at a time, beside any maintenance pass: Macha's reload touched only
  // the pool's locks (local_state.cpp:189-193 at f0597a4), and the pool, the cache
  // and the root locks each guard themselves.
  dannan::contract::Lock lock(_reload_mutex);
  if (!_data) throw NodeRefused("the node is not running");
  std::set<std::filesystem::path> wanted;
  std::set<std::filesystem::path> named;
  for (const auto& backend : reload.backends) {
    // Refused before anything changes, as the pool would refuse it after.
    if (!named.insert(backend.path.lexically_normal()).second) throw NodeRefused("duplicate storage backend: " + backend.path.lexically_normal().string());
    if (const auto why = store::backend_refusal_v18(_options.state, backend.path)) throw NodeRefused(*why);
    wanted.insert(backend.path);
  }
  if (!reload.cache.path.empty()) wanted.insert(reload.cache.path);
  // Every new root locked before anything changes; a backend's only if its directory
  // is there (a missing one is a disk not mounted, and the lock would make it).
  std::map<std::filesystem::path, std::unique_ptr<store::StorageLock>> added;
  bool cache_refused = false;
  for (const auto& root : wanted) {
    {
      dannan::contract::Lock roots(_root_locks_mutex);
      if (_reloadable_locks.contains(root)) continue;
    }
    std::error_code ec;
    if (root != reload.cache.path && !std::filesystem::is_directory(root, ec)) continue;
    try {
      added.emplace(root, std::make_unique<store::StorageLock>(root, *_options.files));
    } catch (const std::exception& error) {
      // The cache is turned off, as at open; a disk held elsewhere refuses the reload.
      if (root == reload.cache.path) {
        _logger.warn("persistent cache disabled: " + std::string(error.what()));
        cache_refused = true;
        continue;
      }
      throw NodeRefused(root.string() + " is in use (another node, or dagda-migrate, holds it): " + error.what());
    }
  }
  {
    // From here the new roots are the configured ones: a refresh still activating a
    // root let go cannot take its lock back.
    dannan::contract::Lock roots(_root_locks_mutex);
    _reloadable_locks.merge(added);
    _wanted_roots = wanted;
  }
  _data->reconfigure(reload.backends);
  _data->refresh();
  auto cache = reload.cache;
  cache.sealing = store::SealingScheme::v19(_options.domain.id);
  if (cache_refused) cache.path.clear();
  _cache->reconfigure(cache);
  // What has been let go, its lock with it.
  {
    dannan::contract::Lock roots(_root_locks_mutex);
    std::erase_if(_reloadable_locks, [&](const auto& entry) { return !wanted.contains(entry.first); });
  }
  _options.pool.backends = reload.backends;
  _data_backends.store(reload.backends.size(), std::memory_order_relaxed);
  _options.cache = reload.cache;
  _cache_max_blocks.store(reload.cache.max_blocks, std::memory_order_relaxed);
  _context.events().notify(dannan::status::NodeEvents::topology);
  _logger.info("reloaded: " + std::to_string(_data->online_backends()) + " backends online, cache " + (_cache->enabled() ? "on" : "off"));
}

void Node::persist_scrub_due() {
  // A hint for neighbourliness: failing to keep it stops nothing, and this
  // process still honours the date it holds.
  try {
    const auto dir = _options.state / "maintenance";
    std::filesystem::create_directories(dir);
    dannan::identity::durable_replace_file(dir / "scrub.next", std::to_string(_scrub_due_unix_ms) + "\n", *_options.files);
  } catch (const std::exception& error) {
    _logger.debug(std::string("maintenance: scrub schedule persistence unavailable: ") + error.what());
  }
}

void Node::enter_stage(std::string_view stage) const {
  if (_options.maintenance.stage) _options.maintenance.stage(stage);
}

void Node::kick_maintenance() {
  _maintenance_kicked.store(true, std::memory_order_release);
  // Taken so the thread between its check and its wait cannot miss this.
  {
    std::lock_guard lock(_maintenance_wait);
  }
  _maintenance_wake.notify_all();
}

void Node::wake_maintenance() {
  kick_maintenance();
  _convergence_kicked.store(true, std::memory_order_release);
  {
    std::lock_guard lock(_convergence_wait);
  }
  _convergence_wake.notify_all();
}

void Node::note_local(const std::function<void(LocalFigures&)>& change) {
  dannan::contract::Lock lock(_gc_figures_mutex);
  change(_local_figures);
}

LocalTurn Node::begin_local_locked(bool forced, const LocalTurnOptions& options, uint64_t events) {
  LocalTurn turn;
  turn.forced = forced;
  turn.events = events;
  turn.stop = options.stop;
  turn.now = pass_time().now();
  double seconds = _local_at ? std::max(0.0, std::chrono::duration<double>(turn.now - *_local_at).count()) : 0.0;
  _local_at = turn.now;
  if (seconds <= 0.0 && options.when_no_time_passed) seconds = std::chrono::duration<double>(*options.when_no_time_passed).count();
  turn.busy = !forced && options.busy.value_or(higher_class_active());
  if (!forced) {
    earn_background(turn.now, turn.busy);
    turn.held = !_turns.take(contract::BackgroundGroup::local, turn.now, turn.busy, _background.open());
  }
  _local_held = turn.held;
  const auto& policy = _options.maintenance;

  double bandwidth = _store->estimated_network_bps();
  if (bandwidth <= 0.0) bandwidth = static_cast<double>(_options.repair.initial_bandwidth);
  if (_options.repair.max_bandwidth) bandwidth = std::min(bandwidth, static_cast<double>(_options.repair.max_bandwidth));
  // Whatever the rest of the process uses, never less than background work's share.
  const double fraction = (turn.busy ? policy.busy_bandwidth_fraction : policy.idle_bandwidth_fraction) * _local_cpu->scale(seconds, policy.cpu_target);
  const double rate = bandwidth * std::max(fraction, _repair->promised());
  _local_rate = rate;
  const double extent = static_cast<double>(_options.store.extent_size);
  const double burst = std::max(extent, bandwidth * 5.0);
  _local_credit = forced ? burst : std::min(burst, _local_credit + rate * seconds);
  turn.wall_ms = pass_wall().unix_ms();
  turn.scrub_due = policy.scrub_fraction > 0.0 && turn.wall_ms >= _scrub_due_unix_ms;
  // Outside a campaign nothing is banked, so a due date is not a burst.
  if (!turn.scrub_due)
    _scrub_credit = 0.0;
  else
    _scrub_credit = forced ? burst : std::min(burst, _scrub_credit + rate * policy.scrub_fraction * seconds);
  return turn;
}

void Node::local_rebalance_locked(LocalTurn& turn) {
  throw_if_stopped(turn);
  auto& out = turn.stages;
  if (_local_quiescent_events && *_local_quiescent_events != turn.events) _local_quiescent_events.reset();
  if (turn.held || _local_quiescent_events || _local_credit < static_cast<double>(_options.store.extent_size)) return;
  // Macha's stage name (maintenance.cpp:1102 at f0597a4).
  enter_stage("local-rebalance");
  const StageTime paid(turn.busy ? &_background : nullptr, pass_time(), least_stage);
  out.rebalance_ran = true;
  const auto started = pass_time().now();
  out.rebalance = _data->rebalance_step(static_cast<uint64_t>(_local_credit), 64, local_yield(turn, 6));
  store::log_slow_stage(_logger, pass_time(), "local-rebalance", started,
                        "bytes=" + std::to_string(out.rebalance.bytes) + " objects=" + std::to_string(out.rebalance.objects));
  if (out.rebalance.bytes) _local_credit = std::max(0.0, _local_credit - static_cast<double>(out.rebalance.bytes));
  note_local([&](LocalFigures& figures) {
    figures.rebalance_objects += out.rebalance.objects;
    figures.rebalance_bytes += out.rebalance.bytes;
  });
  // Macha's lines (maintenance.cpp:1116-1122 at 98b816d).
  if (out.rebalance.yielded) {
    _logger.trace("maintenance: local rebalance yielded to foreground I/O");
  } else if (out.rebalance.complete && !out.rebalance.bytes) {
    _local_credit = 0.0;
    _local_quiescent_events = turn.events;
    _logger.trace("maintenance: local rebalance quiescent; waiting for an event");
  }
  throw_if_stopped(turn);
}

void Node::retention_compact_locked(LocalTurn& turn) {
  throw_if_stopped(turn);
  // Only here, so a foreground claim never pays for the rewrite.
  if (turn.held) return;
  enter_stage("retention-compact");
  const StageTime paid(turn.busy ? &_background : nullptr, pass_time(), least_stage);
  auto& out = turn.stages;
  out.retention_ran = true;
  out.retention_compacted = _claims->compact_if_needed(4096);
  note_local([&](LocalFigures& figures) { figures.retention_compactions += out.retention_compacted ? 1 : 0; });
  throw_if_stopped(turn);
}

// An accepted head this replica cannot replay is excluded from reads and re-anchored here
// from any peer that can materialise it. A no-op unless a head is flagged. Any activity.
void Node::head_repair_locked(LocalTurn& turn) {
  throw_if_stopped(turn);
  if (!_spaces) return;
  const auto pause = [&turn] { throw_if_stopped(turn); };
  auto& out = turn.stages;
  // Runs in every turn, held or not, so it is charged only what it used.
  const StageTime paid(turn.busy ? &_background : nullptr, pass_time(), {});
  try {
    enter_stage("head-repair");
    out.heads_repair_ran = true;
    const dannan::sched::WorkContext background(dannan::sched::FrameType::speculative, {}, nullptr, "maintenance::head-repair");
    for (auto* exchange : _spaces->exchanges())
      out.heads_repaired += exchange->repair_unreconstructable_heads(background, dannan::sched::FrameType::speculative, pause);
  } catch (const contract::MaintenanceStopping&) {
    throw;
  } catch (const std::exception& error) {
    _logger.debug(std::string("maintenance: metadata head repair failed: ") + error.what());
  }
  note_local([&](LocalFigures& figures) { figures.heads_repaired += out.heads_repaired; });
  throw_if_stopped(turn);
}

void Node::history_truncate_locked(LocalTurn& turn) {
  throw_if_stopped(turn);
  if (!_spaces || turn.held) return;
  auto& out = turn.stages;
  const StageTime paid(turn.busy ? &_background : nullptr, pass_time(), least_stage);
  try {
    enter_stage("history-truncate");
    out.history_truncate_ran = true;
    const dannan::sched::WorkContext background(dannan::sched::FrameType::speculative, {}, nullptr, "maintenance::history-truncate");
    for (auto* exchange : _spaces->exchanges()) {
      const auto before = exchange->space().replica().diagnostics().history_records;
      exchange->truncate_history(background);
      if (exchange->space().replica().diagnostics().history_records < before) ++out.history_truncated;
    }
    // Node-local spaces have no exchange: their own upkeep, history and node pack (D3).
    (void)_spaces->upkeep_node_local();
  } catch (const contract::MaintenanceStopping&) {
    throw;
  } catch (const std::exception& error) {
    _logger.debug(std::string("maintenance: history truncation failed: ") + error.what());
  }
  note_local([&](LocalFigures& figures) { figures.history_truncations += out.history_truncated; });
  throw_if_stopped(turn);
}

uint64_t Node::convergence_events() const { return _context.events().count(_metadata_event) + _context.events().count(dannan::status::NodeEvents::membership); }

Node::ConvergenceState Node::convergence_state() const {
  const auto events = convergence_events();
  dannan::contract::Lock lock(_converged_mutex);
  auto state = _converged;
  // An event the last round had not seen as it began: the round that absorbs it has not ended.
  state.dirty = state.dirty || events != _converged_events;
  return state;
}

std::vector<heads::RepairTurn> Node::convergence_round_locked(std::stop_token stop, bool forced) {
  const auto events = convergence_events();
  ConvergenceState state{false, false};
  std::vector<heads::RepairTurn> turns;
  // A peer that does not answer is waited for once a round, not once a space.
  heads::PeersPassedOver passed_over;
  if (_spaces) {
    bool founded = false;
    for (auto* exchange : _spaces->exchanges()) {
      turns.push_back(exchange->repair_turn(stop, forced, &passed_over));
      const auto unfounded = exchange->unfounded();
      turns.back().unfounded = unfounded.has_value();
      if (unfounded) state.unfounded.push_back(exchange->name() + ":" + heads::unfounded_name(*unfounded));
      founded = founded || exchange->space().replica().committed_generation() > 1;
    }
    // A space nobody could found names nothing, and may wait for good on a member away: it holds
    // back no other space's work. A node with no space founded has not met its cluster, and waits.
    for (auto& turn : turns) {
      turn.unfounded = turn.unfounded && founded;
      if (turn.unfounded) continue;
      state.hold_pass = state.hold_pass || turn.hold_pass;
      state.dirty = state.dirty || turn.dirty;
    }
  }
  dannan::contract::Lock lock(_converged_mutex);
  _converged = std::move(state);
  _converged_events = events;
  return turns;
}

std::vector<heads::RepairTurn> Node::metadata_repair(std::stop_token stop) {
  dannan::contract::Lock lock(_convergence_mutex);
  return convergence_round_locked(stop, false);
}

void Node::convergence_loop(std::stop_token stop) {
  const auto& time = pass_time();
  const auto interval = std::max(_options.maintenance.interval, std::chrono::milliseconds(1));
  while (!stop.stop_requested()) {
    _convergence_kicked.store(false, std::memory_order_release);
    const auto before = convergence_state();
    std::optional<dannan::contract::TimePoint> next;
    {
      dannan::contract::Lock lock(_convergence_mutex);
      try {
        (void)convergence_round_locked(stop, false);
      } catch (const contract::MaintenanceStopping&) {
        return;
      }
      if (_spaces)
        for (auto* exchange : _spaces->exchanges())
          if (const auto due = exchange->turn_due()) next = next ? std::min(*next, *due) : *due;
    }
    // What held maintenance back may have gone: it looks again now, not at its next interval.
    const auto after_round = convergence_state();
    if ((before.hold_pass && !after_round.hold_pass) || (before.dirty && !after_round.dirty)) kick_maintenance();
    // Waits in real time for at most an interval, then reads the node's time again, as the
    // maintenance loop does.
    const auto after = time.now();
    const auto due = next ? std::min(*next, after + interval) : after + interval;
    if (due <= after) continue;
    const auto wait = std::min(std::chrono::duration_cast<std::chrono::milliseconds>(due - after) + std::chrono::milliseconds(1), interval);
    std::unique_lock lock(_convergence_wait);
    _convergence_wake.wait_for(lock, stop, wait, [this] { return _convergence_kicked.load(std::memory_order_acquire); });
  }
}

void Node::head_repair(LocalTurn& turn) {
  dannan::contract::Lock lock(_maintenance_mutex);
  if (_repair) head_repair_locked(turn);
}

void Node::history_truncate(LocalTurn& turn) {
  dannan::contract::Lock lock(_maintenance_mutex);
  if (_repair) history_truncate_locked(turn);
}

void Node::compact_packs_locked(LocalTurn& turn) {
  throw_if_stopped(turn);
  if (turn.held) return;
  enter_stage("compact-packs");
  const StageTime paid(turn.busy ? &_background : nullptr, pass_time(), least_stage);
  auto& out = turn.stages;
  out.packs_ran = true;
  out.packs_compacted = _data->compact_packs(turn.stop);
  note_local([&](LocalFigures& figures) { figures.packs_compacted += out.packs_compacted; });
  throw_if_stopped(turn);
}

void Node::local_scrub_locked(LocalTurn& turn) {
  throw_if_stopped(turn);
  if (turn.held || !turn.scrub_due || _scrub_credit < static_cast<double>(_options.store.extent_size)) return;
  enter_stage("scrub");
  const StageTime paid(turn.busy ? &_background : nullptr, pass_time(), least_stage);
  auto& out = turn.stages;
  out.scrub_ran = true;
  const auto started = pass_time().now();
  out.scrub = _data->scrub_step(static_cast<uint64_t>(_scrub_credit), 64, local_yield(turn, 2));
  store::log_slow_stage(_logger, pass_time(), "scrub", started, "bytes=" + std::to_string(out.scrub.bytes) + " objects=" + std::to_string(out.scrub.objects));
  if (out.scrub.bytes) _scrub_credit = std::max(0.0, _scrub_credit - static_cast<double>(out.scrub.bytes));
  const bool finished = !out.scrub.yielded && out.scrub.complete;
  // Macha's lines (maintenance.cpp:1176-1195 at 98b816d).
  if (out.scrub.yielded) _logger.trace("maintenance: scrub yielded to foreground I/O");
  if (finished) {
    _scrub_credit = 0.0;
    _scrub_due_unix_ms = turn.wall_ms + static_cast<uint64_t>(std::max<int64_t>(1, _options.maintenance.scrub_interval.count()));
    persist_scrub_due();
    _logger.trace("maintenance: scrub pass complete; next campaign scheduled");
  }
  note_local([&, due = _scrub_due_unix_ms](LocalFigures& figures) {
    figures.scrub_objects += out.scrub.objects;
    figures.scrub_bytes += out.scrub.bytes;
    figures.scrub_campaigns += finished ? 1 : 0;
    figures.scrub_due_unix_ms = due;
  });
  throw_if_stopped(turn);
}

void Node::ledger_verify_locked(LocalTurn& turn) {
  throw_if_stopped(turn);
  if (turn.now < _verify_due) return;
  const double since = _verify_at ? std::max(0.0, std::chrono::duration<double>(turn.now - *_verify_at).count()) : 1.0;
  _verify_at = turn.now;
  _verify_credit = turn.forced ? 65536.0 : ledger_verify_credit(_verify_credit, since, turn.busy, _repair->promised());
  const auto directories = static_cast<size_t>(_verify_credit);
  if (!directories) return;
  _verify_credit -= static_cast<double>(directories);
  enter_stage("ledger-verify");
  const StageTime paid(turn.busy ? &_background : nullptr, pass_time(), {});
  auto& out = turn.stages;
  out.verify_ran = true;
  const auto data = _data->verify_step(directories);
  const auto control = _control->verify_step(directories);
  out.verify.directories = data.directories + control.directories;
  out.verify.recorded = data.recorded + control.recorded;
  out.verify.lost = data.lost + control.lost;
  out.verify.complete = data.complete && control.complete;
  auto& observations = _context.observations();
  observations.add("ledger.verify.directories", directories);
  observations.add("ledger.verify.recorded", out.verify.recorded);
  observations.add("ledger.verify.lost", out.verify.lost);
  if (out.verify.complete) {
    _verify_due = turn.now + std::chrono::hours(24);
    _verify_at.reset();
    _logger.info("storage held ledgers verified against the disk");
  }
  note_local([&](LocalFigures& figures) {
    figures.verify_directories += directories;
    figures.verify_recorded += out.verify.recorded;
    figures.verify_lost += out.verify.lost;
    figures.verify_passes += out.verify.complete ? 1 : 0;
  });
  throw_if_stopped(turn);
}

LocalStages Node::local_stages_locked(bool forced, std::stop_token stop) {
  LocalTurnOptions options;
  options.stop = stop;
  auto turn = begin_local_locked(forced, options, _context.events().total());
  try {
    local_rebalance_locked(turn);
    retention_compact_locked(turn);
    head_repair_locked(turn);
    history_truncate_locked(turn);
    compact_packs_locked(turn);
    local_scrub_locked(turn);
    ledger_verify_locked(turn);
  } catch (const contract::MaintenanceStopping&) {
    throw;
  } catch (const std::exception& error) {
    _logger.debug(std::string("local maintenance: ") + error.what());
  }
  note_local([&](LocalFigures& figures) {
    figures.share_per_mille = static_cast<uint64_t>(std::lround(_repair->promised() * 1000.0));
    figures.beside_users_us = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(_background.spent()).count());
  });
  return std::move(turn.stages);
}

LocalStages Node::run_local_stages(std::stop_token stop) {
  dannan::contract::Lock lock(_maintenance_mutex);
  if (!_repair) return {};
  return local_stages_locked(false, stop);
}

MaintenanceEvents Node::maintenance_events() const noexcept {
  const auto& events = _context.events();
  return {events.count(_storage_event), events.count(_metadata_event), events.count(dannan::status::NodeEvents::membership), events.count(_claims_event)};
}

LocalTurn Node::begin_local_stages(const LocalTurnOptions& options) {
  dannan::contract::Lock lock(_maintenance_mutex);
  if (!_repair) return {};
  return begin_local_locked(false, options, maintenance_events().total());
}

std::optional<dannan::contract::TimePoint> Node::local_due() {
  dannan::contract::Lock lock(_maintenance_mutex);
  if (!_repair) return std::nullopt;
  const auto now = pass_time().now();
  const double extent = static_cast<double>(_options.store.extent_size);
  std::optional<dannan::contract::TimePoint> due;
  const auto earliest = [&](dannan::contract::TimePoint at) { due = due ? std::min(*due, at) : at; };
  // The time to earn `credit` up to an extent at `rate`, as Macha's credit deadlines.
  const auto when_earned = [&](double credit, double rate) {
    if (rate <= 0.0 || credit >= extent) return;
    const double seconds = (extent - credit) / rate;
    if (std::isfinite(seconds) && seconds > 0.0)
      earliest(now + std::chrono::duration_cast<dannan::contract::TimePoint::duration>(std::chrono::duration<double>(seconds)));
  };
  // Macha's scrub (maintenance.cpp:1306-1321 at main): its credit while a campaign is due,
  // else the campaign's date on the wall clock, carried onto the pass's clock.
  const auto& policy = _options.maintenance;
  const auto wall_ms = pass_wall().unix_ms();
  if (_scrub_due_unix_ms <= wall_ms) {
    if (policy.scrub_fraction > 0.0) when_earned(_scrub_credit, _local_rate * policy.scrub_fraction);
  } else {
    earliest(now + std::chrono::milliseconds(_scrub_due_unix_ms - wall_ms));
  }
  // Rebalance's credit (:1366), unless it rests until an event.
  if (!_local_quiescent_events) when_earned(_local_credit, _local_rate);
  // Held: once the share has paid for a turn, and no sooner than a step on.
  if (_local_held)
    earliest(now + std::chrono::duration_cast<dannan::contract::TimePoint::duration>(std::max<contract::TimeBudget::Duration>(
                       std::min<contract::TimeBudget::Duration>(_background.wait(), std::chrono::hours(1)), least_stage)));
  return due;
}

void Node::local_rebalance(LocalTurn& turn) {
  dannan::contract::Lock lock(_maintenance_mutex);
  if (_repair) local_rebalance_locked(turn);
}

void Node::retention_compact(LocalTurn& turn) {
  dannan::contract::Lock lock(_maintenance_mutex);
  if (_repair) retention_compact_locked(turn);
}

void Node::compact_packs(LocalTurn& turn) {
  dannan::contract::Lock lock(_maintenance_mutex);
  if (_repair) compact_packs_locked(turn);
}

void Node::local_scrub(LocalTurn& turn) {
  dannan::contract::Lock lock(_maintenance_mutex);
  if (_repair) local_scrub_locked(turn);
}

void Node::ledger_verify(LocalTurn& turn) {
  dannan::contract::Lock lock(_maintenance_mutex);
  if (_repair) ledger_verify_locked(turn);
}

heads::HeadCheckReport Node::check_heads(const heads::HeadCheckOptions& options, std::stop_token stop) {
  dannan::contract::Lock checking(_head_check_mutex);
  if (!_head_checker) throw std::logic_error("the node is not running");
  return _head_checker->run(options, std::move(stop));
}

std::optional<heads::HeadChecker::Owner> Node::owners_state(const std::function<void()>& pause) {
  // An owner is asked under this lock alone, and unregistering one waits for it.
  dannan::contract::Lock maintenance(_maintenance_mutex);
  auto* provider = registered_provider();
  if (!provider) return std::nullopt;
  heads::HeadChecker::Owner out;
  out.domain = _options.domain.name;
  try {
    out.state = provider->inventory(pause);
    if (!out.state.complete) out.why = "the owner could not read all of its state";
  } catch (const contract::MaintenanceStopping&) {
    throw;
  } catch (const std::exception& error) {
    out.why = std::string("the owner could not say its state: ") + error.what();
  }
  return out;
}

MaintenanceReport Node::run_maintenance_once() {
  MaintenanceReport report;
  dannan::contract::Lock lock(_maintenance_mutex);
  if (!_repair) return report;
  {
    dannan::contract::Lock converging(_convergence_mutex);
    report.metadata = convergence_round_locked({}, true);
  }
  bool metadata_dirty = false;
  for (const auto& turn : report.metadata) {
    if (turn.unfounded) continue;
    metadata_dirty = metadata_dirty || turn.dirty;
    if (!turn.hold_pass) continue;
    report.gc_skipped = "metadata repair failed with no head to stand on: " + turn.why;
    return report;
  }
  (void)gc_pass_locked(true, report, {}, metadata_dirty);
  try {
    note_backlog_locked();
    report.repair = _repair->pass();
  } catch (const std::exception& error) {
    _logger.debug(std::string("repair pass: ") + error.what());
  }
  report.local = local_stages_locked(true, {});
  return report;
}

void Node::maintenance_loop(std::stop_token stop) {
  const auto& time = pass_time();
  const auto interval = std::max(_options.maintenance.interval, std::chrono::milliseconds(1));
  const auto gc_interval = std::max(_options.maintenance.gc_interval, interval);
  auto next_repair = time.now();
  auto next_gc = next_repair;
  while (!stop.stop_requested()) {
    const auto now = time.now();
    bool hold_pass = false;
    {
      dannan::contract::Lock lock(_maintenance_mutex);
      _maintenance_kicked.store(false, std::memory_order_release);
      // Convergence runs on its own thread: what this pass may do rests on its last round.
      const auto heads = convergence_state();
      hold_pass = heads.hold_pass;
      const bool metadata_dirty = heads.dirty;
      uint64_t generations = 0;
      if (_spaces)
        for (auto* exchange : _spaces->exchanges()) generations += exchange->space().replica().committed_generation();
      // An event or a generation move since the last pass starts the sweep's quiet window.
      _gates->observe(now, _context.events().total(), generations);
      if (hold_pass) {
        // Recovery required, or no head yet: nothing that depends on the head proceeds.
      } else if (now >= next_gc) {
        MaintenanceReport report;
        try {
          next_gc = now + (gc_pass_locked(false, report, stop, metadata_dirty) ? gc_interval : interval);
        } catch (const contract::MaintenanceStopping&) {
          return;
        }
      }
      if (!hold_pass && now >= next_repair) {
        // The inventory the survey and repair read follows the owner's generation in the
        // pass that sees it move, whether or not the collector's sweep is due (Macha's
        // maintenance.cpp:611-627 at f0597a4): a new reference must not wait out the
        // collector's rest. Held back while metadata is not ready for it, never the first.
        if (reachability_present_locked()) {
          ensure_collector_locked();
          try {
            const auto step = _collector->inventory_step(
                [&stop] {
                  if (stop.stop_requested()) throw contract::MaintenanceStopping{};
                },
                !metadata_dirty);
            if (step.rebuilt) {
              // Never swept in the pass that built it, and the sweep is due again after
              // its quiet window: what is referenced has changed.
              if (_gates) _gates->rebuilt_inventory(time.now());
              next_gc = std::min(next_gc, now + interval);
              dannan::contract::Lock figures(_gc_figures_mutex);
              ++_gc_figures.inventories;
            }
          } catch (const contract::MaintenanceStopping&) {
            return;
          } catch (const std::exception& error) {
            _logger.debug(std::string("inventory: the reachability provider could not answer: ") + error.what());
          }
        }
        try {
          note_backlog_locked();
          const auto asked = time.now();
          const bool beside = higher_class_active();
          earn_background(asked, beside);
          // Its own turn and the local stages' still to come; 0: another group's, so a survey alone.
          const bool turn = _turns.take(contract::BackgroundGroup::repair, asked, beside, _background.open());
          (void)_repair->pass(stop, turn ? 2 : 0);
        } catch (const store::MaintenanceStopping&) {
          // Asked to stop inside a long walk: the loop's condition ends it.
          return;
        } catch (const std::exception& error) {
          _logger.debug(std::string("repair pass: ") + error.what());
        }
        try {
          (void)local_stages_locked(false, stop);
        } catch (const contract::MaintenanceStopping&) {
          return;
        }
        next_repair = now + interval;
      }
    }
    // Waits in real time for at most an interval, then reads the node's time
    // again: a stepped clock moved meanwhile is seen within an interval.
    const auto after = time.now();
    const auto due = hold_pass ? after + interval : std::min(next_gc, next_repair);
    if (due <= after) continue;
    const auto wait = std::min(std::chrono::duration_cast<std::chrono::milliseconds>(due - after) + std::chrono::milliseconds(1), interval);
    std::unique_lock lock(_maintenance_wait);
    _maintenance_wake.wait_for(lock, stop, wait, [this] { return _maintenance_kicked.load(std::memory_order_acquire); });
  }
}

void Node::stop_maintenance() {
  _convergence.request_stop();
  _maintenance.request_stop();
  _convergence_wake.notify_all();
  _maintenance_wake.notify_all();
  if (_convergence.joinable()) _convergence.join();
  if (_maintenance.joinable()) _maintenance.join();
}

// Every figure is under "dagda.":
//   context_version; domain, domain.name, domain.role;
//   restored.marks (restores found of the state directory, not cleared);
//   keys.domain.seals, keys.node_local.seals (seals under each root key since the node opened);
//   agree.<space>.state (working, recovering, unfounded, unknown) and .why (what an operator does
//   about it), for each space served to space_founding();
//   storage.used, storage.limit, storage.backends_online, storage.degraded,
//   storage.barriers (the DATA pool); storage.disk.<n>.path, .state (online, offline), .why (why it
//   is offline, else empty) and .since_unix_ms (since when it has been so, as this process saw it),
//   for each configured disk, from 0 in the order configured; control.used, control.limit;
//   data_store.loose_reaffirmation_fast_paths,
//   data_store.loose_reaffirmation_full_validations,
//   data_store.presence_index_entries, data_store.pack_recovery_truncated_tails,
//   data_store.pack_recovery_skipped_regions, data_store.pack_recovery_skipped_bytes;
//   cache.enabled, cache.blocks, cache.capacity_bytes, cache.used_bytes, cache.hits,
//   cache.misses, cache.evictions;
//   activity.foreground_idle_ms, activity.loader_idle_ms;
//   references.entries, references.extents;
//   repair.passes, repair.copies_pushed, repair.copies_pulled,
//   repair.local_drops, repair.bytes, repair.unsourceable,
//   repair.local_unreadable, repair.push_examined, repair.pull_examined,
//   repair.push_phase_complete, repair.unsourceable_sample (ids, comma-separated),
//   repair.estimated_network_bps, repair.last_credit_bytes, repair.paced_by (the
//   RepairPacedBy bits at the last gate); repair.gate.ran, repair.gate.share,
//   repair.gate.quiescent, repair.gate.credit, repair.gate.last;
//   repair.pulls_listed, repair.pulls_due, repair.owing (why repair has more to
//   do), repair.claim_walk.data_per_mille, repair.claim_walk.control_per_mille;
//   maintenance.automatic; maintenance.rebalance_objects,
//   maintenance.rebalance_bytes, maintenance.retention_compactions,
//   maintenance.packs_compacted, maintenance.scrub_objects,
//   maintenance.scrub_bytes, maintenance.scrub_campaigns,
//   maintenance.scrub_due_unix_ms, maintenance.verify_directories,
//   maintenance.verify_recorded, maintenance.verify_lost,
//   maintenance.verify_passes, maintenance.heads_repaired,
//   maintenance.history_truncations; maintenance.share_per_mille (background work's
//   share beside a user) and maintenance.beside_users_us (the time it has taken there);
//   heads.spaces, heads.unfounded (the spaces nobody has founded yet, each as
//   <name>:waiting or <name>:refused, comma-separated); and for each space under heads.<name>.: generation, history_records,
//   history_file_bytes, history_resident_payload_bytes, historical_requests,
//   historical_reconstructions, historical_deltas_applied,
//   materialization_cache_hits, _misses, _evictions, _entries, _bytes, _limit_bytes,
//   accepted_head_persistence_writes, _bytes, _failures; head_holders,
//   head_holders_present, heads_set_aside; converged_short, converged_short_last (reads cut
//   short by their time point, or served this node's own head, and what the last one left);
//   reconciliations, conflicts_created,
//   conflicts_superseded; mutations, mutation_retention_ms_total, _max,
//   mutation_publish_ms_total, _max; claims_owed_commits, claims_owed_bytes,
//   claims_left_to_walk; availability, write_available, stable, replicas, replicas_online,
//   write_replicas_required, observed_unix_ms; history_transfers,
//   history_entries_submitted, history_peak_in_flight; announcements; head_offers_deferred; convergence.events_received,
//   .runs_scheduled, .runs_completed, .requested_epoch, .completed_epoch,
//   .latest_generation, .scheduled; restored_marks, restore_peers_compared (Heads::restored);
//   gc.provider (an owner's), gc.register_spaces (open here), gc.merges_past_bound
//   (the register spaces whose merges join more commits than one look for
//   their authors goes through, so a peer's garbage waits there), gc.values_unsaid
//   (<name>:<key> of each declared space holding a value that cannot say all it
//   references, so nothing it claimed is released), gc.grace_ms, gc.passes, gc.skipped
//   (the collector not running), gc.failures (the provider could not answer),
//   gc.inventories, gc.released_data, gc.released_control,
//   gc.removed_control, gc.examined, gc.reclaimed_bytes, gc.pruned, gc.state
//   (what the last pass came to, in words), gc.data_gate (open, or why
//   shut);
//   store.owed, store.owed_control; store.control_missing, .control_missing_basis (none, incomplete or
//   complete: the inventory the count rests on); store.claims_behind, .claims_no_store, .claims_unknown (members
//   that may lack this node's claims, by id), .claims_elsewhere, .claims_elsewhere_bound;
//   store.delete_records (deletes recorded until a listing covers them), .delete_records_past_grace,
//   .delete_records_oldest_ms (Unix ms; both as the collector's last whole look found them);
//   store.claims_unplaced (copies kept because their claim's space cannot be told), .claims_unplaced_bytes,
//   .claims_unplaced_oldest_ms (Unix ms), as the collector's last whole look found them;
//   prompt.queued, prompt.copies, prompt.failures, prompt.skipped_no_room,
//   prompt.dropped;
//   and with admission: admission.credit_used, admission.device_pressured,
//   admission.pressure_refusals, admission.capacity_bytes,
//   admission.foreground_reserve_bytes, admission.peak_used_bytes,
//   admission.foreground_admissions, admission.loader_admissions,
//   admission.speculative_admissions, admission.foreground_waits,
//   admission.loader_waits, admission.speculative_waits, admission.cancelled_waits,
//   admission.background_limit, admission.background_active,
//   admission.peak_background_active, admission.device_service_us,
//   admission.device_worst_us, admission.device_slowdown_percent,
//   admission.device_pressure_onsets, admission.no_progress_failures,
//   admission.data_in_flight, admission.control_in_flight.
void Node::publish_status() {
  if (!_data) return;
  auto& surface = _context.status();
  const auto put = [&](const std::string& name, dannan::status::Surface::Value value) { surface.publish("dagda." + name, std::move(value)); };
  put("context_version", u64(context_version));
  put("domain", domain::to_string(_options.domain.id));
  put("domain.name", _options.domain.name);
  put("domain.role", std::string(domain::role_name(_options.domain.role)));

  put("storage.used", u64(_data->used()));
  put("storage.limit", u64(_data->limit()));
  put("storage.backends_online", u64(_data->online_backends()));
  put("storage.degraded", _data->degraded());
  put("storage.barriers", u64(_data->physical_barriers()));
  const auto disks = _data->backend_states();
  for (size_t at = 0; at < disks.size(); ++at) {
    const auto disk = "storage.disk." + std::to_string(at);
    put(disk + ".path", disks[at].path.string());
    put(disk + ".state", std::string(disks[at].online ? "online" : "offline"));
    put(disk + ".why", disks[at].why);
    put(disk + ".since_unix_ms", u64(disks[at].since_unix_ms));
  }
  {
    // Those a reload took out of the configuration are shown no more.
    dannan::contract::Lock lock(_shown_mutex);
    for (size_t at = disks.size(); at < _disks_shown; ++at)
      for (const auto* field : {".path", ".state", ".why", ".since_unix_ms"}) surface.withdraw("dagda.storage.disk." + std::to_string(at) + field);
    _disks_shown = disks.size();
  }
  // Empty when every class of work can hold an extent.
  put("store.memory_never_fits", store::memory_never_fits(_context.budget().stats(), _options.store.extent_size));
  if (_store) {
    const auto memory = _store->read_memory_diagnostics();
    put("store.reads_never_fit", u64(memory.never_fits));
    put("store.reads_timed_out_for_memory", u64(memory.timed_out));
  }
  put("control.used", u64(_control->used()));
  put("control.limit", u64(_control->limit()));

  put("restored.marks", u64(own_files().marks().size()));
  // Seals under each root key since the node opened (the nonce finding): a key takes about 2^32.
  if (_key) put("keys.domain.seals", u64(_key->seals()));
  if (_node_local) put("keys.node_local.seals", u64(_node_local->seals()));

  if (_space_founding) {
    dannan::contract::Lock lock(_shown_mutex);
    const auto states = _space_founding->states();
    for (const auto& [space, state] : states) {
      put("agree." + space + ".state", std::string(agree::space_state_name(state)));
      put("agree." + space + ".why", agree::space_state_why(state));
      _agree_shown.insert(space);
    }
    std::erase_if(_agree_shown, [&](const std::string& space) {
      if (states.contains(space)) return false;
      surface.withdraw("dagda.agree." + space + ".state");
      surface.withdraw("dagda.agree." + space + ".why");
      return true;
    });
  }

  if (_spaces) {
    const auto exchanges = _spaces->exchanges();
    put("heads.spaces", u64(exchanges.size()));
    std::string unfounded;
    for (const auto& name : convergence_state().unfounded) unfounded += (unfounded.empty() ? "" : ",") + name;
    put("heads.unfounded", unfounded);
    uint64_t advert_refused_spaces = 0;
    for (const auto* exchange_const : exchanges) {
      auto* exchange = const_cast<heads::Exchange*>(exchange_const);
      const auto head = [&](const std::string& name, dannan::status::Surface::Value value) { put("heads." + exchange->name() + "." + name, std::move(value)); };
      auto& space = exchange->space();
      const auto replica = space.replica().diagnostics();
      head("generation", u64(space.current_generation()));
      head("history_records", u64(replica.history_records));
      head("history_file_bytes", u64(replica.history_file_bytes));
      head("history_resident_payload_bytes", u64(replica.history_resident_payload_bytes));
      head("historical_requests", u64(replica.historical_requests));
      head("historical_reconstructions", u64(replica.historical_reconstructions));
      head("historical_deltas_applied", u64(replica.historical_deltas_applied));
      head("materialization_cache_hits", u64(replica.materialization_cache_hits));
      head("materialization_cache_misses", u64(replica.materialization_cache_misses));
      head("materialization_cache_evictions", u64(replica.materialization_cache_evictions));
      head("materialization_cache_entries", u64(replica.materialization_cache_entries));
      head("materialization_cache_bytes", u64(replica.materialization_cache_bytes));
      head("materialization_cache_limit_bytes", u64(replica.materialization_cache_limit_bytes));
      head("accepted_head_persistence_writes", u64(replica.accepted_head_persistence_writes));
      head("accepted_head_persistence_bytes", u64(replica.accepted_head_persistence_bytes));
      head("accepted_head_persistence_failures", u64(replica.accepted_head_persistence_failures));
      head("unknown_form_refused", u64(replica.unknown_form_refused));
      if (exchange->keeps_holders_table()) {
        // Keep-both's sweep: the members holding it back, and for how long (design section 5).
        const auto held = exchange->sweep_holding();
        std::string by;
        for (const auto& member : held.members) by += (by.empty() ? "" : ",") + dannan::identity::to_string(member);
        head("sweep_held_by", by);
        head("sweep_held_ms", u64(uint64_t(held.held_for.count())));
      }
      const auto status = exchange->status();
      head("head_holders", u64(status.head_holders));
      head("head_holders_present", u64(status.head_present));
      head("heads_set_aside", u64(space.set_aside_count()));
      head("converged_short", u64(space.converged_short()));
      head("converged_short_last", space.converged_short_last());
      head("restored_marks", u64(space.replica().own_files().marks().size()));
      head("restore_peers_compared", u64(exchange->peers_compared()));
      const auto reconciled = exchange->reconciliations();
      head("reconciliations", u64(reconciled.merges));
      head("conflicts_created", u64(reconciled.conflicts_created));
      head("conflicts_superseded", u64(reconciled.conflicts_superseded));
      const auto timing = space.mutation_timing();
      head("mutations", u64(timing.mutations));
      head("mutation_retention_ms_total", u64(timing.retention_ms_total));
      head("mutation_retention_ms_max", u64(timing.retention_ms_max));
      head("mutation_publish_ms_total", u64(timing.publish_ms_total));
      head("mutation_publish_ms_max", u64(timing.publish_ms_max));
      head("mutations_remade", u64(timing.remade));
      const auto owed = space.owed_backlog();
      head("claims_owed_commits", u64(owed.commits));
      head("claims_owed_bytes", u64(owed.claim_bytes));
      head("claims_left_to_walk", u64(owed.left));
      head("availability", std::string(heads::availability_name(status.availability)));
      head("write_available", status.write_available);
      head("stable", status.stable);
      head("replicas", u64(status.replicas));
      head("replicas_online", u64(status.replicas_online));
      head("write_replicas_required", u64(status.write_replicas_required));
      head("observed_unix_ms", u64(status.observed_unix_ms));
      head("adverts_refused", u64(status.adverts_refused));
      head("advert_refused_why", status.advert_refused_why);
      head("advert_warnings", u64(status.advert_warnings));
      if (status.adverts_refused > 0) ++advert_refused_spaces;
      const auto transfers = exchange->transfers();
      head("history_transfers", u64(transfers.transfers));
      head("history_entries_submitted", u64(transfers.entries_submitted));
      head("history_peak_in_flight", u64(transfers.peak_in_flight));
      head("announcements", u64(exchange->announcements()));
      head("head_offers_deferred", u64(exchange->offers_deferred()));
      const auto demand = exchange->demand();
      head("convergence.events_received", u64(demand.events_received));
      head("convergence.runs_scheduled", u64(demand.runs_scheduled));
      head("convergence.runs_completed", u64(demand.runs_completed));
      head("convergence.requested_epoch", u64(demand.requested_epoch));
      head("convergence.completed_epoch", u64(demand.completed_epoch));
      head("convergence.latest_generation", u64(demand.latest_generation));
      head("convergence.scheduled", demand.scheduled);
      // The owner's own counters, under names it chooses (a register space's stamp_ahead_ms).
      if (const auto& owner = space.spec().status)
        for (const auto& [name, value] : owner()) head(name, u64(value));
    }
    // The spaces whose peers do not see their generation: Dannan's cap on a node's adverts.
    put("heads.spaces_advert_refused", u64(advert_refused_spaces));
  }

  const auto data_store = _data->diagnostics();
  put("data_store.loose_reaffirmation_fast_paths", u64(data_store.loose_reaffirmation_fast_paths));
  put("data_store.loose_reaffirmation_full_validations", u64(data_store.loose_reaffirmation_full_validations));
  put("data_store.presence_index_entries", u64(data_store.presence_index_entries));
  put("data_store.pack_recovery_truncated_tails", u64(data_store.pack_recovery_truncated_tails));
  put("data_store.pack_recovery_skipped_regions", u64(data_store.pack_recovery_skipped_regions));
  put("data_store.pack_recovery_skipped_bytes", u64(data_store.pack_recovery_skipped_bytes));

  const auto cache = _cache->stats();
  put("cache.enabled", _cache->enabled());
  put("cache.blocks", u64(_cache->blocks()));
  put("cache.capacity_bytes", u64(_cache_max_blocks.load(std::memory_order_relaxed) * _options.store.extent_size));
  put("cache.used_bytes", u64(_cache->blocks() * _options.store.extent_size));
  put("cache.hits", u64(cache.hits));
  put("cache.misses", u64(cache.misses));
  put("cache.evictions", u64(cache.evictions));

  const auto totals = _references->totals();
  put("references.entries", u64(totals.entries));
  put("references.extents", u64(totals.extent_count));

  // What this node's writes, offers and claims still owe the nodes that were away.
  put("store.owed", u64(_store->owed_count()));
  put("store.owed_control", u64(_store->control_owed_count()));
  // The CONTROL objects this node should hold and does not, and whether every head could be read for the count.
  const auto control_missing = _repair->control_missing();
  put("store.control_missing", u64(control_missing.objects));
  put("store.control_missing_basis", std::string(basis_name(control_missing.basis)));
  // The members that may lack this node's claims, by id: walked, with no store, in no roster.
  const auto claims = _store->claims_owed();
  const auto named = [](const std::vector<dannan::identity::NodeId>& members) {
    std::string out;
    for (const auto& member : members) out += (out.empty() ? "" : ",") + dannan::identity::to_string(member);
    return out;
  };
  put("store.claims_behind", named(claims.behind));
  put("store.claims_no_store", named(claims.no_store));
  put("store.claims_unknown", named(claims.unknown));
  put("store.claims_elsewhere", u64(claims.elsewhere));
  put("store.claims_elsewhere_bound", u64(claims.elsewhere_bound));
  // One past the grace names a claim no listing here has covered in all that time.
  const auto deletes = _deletes ? _deletes->figures() : ledger::DeleteRecords::Figures{};
  put("store.delete_records", u64(_deletes ? _deletes->size() : 0));
  put("store.delete_records_past_grace", u64(deletes.past_grace));
  put("store.delete_records_oldest_ms", u64(deletes.oldest_unix_ms));
  const auto unplaced = _unplaced ? _unplaced->figures() : ledger::UnplacedClaims::Figures{};
  put("store.claims_unplaced", u64(unplaced.objects));
  put("store.claims_unplaced_bytes", u64(unplaced.bytes));
  put("store.claims_unplaced_oldest_ms", u64(unplaced.oldest_unix_ms));

  const auto repair = _store->repair_diagnostics();
  put("repair.passes", u64(repair.passes_completed));
  put("repair.copies_pushed", u64(repair.copies_pushed));
  put("repair.copies_pulled", u64(repair.copies_pulled));
  put("repair.local_drops", u64(repair.local_drops));
  put("repair.bytes", u64(repair.bytes_transferred));
  put("repair.unsourceable", u64(repair.pull_unsourceable));
  put("repair.local_unreadable", u64(repair.local_unreadable));
  put("repair.push_examined", u64(repair.push_examined));
  put("repair.pull_examined", u64(repair.pull_examined));
  put("repair.push_phase_complete", repair.push_phase_complete);
  put("repair.pulls_listed", u64(repair.pulls_listed));
  put("repair.pulls_due", u64(repair.pulls_due));
  std::string sample;
  for (const auto& id : repair.unsourceable_sample) sample += (sample.empty() ? "" : ",") + store::to_string(id);
  put("repair.unsourceable_sample", std::move(sample));
  put("repair.estimated_network_bps", u64(static_cast<uint64_t>(_store->estimated_network_bps())));
  const auto gates = _repair->gates();
  put("repair.gate.ran", u64(gates.ran));
  put("repair.gate.share", u64(gates.share));
  put("repair.gate.quiescent", u64(gates.quiescent));
  put("repair.gate.credit", u64(gates.credit));
  put("repair.gate.last", std::string(gates.last ? gate_name(*gates.last) : "none"));
  put("repair.owing", std::string(gates.owing ? owing_name(*gates.owing) : "none"));
  put("repair.claim_walk.data_per_mille", u64(gates.data_walk_per_mille));
  put("repair.claim_walk.control_per_mille", u64(gates.control_walk_per_mille));
  put("repair.last_credit_bytes", u64(gates.last_credit_bytes));
  put("repair.paced_by", u64(gates.paced_by));
  const auto idle_ms = [&](dannan::sched::WorkClass work) { return u64(static_cast<uint64_t>(std::max<int64_t>(0, _store->idle_for(work).count()))); };
  put("activity.foreground_idle_ms", idle_ms(dannan::sched::WorkClass::foreground));
  put("activity.loader_idle_ms", idle_ms(dannan::sched::WorkClass::loader));

  bool provider = false;
  {
    dannan::contract::Lock lock(_providers_mutex);
    provider = _providers.contains(_options.domain.id);
  }
  // The register spaces opened here, which feed the collector with or without an owner.
  const auto register_spaces = _register_spaces.snapshot().size();
  GcFigures gc;
  LocalFigures local;
  {
    dannan::contract::Lock lock(_gc_figures_mutex);
    gc = _gc_figures;
    local = _local_figures;
  }
  put("maintenance.automatic", _options.maintenance.automatic);
  put("maintenance.rebalance_objects", u64(local.rebalance_objects));
  put("maintenance.rebalance_bytes", u64(local.rebalance_bytes));
  put("maintenance.retention_compactions", u64(local.retention_compactions));
  put("maintenance.packs_compacted", u64(local.packs_compacted));
  put("maintenance.scrub_objects", u64(local.scrub_objects));
  put("maintenance.scrub_bytes", u64(local.scrub_bytes));
  put("maintenance.scrub_campaigns", u64(local.scrub_campaigns));
  put("maintenance.scrub_due_unix_ms", u64(local.scrub_due_unix_ms));
  put("maintenance.verify_directories", u64(local.verify_directories));
  put("maintenance.verify_recorded", u64(local.verify_recorded));
  put("maintenance.verify_lost", u64(local.verify_lost));
  put("maintenance.verify_passes", u64(local.verify_passes));
  put("maintenance.heads_repaired", u64(local.heads_repaired));
  put("maintenance.history_truncations", u64(local.history_truncations));
  put("maintenance.share_per_mille", u64(local.share_per_mille));
  put("maintenance.beside_users_us", u64(local.beside_users_us));
  put("gc.provider", provider);
  put("gc.register_spaces", u64(register_spaces));
  put("gc.merges_past_bound", gc.merges_past_bound);
  put("gc.values_unsaid", gc.values_unsaid);
  put("gc.grace_ms", u64(static_cast<uint64_t>(_options.garbage_grace.count())));
  put("gc.passes", u64(gc.passes));
  put("gc.skipped", u64(gc.skipped));
  put("gc.failures", u64(gc.failures));
  put("gc.inventories", u64(gc.inventories));
  put("gc.released_data", u64(gc.released_data));
  put("gc.released_control", u64(gc.released_control));
  put("gc.removed_control", u64(gc.removed_control));
  put("gc.examined", u64(gc.examined));
  put("gc.reclaimed_bytes", u64(gc.reclaimed_bytes));
  put("gc.pruned", u64(gc.pruned));
  put("gc.state", provider || register_spaces || gc.state != "not yet run" ? gc.state : claims_alone(_options.domain.id));
  put("gc.data_gate", gc.data_gate);

  const auto prompt = _store->prompt_replication_stats();
  put("prompt.queued", u64(prompt.queued));
  put("prompt.copies", u64(prompt.copies));
  put("prompt.failures", u64(prompt.failures));
  put("prompt.skipped_no_room", u64(prompt.skipped_no_room));
  put("prompt.dropped", u64(prompt.dropped));

  if (_credit) {
    const auto credit = _credit->stats();
    put("admission.credit_used", u64(credit.used_bytes));
    put("admission.device_pressured", credit.device_pressured);
    put("admission.pressure_refusals", u64(credit.pressure_refusals));
    put("admission.capacity_bytes", u64(credit.capacity_bytes));
    put("admission.foreground_reserve_bytes", u64(credit.foreground_reserve_bytes));
    put("admission.peak_used_bytes", u64(credit.peak_used_bytes));
    put("admission.foreground_admissions", u64(credit.foreground_admissions));
    put("admission.loader_admissions", u64(credit.loader_admissions));
    put("admission.speculative_admissions", u64(credit.speculative_admissions));
    put("admission.foreground_waits", u64(credit.foreground_waits));
    put("admission.loader_waits", u64(credit.loader_waits));
    put("admission.speculative_waits", u64(credit.speculative_waits));
    put("admission.cancelled_waits", u64(credit.cancelled_waits));
    put("admission.background_limit", u64(credit.background_limit));
    put("admission.background_active", u64(credit.background_active));
    put("admission.peak_background_active", u64(credit.peak_background_active));
    put("admission.device_service_us", u64(credit.device_service_us));
    put("admission.device_worst_us", u64(credit.device_worst_us));
    put("admission.device_slowdown_percent", u64(credit.device_slowdown_percent));
    put("admission.device_pressure_onsets", u64(credit.device_pressure_onsets));
    put("admission.no_progress_failures", u64(credit.no_progress_failures));
  }
  if (_io) {
    const auto io = _io->stats();
    put("admission.data_in_flight", u64(io.data_in_flight));
    put("admission.control_in_flight", u64(io.control_in_flight));
  }
}

}  // namespace dagda
