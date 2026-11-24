//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "dagda/node.h"
#include "dagda/test/fixtures/ledger.h"
#include "dannan/identity/argon2.h"
#include "dannan/identity/certificate.h"
#include "dannan/identity/key_custody.h"
#include "dannan/identity/node_identity.h"
#include "dannan/identity/secure_memory.h"
#include "dannan/identity/signing.h"
#include "dannan/test/fixtures/sim/nodes.h"

namespace dagda::test {

/// World::run_until paced to real time: the world's time never runs ahead of the real time since
/// the call began. Dagda's deadlines run on the node's clock, which is the world's, while its own
/// threads (the spaces', maintenance, the worker pools) work in real time; a world stepping freely
/// would jump past a deadline before the work it bounds had run. Ready handlers on `world.io` run
/// at once; only the move to the next event waits for real time to catch up.
///
/// Runs on the test's thread, the one that steps the world, and checks `done` there between
/// steps. Returns whether `done` held before `bound` of real time passed (checked once more at the
/// bound). Waits up to `bound` of real time.
template <class Done>
bool run_paced(dannan::test::sim::World& world, Done&& done, std::chrono::milliseconds bound = std::chrono::seconds(60)) {
  const auto began = std::chrono::steady_clock::now();
  const auto world_began = world.now_ms();
  for (;;) {
    if (done()) return true;
    const auto real = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began);
    if (real > bound) return done();
    world.io.restart();
    if (world.io.poll_one() > 0) continue;
    if (world.now_ms() - world_began <= static_cast<uint64_t>(real.count())) {
      if (!world.step()) std::this_thread::yield();
    } else {
      std::this_thread::yield();
    }
  }
}

/// What SimStore opens each store with. Every store also has heads on, the known-answer storage
/// key, and an exchange `dead_after` of 2 s; `configure` may change any of it.
struct SimStoreOptions {
  /// Each store's DATA pool: one backend of `limit` bytes in "data" under the node's state path,
  /// or none (false, the default: a node that keeps only heads and registers).
  bool keeps_backend = false;
  /// The DATA backend's size in bytes when `keeps_backend` is set: 64 MiB by default.
  uint64_t limit = 64ull << 20;
  /// Maintenance passes on the node's own thread (MaintenanceOptions::automatic), off unless a
  /// case runs them: run_maintenance_once() from the test instead.
  bool maintenance = false;
  /// A test's own settings for every store it opens, called with the node's index after the
  /// fixture's settings are made; empty for none.
  std::function<void(size_t, NodeOptions&)> configure;
};

/// A Dagda node on each of Dannan's simulated nodes (the maintainer's ruling via Lir, 2026-11-23:
/// functional runs now, exact replay later), so a hosted system's tests run its store on the
/// world's network, time and faults. See @ref simulation "Testing on simulated nodes".
///
/// What it does with SimNodes' hooks, each chained to the test's own (configure and prepare after
/// the test's, host before it, stopping appended):
/// - configure: key custody under the node's state path and a certificate from the fixture's
///   authority, since a store's ledgers are sealed under the node-local key;
/// - prepare: the dagda::Node, built in two parts, so its message types are registered before the
///   Dannan node starts;
/// - host: the store opened, its state removed first when the restart lost it (Wipe::store or
///   Wipe::identity);
/// - stopping: the store closed before its Dannan node stops.
///
/// Replay: the world drives Dannan's loops, but Dagda's own threads (the spaces', maintenance, the
/// worker pools) and its disk run in real time, so a seed does not replay exactly. Moving them
/// onto the world's schedule and Dannan's simulated disk is later work.
///
/// Waits: the world moves only when the test steps it, on the test's thread. A synchronous call
/// through the contract blocks that thread, and a call that needs the network then never ends.
/// Use the asynchronous forms with an executor of the world's io and step the world with
/// run_paced until they complete.
///
/// Not thread-safe: the test's thread makes it, steps the world and calls it.
class SimStore {
 public:
  /// What each store is opened with.
  using Options = SimStoreOptions;

  /// Hooks into `nodes`, which must not have started yet (SimNodes(..., started = false)); its
  /// start_all() then brings up each store with its node. The fixture outlives none of its hooks'
  /// calls: destroyed first, it closes every store and its hooks do nothing more. `nodes` must
  /// outlive the fixture.
  explicit SimStore(dannan::test::sim::SimNodes& nodes, Options options = Options()) : _shared(std::make_shared<Shared>(nodes, std::move(options))) {
    const std::weak_ptr<Shared> weak = _shared;
    auto configure = nodes.configure;
    nodes.configure = [weak, configure](size_t i, dannan::NodeConfig& config) {
      if (configure) configure(i, config);
      if (const auto shared = weak.lock()) shared->with_custody(i, config);
    };
    auto prepare = nodes.prepare;
    nodes.prepare = [weak, prepare](size_t i, dannan::Node& node) {
      if (prepare) prepare(i, node);
      if (const auto shared = weak.lock()) shared->build(i, node);
    };
    auto host = nodes.host;
    nodes.host = [weak, host](size_t i, dannan::Node& node, bool lost) {
      if (const auto shared = weak.lock()) shared->open(i, lost);
      if (host) host(i, node, lost);
    };
    nodes.stopping.push_back([weak](size_t i) {
      if (const auto shared = weak.lock()) shared->close(i);
    });
  }
  /// Closes every store still open; the hooks left in `nodes` then do nothing.
  ~SimStore() {
    for (size_t i = 0; i < _shared->stores.size(); ++i) _shared->close(i);
  }
  /// Not copyable: the hooks hold the one fixture's state.
  SimStore(const SimStore&) = delete;
  /// Not copyable.
  SimStore& operator=(const SimStore&) = delete;

  /// Whether node `i`'s store is built: from its node's prepare until its node stops.
  bool up(size_t i) const { return i < _shared->stores.size() && _shared->stores[i] != nullptr; }
  /// Node `i`'s store. Throws std::out_of_range for a node never built; undefined while it is
  /// down (check up()).
  dagda::Node& node(size_t i) { return *_shared->stores.at(i); }
  /// The contract a hosted system holds on node `i`, as node(). Under the world, use its
  /// asynchronous calls with an executor of the world's io.
  Context& api(size_t i) { return node(i).context(); }
  /// Where node `i`'s store keeps its state: "dagda" under the node's state path. Throws
  /// std::out_of_range for a node never configured.
  std::filesystem::path state(size_t i) const { return _shared->paths.at(i) / "dagda"; }

 private:
  struct Shared {
    Shared(dannan::test::sim::SimNodes& sim, Options given) : nodes(sim), options(std::move(given)) {}

    // An authority valid from before the world's first wall time (NodeClock's epoch, less any
    // skew a test gives), so its certificates are already valid in simulated time.
    static dannan::identity::CertificateAuthority authority() {
      return dannan::identity::CertificateAuthority::create("dagda sim cluster", 1'790'000'000'000ull - 3'600'000ull);
    }
    // A passphrase with light costs, as the in-process cluster's.
    static dannan::identity::KeySource custody_source() {
      return dannan::identity::KeySource::typed_passphrase(
          [] {
            const std::string phrase = "dagda";
            return dannan::identity::Secret(std::span(reinterpret_cast<const uint8_t*>(phrase.data()), phrase.size()));
          },
          dannan::identity::Argon2Costs{1024, 1, 1});
    }

    void with_custody(size_t i, dannan::NodeConfig& config) {
      if (paths.size() <= i) paths.resize(i + 1);
      paths[i] = config.state_path;
      // The node's id from the seed, written before custody is made over it, as SimNodes
      // writes it at a start (it then leaves an id already there alone).
      std::filesystem::create_directories(config.state_path);
      if (!std::filesystem::exists(config.state_path / "node-id"))
        std::ofstream(config.state_path / "node-id") << dannan::identity::to_string(nodes.id(i)) << "\n";
      const auto source = custody_source();
      if (!dannan::identity::KeyCustody::exists(config.state_path)) (void)dannan::identity::KeyCustody::create(config.state_path, source);
      const auto public_key = dannan::identity::KeyCustody::open(config.state_path, source).node_key().public_key();
      config.custody = source;
      config.ca_certificate = ca.certificate();
      config.certificate = ca.issue(nodes.id(i), public_key, ++serial, config.wall->unix_ms() - 1000);
      config.use_cluster_key = true;
    }

    NodeOptions node_options(size_t i) {
      NodeOptions out;
      out.state = paths.at(i) / "dagda";
      out.key = known_answer_key();
      if (options.keeps_backend) out.pool.backends.push_back({out.state.parent_path() / "data", options.limit, 0});
      out.heads = true;
      out.maintenance.automatic = options.maintenance;
      out.exchange.dead_after = std::chrono::milliseconds(2000);
      if (options.configure) options.configure(i, out);
      return out;
    }

    void build(size_t i, dannan::Node& node) {
      if (stores.size() <= i) stores.resize(i + 1);
      if (options.keeps_backend) std::filesystem::create_directories(paths.at(i) / "data");
      stores[i] = std::make_unique<dagda::Node>(node.context(), node_options(i), dagda::Node::OpenLater{});
    }

    void open(size_t i, bool lost) {
      if (lost) {
        // What the restart lost: the store's state and its disk, made again empty.
        std::filesystem::remove_all(paths.at(i) / "dagda");
        std::filesystem::remove_all(paths.at(i) / "data");
        if (options.keeps_backend) std::filesystem::create_directories(paths.at(i) / "data");
      }
      stores.at(i)->open_store();
    }

    void close(size_t i) {
      if (i >= stores.size() || !stores[i]) return;
      stores[i]->stop();
      stores[i].reset();
    }

    dannan::test::sim::SimNodes& nodes;
    Options options;
    dannan::identity::CertificateAuthority ca = authority();
    uint64_t serial = 0;
    std::vector<std::filesystem::path> paths;
    std::vector<std::unique_ptr<dagda::Node>> stores;
  };

  std::shared_ptr<Shared> _shared;
};

}  // namespace dagda::test
