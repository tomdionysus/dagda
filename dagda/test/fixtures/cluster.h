//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// An in-process cluster of Dagda nodes on Dannan's node: each a
// dannan::Node on loopback with a dagda::Node on it, which opens its state,
// DATA pool, control store, cache, claims, storage server and distributed
// store (step 7a; before it this fixture assembled them by hand). What
// Macha's StoreBench and StorageClusterNode were
// (tests/test_backend_support.hpp, develop 5a06d3c), on real Dannan nodes
// rather than a fake transport: a test interposes on a node's requests (to
// hold, refuse or count them) in front of its storage server, through the
// node's `front`.

#include <gtest/gtest.h>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "dagda/context.h"
#include "dagda/contract/reachability.h"
#include "dagda/domain/storage_key.h"
#include "dagda/domain/wrap.h"
#include "dagda/ledger/retention.h"
#include "dagda/ledger/retention_ledger.h"
#include "dagda/node.h"
#include "dagda/store/availability.h"
#include "dagda/store/control_store.h"
#include "dagda/store/data_work.h"
#include "dagda/store/distributed_store.h"
#include "dagda/store/messages.h"
#include "dagda/store/persistent_cache.h"
#include "dagda/store/placement.h"
#include "dagda/store/repair.h"
#include "dagda/store/storage_pool.h"
#include "dagda/store/storage_server.h"
#include "dagda/test/fixtures/checked_context.h"
#include "dagda/test/fixtures/crypto.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/root.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/identity/argon2.h"
#include "dannan/identity/certificate.h"
#include "dannan/identity/cluster_key.h"
#include "dannan/identity/key_custody.h"
#include "dannan/identity/node_identity.h"
#include "dannan/identity/secure_memory.h"
#include "dannan/identity/signing.h"
#include "dannan/node.h"
#include "dannan/supervise/startup.h"
#include "dannan/test/fixtures/ports.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::test {

// A node's injected clock as its Dannan node sees it: the same time, looked at every `poll`
// of real time while waiting rather than TimeSource's 5 ms. Every wait a node arms on a stepped
// clock (a call's watchdog, a liveness probe, a timer) wakes at that rate to look again; at
// 5 ms, thousands of a node's calls on a frozen clock flood the io threads both nodes share,
// and on one loaded core under TSan the peer's real-clock liveness gives up and closes the
// routes, a put then waiting minutes behind the churn (the 0.4.0 hunt, 2026-11-20: 1480 of
// 4097 refusals at 150 s, 1789 at 300 s). Steps still go through the test's SteppedTime; one
// is seen within `poll`. Dannan's next release takes the poll on SteppedTime itself.
class CoarseTime final : public dannan::contract::TimeSource {
 public:
  CoarseTime(const dannan::contract::TimeSource& inner, std::chrono::milliseconds poll) : _inner(inner), _poll(poll) {}
  dannan::contract::TimePoint now() const noexcept override { return _inner.now(); }
  std::chrono::milliseconds wake_within(std::chrono::milliseconds remaining) const noexcept override { return std::min(remaining, _poll); }

 private:
  const dannan::contract::TimeSource& _inner;
  const std::chrono::milliseconds _poll;
};

// The io context every node of a cluster runs on, on four threads.
struct ClusterIo {
  boost::asio::io_context context;
  boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work{context.get_executor()};
  std::vector<std::thread> threads;
  ClusterIo() {
    for (int i = 0; i < 4; ++i) threads.emplace_back([this] { context.run(); });
  }
  ~ClusterIo() {
    work.reset();
    context.stop();
    for (auto& thread : threads) thread.join();
  }
  ClusterIo(const ClusterIo&) = delete;
  ClusterIo& operator=(const ClusterIo&) = delete;
};

// What one node runs with. Macha's test defaults where it had them: a 64 MiB
// backend, loose objects only, a short durability window so a batched
// barrier does not dominate a case.
struct ClusterNodeOptions {
  uint64_t limit = 64ULL * 1024 * 1024;
  bool hosts_extents = true;
  // A DATA backend configured though the node hosts no extents: a node that
  // stopped hosting keeps its disk, and drains it through repair.
  bool keeps_backend = false;
  bool packed = false;
  size_t pack_target_size = 0;
  // The largest object packed; with none, the pack target (everything packs).
  size_t pack_threshold = 0;
  // More DATA backends beside the node's first, by path; a case adds one to
  // what a restart opens.
  std::vector<std::filesystem::path> more_backends;
  // Each backend's directory made before the node opens, as an operator mounts its
  // disks; off for a case about a disk not mounted.
  bool create_backends = true;
  std::chrono::milliseconds durability_window{20};
  std::string failure_domain;
  store::CacheOptions cache;
  // NodeOptions::claims_sync, for a case whose state device fails.
  ledger::JournalSync claims_sync = ledger::sync_journal_file;
  // NodeOptions::file_identity, for a case whose state comes back with its birth times.
  heads::FileIdentityReader file_identity = heads::host_file_identity;
  store::DistributedStoreOptions store;
  // StorageServerOptions::serve_timing, for the harness's trace.
  std::function<void(std::string_view event)> serve_timing;
  // The node's admission (Macha's data_inflight_bytes and its reserve, its
  // background concurrency and no-progress deadline), and its device
  // reserve; with `admission` off it admits everything.
  bool admission = true;
  uint64_t data_inflight_bytes = 128ULL * 1024 * 1024;
  uint64_t foreground_reserve_bytes = 32ULL * 1024 * 1024;
  uint64_t background_concurrency = 4;
  std::chrono::milliseconds no_progress{std::chrono::seconds(30)};
  store::IoReserveOptions io;
  bool device_reserve = true;
  // What counts as a slow DATA device to the admission's pressure gate (Macha's
  // dht.io_pressure_*); a zero slowdown_percent turns the gate off, for a case about
  // something else on a machine whose device runs slow (a sanitizer's).
  store::DiskServiceThresholds device_pressure{};
  std::chrono::milliseconds admission_wait{std::chrono::seconds(10)};
  // How long a served DATA request, and repair's store of what a fetch brought, wait for
  // admission (StorageServerOptions::data_wait).
  std::chrono::milliseconds data_wait{std::chrono::seconds(120)};
  // The cadences, quick so a case converges fast; the harness sets a deployment's.
  std::chrono::milliseconds heartbeat{100};
  std::chrono::milliseconds telemetry_interval{200};
  std::chrono::milliseconds status_interval{200};
  std::chrono::milliseconds refresh_interval{500};
  // The survey's and repair's, with each trie question bounded short.
  store::AvailabilityOptions availability{std::chrono::milliseconds(5000)};
  store::RepairOptions repair = [] {
    store::RepairOptions out;
    out.cpu = {};
    return out;
  }();
  // The node's maintenance (step 7b). Off here unless a case turns it on:
  // the cases drive their passes through run_maintenance_once(), so each
  // pass happens where the case says.
  dagda::MaintenanceOptions maintenance = [] {
    dagda::MaintenanceOptions out;
    out.automatic = false;
    // Real CPU has no place in a pass a case steps: a case that wants the
    // pacing supplies a source.
    out.cpu = {};
    return out;
  }();
  // The node's one ledger cache, when a case wants it other than the node's
  // default: a small one makes every lookup read its nodes from the device.
  std::optional<uint64_t> ledger_cache_bytes;
  // The node's domain's wait, and the clock the node dates its files and
  // sightings by (a stepped one, for a case that waits out a grace).
  std::chrono::milliseconds garbage_grace{std::chrono::hours(24 * 30)};
  const dannan::contract::WallClock* wall = nullptr;
  // The files its stores write through, when a case wants one refused.
  store::LocalStoreFiles* store_files = nullptr;
  // The Dannan node's wall clock, when a case wants it stepped: what it forgets an unheard
  // node by.
  const dannan::contract::WallClock* network_wall = nullptr;
  // Step 7a's node cases: a node with no key custody (refused), and another
  // node's Dagda state or DATA backend in place of this node's own.
  bool custody = true;
  // Off: the node runs Dannan alone, with no Dagda node on it (hosts_extents off too, for
  // Cluster::converged).
  bool dagda = true;
  // The node in two parts: a case calls open_store() once the Dannan node runs.
  bool open_later = false;
  std::filesystem::path state{};
  std::filesystem::path data{};
  // The node's open and stop stages, as dagda::Node reports them.
  std::function<void(std::string_view)> trace;
  // Macha's startup stages, as dagda::Node tells them (NodeOptions::startup_stage).
  std::function<void(std::string_view)> startup_stage;
  // The owner's startup progress, handed to the node when given.
  dannan::supervise::StartupProgress* startup_progress = nullptr;
  // The control store's, and the node's time (a stepped one, for a case that
  // moves a durability window or an activity clock by hand).
  store::ControlStoreOptions control;
  const dannan::contract::TimeSource* time = nullptr;
  // The head spaces: the node's off switch and the spaces its readiness waits on.
  bool heads = true;
  std::vector<heads::SpaceSpec> spaces;
  // What they exchange under. The dead_after the cluster runs on goes in by itself.
  heads::ExchangeOptions exchange;
  // The lease keeper's absence window and rank step: a case about a takeover makes the
  // window short.
  lease::LeaseOptions leases;
  // The times an act of founding keeps.
  agree::SpaceFoundingOptions founding;
  // A node other machines reach (the harness's two-machine workloads): the address it
  // listens on and advertises (none: loopback), its port (0: a free one), and nodes of
  // the same cluster in other processes to bootstrap from, beside this process's.
  std::string host;
  uint16_t port = 0;
  std::vector<dannan::net::Endpoint> seeds;
  // Dannan's agreement genesis (NodeConfig::agreement_genesis): the members that serve a slot no
  // acceptor has recorded. None, as Dannan's default: the node's Agreement founds and changes
  // nothing. Cluster::found_agreement() sets it to every node's id before the start.
  std::vector<dannan::identity::NodeId> agreement_genesis;
  // The last word on the Dannan node's configuration, for a case about the network under the
  // store (a node that takes no connections, a relay).
  std::function<void(dannan::NodeConfig&)> configure;
};

// Answers a request in the server's place when it returns a value; nothing
// lets the server answer. It may block (a held peer) or count.
using Interpose = std::function<std::optional<dannan::net::Handled>(dannan::net::MessageType, const dannan::membership::NodeRecord& peer,
                                                                    const dannan::net::Message& request)>;

class Cluster;

// One node. Its directories, port, node id, key custody and certificate
// outlive restarts; its process (the durability epoch) does not. Each node
// has custody (a passphrase, light Argon2id costs: the tests prove the
// shape) and a certificate the cluster's CA issued over its custody key, as
// Dannan's node tests make them; it keeps the cluster key too
// (use_cluster_key), as a v1 cluster does while it moves.
class ClusterNode {
 public:
  ClusterNode(Cluster& cluster, std::string name, ClusterNodeOptions options);
  ~ClusterNode() { stop(); }
  ClusterNode(const ClusterNode&) = delete;
  ClusterNode& operator=(const ClusterNode&) = delete;

  // Builds the Dannan node and the Dagda node on it, then starts the Dannan
  // node, which bootstraps from every other node's port. A Dagda node that
  // is refused leaves nothing running and the refusal is rethrown.
  void start();
  // As start(), but the Dannan node is left unstarted.
  void open();
  // Stops the Dagda node (its stores close in order), then the Dannan node,
  // as a process exiting cleanly would.
  void stop();
  void restart() {
    stop();
    start();
  }
  bool running() const { return _node != nullptr; }

  dannan::Node& node() { return *_node; }
  dannan::Context& context() { return _node->context(); }
  // What the Dagda node was given: context(), its calls checked against their types' wire rules.
  CheckedContext& checked_context() { return *_checked; }
  dagda::Node& dagda_node() { return *_dagda; }
  dagda::Context& api() { return _dagda->context(); }
  dannan::identity::NodeId id() const { return _id; }
  // The id this node starts with, made now if it has none yet: the same id start() takes.
  dannan::identity::NodeId founding_id();
  uint16_t port() const { return _port; }
  // The address it listens on and advertises.
  std::string host() const { return _options.host.empty() ? "127.0.0.1" : _options.host; }
  const std::string& name() const { return _name; }
  store::DistributedStore& store() { return _dagda->store(); }
  store::StorageServer& server() { return _dagda->server(); }
  store::StoragePool& data() { return _dagda->data(); }
  store::LocalStore& control() { return _dagda->control(); }
  store::PersistentBlockCache& cache() { return _dagda->cache(); }
  ledger::RetentionStore& claims() { return _dagda->claims(); }
  // Null when the node runs without admission.
  store::DataResourceArbiter* credit() { return _dagda->credit(); }
  store::IoReserve* io() { return _dagda->io(); }
  ledger::RetentionLedger& ledger() { return _dagda->ledger(); }
  store::AvailabilityService& availability() { return _dagda->availability(); }
  store::Repair& repair() { return _dagda->repair(); }
  // One GC pass and one repair pass, as the node's maintenance thread runs
  // them.
  dagda::MaintenanceReport run_maintenance_once() { return _dagda->run_maintenance_once(); }
  // Publishes the inventory `provider` answers now, through the node's
  // registered provider, as the node's collector would: what the survey and
  // repair take as referenced.
  void publish_inventory(contract::ReachabilityProvider& provider) {
    _dagda->register_reachability(domain::domain_v1, provider);
    _dagda->publish_inventory();
    _dagda->unregister_reachability(domain::domain_v1);
  }
  void add_backend(const std::filesystem::path& path) { _options.more_backends.push_back(path); }
  std::filesystem::path backend() const { return _options.data.empty() ? _dir / "data" : _options.data; }
  std::filesystem::path state() const { return _options.state.empty() ? _dir / "state" : _options.state; }
  ClusterNodeOptions& options() { return _options; }
  // The dagda::NodeOptions this node is opened with.
  dagda::NodeOptions node_options();
  // What the node logged, every level.
  RecordingSink& log() { return *_sink; }
  // The node's keys from its custody (step 6): its wrap key, advertised by digest on
  // its record at start, and its node-local domain key.
  const domain::WrapKey& wrap_key() const { return _dagda->wrap_key(); }
  domain::StorageKey node_local_key() { return domain::StorageKey::require_node_local(context().identity()); }

  // Requests of the store's types this node was asked, and the hook in
  // front of its server.
  size_t calls_of(dannan::net::MessageType type) const {
    dannan::contract::Lock lock(_mutex);
    const auto found = _calls.find(type);
    return found == _calls.end() ? 0 : found->second;
  }
  // The classes requests of `type` arrived in.
  std::set<dannan::sched::FrameType> frames_of(dannan::net::MessageType type) const {
    dannan::contract::Lock lock(_mutex);
    const auto found = _frames.find(type);
    return found == _frames.end() ? std::set<dannan::sched::FrameType>{} : found->second;
  }
  void interpose(Interpose hook) {
    dannan::contract::Lock lock(_mutex);
    _interpose = std::move(hook);
  }

 private:
  Cluster& _cluster;
  const std::string _name;
  ClusterNodeOptions _options;
  const std::filesystem::path _dir;
  const uint16_t _port;
  dannan::identity::NodeId _id;
  std::shared_ptr<RecordingSink> _sink = std::make_shared<RecordingSink>();
  // The node's clock as its Dannan node sees it; outlives the node.
  std::unique_ptr<CoarseTime> _coarse;
  std::unique_ptr<dannan::Node> _node;
  std::unique_ptr<CheckedContext> _checked;
  std::unique_ptr<dagda::Node> _dagda;
  mutable dannan::contract::Mutex _mutex;
  std::map<dannan::net::MessageType, size_t> _calls DANNAN_GUARDED_BY(_mutex);
  std::map<dannan::net::MessageType, std::set<dannan::sched::FrameType>> _frames DANNAN_GUARDED_BY(_mutex);
  Interpose _interpose DANNAN_GUARDED_BY(_mutex);
};

// Nodes on one io context under one temporary directory, with one cluster
// key and one CA. Heartbeats are short, so a stopped node is dead to the
// others within dead_after.
class Cluster {
 public:
  explicit Cluster(std::chrono::milliseconds dead_after = std::chrono::milliseconds(1500))
      : _temp(std::in_place),
        _root(_temp->path()),
        _key(written_key(_ports.files(), _root)),
        _ca(dannan::identity::CertificateAuthority::create("dagda test cluster", _ports.wall().unix_ms() - 60000)),
        _dead_after(dead_after) {}
  // Over `kept`, made if missing and never removed: what one process wrote, another
  // opens again (the harness's recovery workload). The cluster key and the storage key
  // are the same in every cluster, so a node reopens what its earlier self wrote. Its CA
  // is kept there too (`ca.key`, `ca.pem`), so a process given a copy of those two files,
  // on this machine or another, runs nodes of the same cluster.
  Cluster(std::filesystem::path kept, std::chrono::milliseconds dead_after)
      : _root(std::move(kept)), _key(written_key(_ports.files(), _root)), _ca(kept_ca(_ports.wall(), _root)), _dead_after(dead_after) {}
  ~Cluster() {
    // Every node stops before the io context it runs on.
    for (auto& node : _nodes) node->stop();
  }

  // Added, not started.
  ClusterNode& add(std::string name, ClusterNodeOptions options = {}) {
    _nodes.push_back(std::make_unique<ClusterNode>(*this, std::move(name), std::move(options)));
    return *_nodes.back();
  }
  // Added and started, each in order.
  void start_all() {
    for (auto& node : _nodes)
      if (!node->running()) node->start();
  }
  // Every node added so far takes them all as its agreement genesis, so a hosted system's
  // Agreement can found its spaces; called before they start.
  void found_agreement() {
    std::vector<dannan::identity::NodeId> genesis;
    for (auto& node : _nodes) genesis.push_back(node->founding_id());
    for (auto& node : _nodes) node->options().agreement_genesis = genesis;
  }
  std::vector<std::unique_ptr<ClusterNode>>& nodes() { return _nodes; }
  // The crypto ports every node of the cluster is given, from the tests' root.
  CryptoRoot& crypto() { return _ports.crypto; }
  // The tests' root every node of the cluster is built from: its clocks, files and sink.
  TestPorts& ports() { return _ports; }
  ClusterNode& operator[](size_t i) { return *_nodes.at(i); }

  // Every running node sees every running node active, each hosting node
  // with its adverts, and every running node the same capacities: placement
  // agrees everywhere.
  bool converged(std::chrono::milliseconds within = std::chrono::seconds(15)) {
    const bool ok = converged_once(within);
    if (!ok)
      for (auto& node : _nodes) {
        if (!node->running()) continue;
        for (const auto& record : node->context().nodes().active())
          ADD_FAILURE() << node->name() << " sees " << dannan::identity::to_string(record.id) << " adverts=" << record.adverts.size()
                        << " extents=" << record.advert(store::extents_advert).has_value()
                        << " capacity=" << record.advert_u64(store::capacity_advert).value_or(0);
      }
    return ok;
  }
  bool converged_once(std::chrono::milliseconds within) {
    return wait_until(
        [&] {
          std::vector<ClusterNode*> running;
          for (auto& node : _nodes)
            if (node->running()) running.push_back(node.get());
          std::optional<std::map<dannan::identity::NodeId, std::pair<bool, uint64_t>>> first;
          for (auto* observer : running) {
            std::map<dannan::identity::NodeId, std::pair<bool, uint64_t>> view;
            for (const auto& record : observer->context().nodes().active())
              view[record.id] = {record.advert(store::extents_advert).has_value(), record.advert_u64(store::capacity_advert).value_or(0)};
            for (auto* other : running) {
              const auto found = view.find(other->id());
              if (found == view.end()) return false;
              if (found->second.first != other->options().hosts_extents) return false;
              if (other->options().hosts_extents && !found->second.second) return false;
            }
            if (view.size() != running.size()) return false;
            if (first && *first != view) return false;
            first = view;
          }
          return true;
        },
        within);
  }
  // `observer` no longer counts `gone` among the active nodes.
  bool dead_to(ClusterNode& observer, const dannan::identity::NodeId& gone, std::chrono::milliseconds within = std::chrono::seconds(15)) {
    return wait_until(
        [&] {
          for (const auto& record : observer.context().nodes().active())
            if (record.id == gone) return false;
          return true;
        },
        within);
  }

  size_t calls_of(dannan::net::MessageType type) const {
    size_t total = 0;
    for (const auto& node : _nodes) total += node->calls_of(type);
    return total;
  }

  ClusterIo& io() { return _io; }
  const std::filesystem::path& dir() const { return _root; }
  const dannan::identity::ClusterKey& key() const { return _key; }
  const dannan::identity::CertificateAuthority& ca() const { return _ca; }
  // Every node's custody source: a passphrase, light costs.
  static dannan::identity::KeySource custody_source() {
    return dannan::identity::KeySource::typed_passphrase(
        [] {
          const std::string phrase = "dagda";
          return dannan::identity::Secret(std::span(reinterpret_cast<const uint8_t*>(phrase.data()), phrase.size()));
        },
        dannan::identity::Argon2Costs{1024, 1, 1});
  }
  std::chrono::milliseconds dead_after() const { return _dead_after; }
  std::vector<dannan::net::Endpoint> seeds_for(const ClusterNode& node) const {
    std::vector<dannan::net::Endpoint> out;
    for (const auto& other : _nodes)
      if (other.get() != &node) out.push_back({other->host(), other->port()});
    return out;
  }

 private:
  // The cluster key file under `root`, written as an operator would, then loaded as the root does.
  static dannan::identity::ClusterKey written_key(dannan::storage::FileSystem& files, const std::filesystem::path& root) {
    std::filesystem::create_directories(root);
    std::ofstream(root / "cluster.key") << "dagda cluster test";
    return load_cluster_key(files, root / "cluster.key");
  }

  // The CA under `root`: read if both its files are there, else made and written.
  static dannan::identity::CertificateAuthority kept_ca(const dannan::contract::WallClock& wall, const std::filesystem::path& root) {
    std::filesystem::create_directories(root);
    const auto key_path = root / "ca.key";
    const auto certificate_path = root / "ca.pem";
    if (std::filesystem::exists(key_path) && std::filesystem::exists(certificate_path)) {
      std::ifstream key_in(key_path, std::ios::binary);
      const std::vector<uint8_t> key((std::istreambuf_iterator<char>(key_in)), std::istreambuf_iterator<char>());
      std::ifstream certificate_in(certificate_path, std::ios::binary);
      const std::string pem((std::istreambuf_iterator<char>(certificate_in)), std::istreambuf_iterator<char>());
      return dannan::identity::CertificateAuthority(dannan::identity::SigningKey::from_pkcs8(key), dannan::identity::Certificate::from_pem(pem));
    }
    auto ca = dannan::identity::CertificateAuthority::create("dagda test cluster", wall.unix_ms() - 60000);
    const auto key = ca.key().to_pkcs8();
    std::ofstream(key_path, std::ios::binary).write(reinterpret_cast<const char*>(key.reveal().data()), static_cast<std::streamsize>(key.size()));
    std::ofstream(certificate_path, std::ios::binary) << ca.certificate().pem();
    return ca;
  }

  // The tests' root, first: the keys and the CA are made from it, and it outlives the io
  // and the nodes.
  TestPorts _ports;
  // The temporary directory, when the cluster made one; `_root` either way.
  std::optional<dannan::test::TempDir> _temp;
  std::filesystem::path _root;
  dannan::identity::ClusterKey _key;
  dannan::identity::CertificateAuthority _ca;
  const std::chrono::milliseconds _dead_after;
  ClusterIo _io;
  std::vector<std::unique_ptr<ClusterNode>> _nodes;
};

inline ClusterNode::ClusterNode(Cluster& cluster, std::string name, ClusterNodeOptions options)
    : _cluster(cluster),
      _name(std::move(name)),
      _options(std::move(options)),
      _dir(cluster.dir() / _name),
      _port(_options.port ? _options.port : dannan::test::free_port()) {
  std::filesystem::create_directories(_dir);
}

inline dagda::NodeOptions ClusterNode::node_options() {
  dagda::NodeOptions out;
  out.state = state();
  if (_options.hosts_extents || _options.keeps_backend) out.pool.backends.push_back({backend(), _options.limit, 0});
  out.pool.durability_batch_window = _options.durability_window;
  for (const auto& more : _options.more_backends) out.pool.backends.push_back({more, _options.limit, 0});
  if (!_options.packed) {
    out.pool.pack_threshold = 0;
    out.pool.pack_target_size = 0;
  } else if (_options.pack_target_size) {
    out.pool.pack_threshold = _options.pack_threshold ? _options.pack_threshold : _options.pack_target_size;
    out.pool.pack_target_size = _options.pack_target_size;
  }
  out.cache = _options.cache;
  out.claims_sync = _options.claims_sync;
  if (_options.ledger_cache_bytes) out.ledger_cache_bytes = *_options.ledger_cache_bytes;
  if (_options.admission) {
    dagda::AdmissionOptions admission;
    admission.data_inflight_bytes = _options.data_inflight_bytes;
    admission.foreground_reserve_bytes = _options.foreground_reserve_bytes;
    admission.background_concurrency = _options.background_concurrency;
    admission.no_progress = _options.no_progress;
    admission.io = _options.io;
    admission.device_reserve = _options.device_reserve;
    admission.device_pressure = _options.device_pressure;
    out.admission = admission;
  } else {
    out.admission.reset();
  }
  out.server.hosts_extents = _options.hosts_extents;
  out.server.refresh_interval = _options.refresh_interval;
  out.server.admission_wait = _options.admission_wait;
  out.server.data_wait = _options.data_wait;
  out.server.serve_timing = _options.serve_timing;
  out.store = _options.store;
  out.store.admission_wait = _options.admission_wait;
  out.store.data_wait = _options.data_wait;
  out.availability = _options.availability;
  out.repair = _options.repair;
  out.maintenance = _options.maintenance;
  out.garbage_grace = _options.garbage_grace;
  out.wall = _options.wall ? _options.wall : &_cluster.ports().wall();
  out.files = &_cluster.ports().files();
  out.file_identity = _options.file_identity;
  out.store_files = &_cluster.ports().store_files();
  if (_options.store_files) out.store_files = _options.store_files;
  out.status_interval = _options.status_interval;
  out.trace = _options.trace;
  out.startup_stage = _options.startup_stage;
  out.startup_progress = _options.startup_progress;
  out.control = _options.control;
  out.startup_progress = _options.startup_progress;
  out.control = _options.control;
  out.heads = _options.heads;
  out.spaces = _options.spaces;
  out.exchange = _options.exchange;
  out.exchange.dead_after = _cluster.dead_after();
  out.leases = _options.leases;
  out.founding = _options.founding;
  // In front of the server: count, then let the test answer instead.
  out.front = [this](const dannan::membership::NodeRecord& peer, dannan::sched::FrameType frame,
                     const dannan::net::Message& request) -> std::optional<dannan::net::Handled> {
    Interpose hook;
    {
      dannan::contract::Lock lock(_mutex);
      ++_calls[request.type];
      _frames[request.type].insert(frame);
      hook = _interpose;
    }
    if (hook) return hook(request.type, peer, request);
    return std::nullopt;
  };
  return out;
}

inline void ClusterNode::start() {
  if (!_node) open();
  _node->start();
}

inline void ClusterNode::open() {
  if (_node) return;
  // Its disks are there before it starts, as an operator mounts them: a node never
  // makes a backend's directory (a missing one is a disk not mounted).
  if (_options.create_backends) {
    if (_options.hosts_extents || _options.keeps_backend) std::filesystem::create_directories(backend());
    for (const auto& more : _options.more_backends) std::filesystem::create_directories(more);
  }
  dannan::NodeConfig config;
  config.state_path = _dir / "node";
  config.key = _cluster.key();
  config.listen_host = host();
  config.advertise_host = host();
  config.port = _port;
  config.node_name = _name;
  // Loopback nodes are independent failure domains, as Macha's test nodes
  // are, unless a case says otherwise.
  config.failure_domain = _options.failure_domain.empty() ? _name : _options.failure_domain;
  config.bootstrap = _cluster.seeds_for(*this);
  config.bootstrap.insert(config.bootstrap.end(), _options.seeds.begin(), _options.seeds.end());
  config.inbound = dannan::reach::Inbound::yes;
  config.heartbeat = _options.heartbeat;
  config.dead_after = _cluster.dead_after();
  config.telemetry_interval = _options.telemetry_interval;
  config.connect_timeout = std::chrono::milliseconds(1000);
  config.version = "dagda-test";
  config.agreement_genesis = _options.agreement_genesis;
  if (_options.configure) _options.configure(config);
  // The root's ports, with the node's own sink and any clock the case steps.
  if (_options.time) _coarse = std::make_unique<CoarseTime>(*_options.time, std::chrono::milliseconds(250));
  const auto ports = _cluster.ports().ports({.time = _coarse.get(), .wall = _options.network_wall, .log = _sink.get()});
  // Custody made once, the certificate issued over its key for this start.
  if (_options.custody) {
    const auto source = Cluster::custody_source();
    const auto& suite = _cluster.crypto().dannan();
    if (!dannan::identity::KeyCustody::exists(ports.files, config.state_path))
      (void)dannan::identity::KeyCustody::create(ports.files, config.state_path, source, suite);
    const auto id = dannan::identity::load_or_create_node_id(config.state_path, ports.files, _cluster.crypto().entropy);
    const auto public_key = dannan::identity::KeyCustody::open(ports.files, config.state_path, source, suite).public_key();
    config.custody = source;
    config.ca_certificate = _cluster.ca().certificate();
    config.certificate = _cluster.ca().issue(id, public_key, static_cast<uint64_t>(id.bytes[0]) + 1, ports.wall.unix_ms() - 1000);
    config.use_cluster_key = true;
  }
  _node = std::make_unique<dannan::Node>(_cluster.io().context, ports, config);
  _id = _node->context().identity().id();
  if (!_options.dagda) return;
  _checked = std::make_unique<CheckedContext>(_node->context());
  try {
    if (_options.open_later)
      _dagda = std::make_unique<dagda::Node>(*_checked, _cluster.crypto().suite, known_answer_key(), node_options(), dagda::Node::OpenLater{});
    else
      _dagda = std::make_unique<dagda::Node>(*_checked, _cluster.crypto().suite, known_answer_key(), node_options());
  } catch (...) {
    _checked.reset();
    _node->stop();
    _node.reset();
    throw;
  }
}

inline dannan::identity::NodeId ClusterNode::founding_id() {
  if (_node) return _id;
  return dannan::identity::load_or_create_node_id(_dir / "node", _cluster.ports().files(), _cluster.crypto().entropy);
}

inline void ClusterNode::stop() {
  if (!_node) return;
  _dagda.reset();
  _checked.reset();
  _node->stop();
  _node.reset();
}

}  // namespace dagda::test
