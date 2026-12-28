//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <atomic>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "dagda/node.h"
#include "dagda/test/fixtures/checked_context.h"
#include "dagda/test/fixtures/crypto.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/root.h"
#include "dannan/crypto/openssl/standard.h"
#include "dannan/crypto/suite.h"
#include "dannan/identity/argon2.h"
#include "dannan/identity/certificate.h"
#include "dannan/identity/key_custody.h"
#include "dannan/identity/node_identity.h"
#include "dannan/identity/secure_memory.h"
#include "dannan/identity/signing.h"
#include "dannan/net/transport.h"
#include "dannan/test/fixtures/sim/nodes.h"

namespace dagda::test {

/// World::run_until paced to real time: the world's time never runs ahead of the real time since
/// the call began. Dagda's deadlines run on the node's clock, which is the world's, while its own
/// threads (the spaces', maintenance, the worker pools) work in real time; a world stepping freely
/// would jump past a deadline before the work it bounds had run. Ready handlers on `world.io` run
/// at once; only the move to the next event waits for real time to catch up.
///
/// Runs on the test's thread, the one that steps the world, and checks `done` there between
/// steps. Called on another thread than the one that made the SimStore, it throws std::logic_error
/// at the first thing a node posts to the world (post_to_world). Returns whether `done` held before
/// `bound` of real time passed (checked once more at the bound). Waits up to `bound` of real time.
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

/// Throws std::logic_error, naming the mistake, unless called on `world_thread`: the thread that made
/// the fixture, and the only one that may step the world.
inline void require_world_thread(std::thread::id world_thread) {
  if (std::this_thread::get_id() != world_thread)
    throw std::logic_error(
        "the simulated world was stepped on another thread than the one that made the SimStore: make the fixture, step the world and call run_paced on one "
        "thread");
}

/// Posts `work` to the world's io, to run inside a step on `world_thread`. Stepped on another thread,
/// `work` is not run and the step throws (require_world_thread), out of run_paced to the test.
/// Callable from any thread; does not wait.
template <class Work>
void post_to_world(boost::asio::io_context& io, std::thread::id world_thread, Work work) {
  boost::asio::post(io, [world_thread, work = std::move(work)]() mutable {
    require_world_thread(world_thread);
    work();
  });
}

/// A simulated node's transport, bound to the world's thread. The world is single-threaded: its
/// queue of events and its network's draws are touched only by the thread that steps it. Dagda's
/// own threads (the head replicator, the spaces', the worker pools) call the network too, so each
/// call, send and broadcast made on another thread is posted to the world's io (Asio's post is
/// thread-safe) and runs there inside a step; one made on the world's thread goes straight through.
/// A posted call answers through its completion as any call does, the handle returned being a
/// fresh one; a posted send answers true and a posted broadcast 0, since what they would have
/// found is the world's to say. The queries read the transport as they are asked, on any thread,
/// as the stores' own threads ask them; they stay racy until Dagda's threads run on the world's
/// schedule (later work). The rest goes straight through: start and stop are the node's, on the
/// world's thread.
///
/// A call's own no-progress watch (CallWatch::no_progress) is kept here, on the world's time: a call
/// the network lost fails once that long has gone without its reply, as the real client's does.
/// Dannan's simulated transport takes the watch and drops it, so such a call would hold its caller
/// to its deadline: five minutes for the heads' calls, where a real node gives up in seconds. A
/// reply arrives whole here, so no progress is simply no reply. A watch the call leaves to its
/// message type or the node's settings is not applied, nor is its stall notice. To be removed when
/// Dagda moves to a Dannan whose simulated transport keeps the watch itself (asked for in 0.15.0).
///
/// A call to a node that is down, or that stops before it answers, fails here too, whether or not the
/// node has come back since: a real connection is refused or reset, where the simulated transport
/// drops the message and leaves its caller to the call's own deadline (half an hour for a copy). It is
/// looked for each `peer_gone_every` of the world's time. A call lost to a block, a partition or a
/// random drop is left to its watch, as before.
class WorldBoundTransport final : public dannan::net::Transport, public std::enable_shared_from_this<WorldBoundTransport> {
 public:
  /// How often a call still unanswered looks whether the node it went to is gone: the simulated
  /// nodes' connect timeout.
  static constexpr std::chrono::milliseconds peer_gone_every{1000};

  /// `inner` is the world's transport for the node; `network` the world's network, whose time is the
  /// clock a posted call's fresh handle reads its idleness on; `world_thread` the thread that steps
  /// the world. Made by std::make_shared.
  WorldBoundTransport(std::shared_ptr<dannan::net::Transport> inner, dannan::test::sim::SimNetwork& network, std::thread::id world_thread)
      : _inner(std::move(inner)), _network(network), _world(network.world()), _time(network.time()), _io(_world.io), _world_thread(world_thread) {}

  /// Straight through.
  void listen() override { _inner->listen(); }
  /// Straight through.
  void start() override { _inner->start(); }
  /// Straight through.
  uint16_t bound_port() const override { return _inner->bound_port(); }
  /// Straight through.
  void stop_serving() override { _inner->stop_serving(); }
  /// Straight through; no watch ends a call after it.
  void stop_calling() override {
    _calling = false;
    _inner->stop_calling();
  }

  /// The call, on the world's thread: at once there, posted from any other.
  std::shared_ptr<dannan::net::CallHandle> call(const dannan::membership::NodeRecord& peer, dannan::net::MessageType type, dannan::net::Bytes payload,
                                                dannan::sched::FrameType frame, boost::asio::any_io_executor executor, dannan::net::Client::Done done,
                                                dannan::net::CallWatch watch = {}) override {
    if (on_world()) {
      auto to = _network.index_of(peer.id);
      if (!to) to = _network.index_of(peer.port);
      auto watched = watch_call(std::move(done), executor, watch, to);
      return _inner->call(peer, type, std::move(payload), frame, std::move(executor), std::move(watched), watch);
    }
    post_to_world(_io, _world_thread,
                  [self = shared_from_this(), peer, type, payload = std::move(payload), frame, executor = std::move(executor), done = std::move(done),
                   watch]() mutable { (void)self->call(peer, type, std::move(payload), frame, std::move(executor), std::move(done), watch); });
    return std::make_shared<dannan::net::CallHandle>(_time);
  }
  /// The call to an endpoint, as the other.
  std::shared_ptr<dannan::net::CallHandle> call(const dannan::net::Endpoint& endpoint, dannan::net::MessageType type, dannan::net::Bytes payload,
                                                dannan::sched::FrameType frame, boost::asio::any_io_executor executor, dannan::net::Client::Done done,
                                                dannan::net::CallWatch watch = {}) override {
    if (on_world()) {
      auto watched = watch_call(std::move(done), executor, watch, _network.index_of(endpoint.port));
      return _inner->call(endpoint, type, std::move(payload), frame, std::move(executor), std::move(watched), watch);
    }
    post_to_world(_io, _world_thread,
                  [self = shared_from_this(), endpoint, type, payload = std::move(payload), frame, executor = std::move(executor), done = std::move(done),
                   watch]() mutable { (void)self->call(endpoint, type, std::move(payload), frame, std::move(executor), std::move(done), watch); });
    return std::make_shared<dannan::net::CallHandle>(_time);
  }
  /// The send: at once on the world's thread; posted from any other, answering true.
  bool send(const dannan::identity::NodeId& peer, dannan::net::Lane lane, const dannan::net::Message& message, dannan::sched::FrameType frame,
            bool best_effort = false) override {
    if (on_world()) return _inner->send(peer, lane, message, frame, best_effort);
    post_to_world(_io, _world_thread,
                  [inner = _inner, peer, lane, message, frame, best_effort] { (void)inner->send(peer, lane, message, frame, best_effort); });
    return true;
  }
  /// The broadcast: at once on the world's thread; posted from any other, answering 0.
  size_t broadcast(const dannan::net::Message& message) override {
    if (on_world()) return _inner->broadcast(message);
    post_to_world(_io, _world_thread, [inner = _inner, message] { (void)inner->broadcast(message); });
    return 0;
  }
  /// As broadcast().
  size_t broadcast_best_effort(const dannan::net::Message& message, dannan::sched::FrameType frame) override {
    if (on_world()) return _inner->broadcast_best_effort(message, frame);
    post_to_world(_io, _world_thread, [inner = _inner, message, frame] { (void)inner->broadcast_best_effort(message, frame); });
    return 0;
  }
  /// As broadcast().
  size_t broadcast_notify(const dannan::net::Message& message, dannan::sched::FrameType frame) override {
    if (on_world()) return _inner->broadcast_notify(message, frame);
    post_to_world(_io, _world_thread, [inner = _inner, message, frame] { (void)inner->broadcast_notify(message, frame); });
    return 0;
  }

  /// Straight through.
  bool has_route(const dannan::identity::NodeId& peer, dannan::net::Lane lane) const override { return _inner->has_route(peer, lane); }
  /// On the world's thread: at once there, posted from any other.
  void close_route(const dannan::identity::NodeId& peer, dannan::net::Lane lane, const std::string& why) override {
    if (on_world()) return _inner->close_route(peer, lane, why);
    post_to_world(_io, _world_thread, [inner = _inner, peer, lane, why] { inner->close_route(peer, lane, why); });
  }
  /// Straight through.
  void note_peer(const dannan::membership::NodeRecord& peer) override { _inner->note_peer(peer); }
  /// Straight through.
  void set_maintained_peers(std::function<std::vector<dannan::membership::NodeRecord>()> peers) override { _inner->set_maintained_peers(std::move(peers)); }
  /// Straight through.
  void invalidate_identity_association(const dannan::membership::IdentityReset& reset) override { _inner->invalidate_identity_association(reset); }

  /// Straight through.
  dannan::net::ClientStats stats() const override { return _inner->stats(); }
  /// Straight through.
  dannan::net::WorkStats work_stats() const override { return _inner->work_stats(); }
  /// Straight through.
  std::optional<std::chrono::milliseconds> peer_latency(const dannan::identity::NodeId& peer) const override { return _inner->peer_latency(peer); }
  /// Straight through.
  std::map<dannan::identity::NodeId, std::chrono::milliseconds> peer_latencies() const override { return _inner->peer_latencies(); }
  /// Straight through.
  std::optional<dannan::net::Purpose> path_of(const dannan::identity::NodeId& peer, dannan::net::Lane lane) const override {
    return _inner->path_of(peer, lane);
  }
  /// Straight through.
  size_t release_stalled(const std::optional<dannan::identity::NodeId>& peer) override { return _inner->release_stalled(peer); }
  /// Straight through.
  size_t stalled() const override { return _inner->stalled(); }

 private:
  bool on_world() const noexcept { return std::this_thread::get_id() == _world_thread; }
  // A call placed and not yet answered: `done` is told once, by whichever sets `finished`.
  struct Watched {
    std::atomic<bool> finished{false};
    dannan::net::Client::Done done;
  };
  // On the world's thread: `done`, told once, by the answer, by the watch or by the end of the node
  // at `to`, whichever is first.
  dannan::net::Client::Done watch_call(dannan::net::Client::Done done, const boost::asio::any_io_executor& executor, const dannan::net::CallWatch& watch,
                                       std::optional<size_t> to) {
    auto call = std::make_shared<Watched>();
    call->done = std::move(done);
    if (const auto limit = watch.no_progress.value_or(std::chrono::milliseconds(0)); limit.count() > 0)
      _world.after(static_cast<uint64_t>(limit.count()), [weak = weak_from_this(), call, executor, limit] {
        // A node stopped meanwhile: what the call completes into may be gone.
        if (const auto self = weak.lock()) self->fail(call, executor, "RPC made no progress for " + std::to_string(limit.count()) + " ms; cancelled for retry");
      });
    // The transport the node has now: a node started again has another.
    const std::shared_ptr<const void> peer = to ? _network.at(*to) : nullptr;
    fail_once_gone(call, executor, peer);
    return [call](dannan::net::CallOutcome outcome) {
      if (call->finished.exchange(true)) return;
      const auto told = std::move(call->done);
      told(std::move(outcome));
    };
  }
  void fail_once_gone(const std::shared_ptr<Watched>& call, const boost::asio::any_io_executor& executor, std::weak_ptr<const void> peer) {
    _world.after(static_cast<uint64_t>(peer_gone_every.count()), [weak = weak_from_this(), call, executor, peer = std::move(peer)] {
      const auto self = weak.lock();
      if (!self || call->finished) return;
      if (peer.expired()) return self->fail(call, executor, "the peer's connection closed");
      self->fail_once_gone(call, executor, peer);
    });
  }
  void fail(const std::shared_ptr<Watched>& call, const boost::asio::any_io_executor& executor, std::string why) {
    if (!_calling || call->finished.exchange(true)) return;
    boost::asio::post(executor,
                      [done = std::move(call->done), why = std::move(why)]() mutable { done(dannan::net::CallOutcome{std::nullopt, std::move(why), {}}); });
  }

  const std::shared_ptr<dannan::net::Transport> _inner;
  std::atomic<bool> _calling{true};
  dannan::test::sim::SimNetwork& _network;
  dannan::test::sim::World& _world;
  const dannan::contract::TimeSource* const _time;
  boost::asio::io_context& _io;
  const std::thread::id _world_thread;
};

/// A node's request handler whose answers are all given on the world's thread. A handler that
/// answers by returning is answered there at once, as before; one that keeps its Answer and gives it
/// later from another of Dagda's threads (the heads' handlers) has it posted to the world's io, since
/// giving it touches the world's queue. The Answer the transport passed is always given here, so
/// the wrapped handler's result is deferred.
inline dannan::net::DeferringHandler answered_on_world(dannan::net::DeferringHandler serve, boost::asio::io_context& io, std::thread::id world_thread) {
  if (!serve) return serve;
  return [serve = std::move(serve), &io, world_thread](const dannan::membership::NodeRecord& peer, dannan::sched::FrameType frame, dannan::net::Message request,
                                                       dannan::net::Answer& answer) {
    using dannan::net::Handled;
    auto held = std::make_shared<dannan::net::Answer>(std::move(answer));
    auto bound = dannan::net::Answer::to(dannan::net::Reply([held, &io, world_thread](dannan::net::Message reply) {
      if (std::this_thread::get_id() == world_thread) return (*held)(std::move(reply));
      post_to_world(io, world_thread, [held, reply = std::move(reply)]() mutable { (*held)(std::move(reply)); });
    }));
    Handled handled = Handled::unrecognised();
    try {
      handled = serve(peer, frame, std::move(request), bound);
    } catch (const std::exception& error) {
      handled = Handled::failed(500, "internal", error.what());
    }
    // Answered by returning: given now, so the `bound` dropped below gives nothing more. A type
    // nobody handles is refused as Dannan's scheduler refuses it.
    if (handled.outcome() == Handled::Outcome::unrecognised) {
      held->fail(501, "not_implemented", "message is not handled here");
    } else if (handled.outcome() != Handled::Outcome::deferred) {
      (*held)(handled.take_reply());
    }
    return Handled::deferred();
  };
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
  /// Whether node `i` runs a store at all: false, and it is a member that runs Dannan alone. Empty,
  /// the default: every node runs one.
  std::function<bool(size_t)> runs_store;
  /// Whether node `i`'s store stays unopened when its node starts, asked at each start: a node still
  /// recovering, which answers peers and serves nothing until SimStore::open. Empty, the default:
  /// every store opens with its node.
  std::function<bool(size_t)> opens_later;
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
/// Not thread-safe: the test's thread makes it, steps the world, calls it and destroys it. A world
/// stepped, or a store closed, on another thread throws std::logic_error saying so; from the
/// fixture's destructor that ends the process.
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
      if (const auto shared = weak.lock(); shared && shared->stores.at(i) && !(shared->options.opens_later && shared->options.opens_later(i)))
        shared->open(i, lost);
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
  /// Opens node `i`'s store, left unopened by SimStoreOptions::opens_later. Waits on its disk, on the
  /// test's thread; undefined for a node that is down or runs no store (check up()).
  void open(size_t i) { _shared->open(i, false); }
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

    /// The cluster's authority as dannan-ca keeps it: a key from the Suite's Signer, certificates
    /// through the Suite's Certificates, so a node key made under that Suite (ML-DSA-65) is one it
    /// can certify. Valid from before the world's first wall time (NodeClock's epoch, less any
    /// skew a test gives), so its certificates are already valid in simulated time.
    struct Authority {
      /// A new authority under `of`.
      explicit Authority(const dannan::crypto::Suite& of)
          : suite(of),
            key(of.identity.generate()),
            cert(of.certificates.make_ca(of.identity, key, "dagda sim cluster", {1'790'000'000'000ull - 3'600'000ull, dannan::identity::default_ca_validity})) {
      }
      /// The authority's own certificate, the one every node trusts.
      const dannan::identity::Certificate& certificate() const { return cert; }
      /// A certificate for `node`'s `public_key`, numbered `number`, valid from `now_unix_ms`.
      dannan::identity::Certificate issue(const dannan::identity::NodeId& node, std::span<const uint8_t> public_key, uint64_t number,
                                          uint64_t now_unix_ms) const {
        return suite.certificates.issue_node(suite.identity, key, cert, node, public_key, number, {now_unix_ms, dannan::identity::default_node_validity});
      }
      /// The Suite the key and certificates are made under.
      const dannan::crypto::Suite& suite;
      /// The authority's signing key.
      dannan::crypto::Secret key;
      /// The authority's certificate, self-signed.
      dannan::identity::Certificate cert;
    };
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
      auto& files = ports.files();
      if (!dannan::identity::KeyCustody::exists(files, config.state_path))
        (void)dannan::identity::KeyCustody::create(files, config.state_path, source, identities.suite());
      const auto public_key = dannan::identity::KeyCustody::open(files, config.state_path, source, identities.suite()).public_key();
      config.custody = source;
      config.ca_certificate = ca.certificate();
      config.certificate = ca.issue(nodes.id(i), public_key, ++serial, nodes.clock(i).unix_ms() - 1000);
      config.use_cluster_key = true;
      bind_to_world(config);
    }

    // A timer booked off the world's thread, until the world has booked it and after: taken back on
    // either side of that, its task never runs and is let go outside the lock. Lock order: this
    // before the world's own.
    struct Booking {
      std::mutex mutex;
      std::function<void()> task;
      dannan::contract::Cancel cancel;

      void take_back() {
        std::function<void()> dropped;
        dannan::contract::Cancel booked;
        {
          std::lock_guard lock(mutex);
          dropped = std::exchange(task, nullptr);
          booked = std::exchange(cancel, nullptr);
        }
        if (booked) booked();
      }
    };

    // The node's schedule and transport, bound to the world's thread (WorldBoundTransport): a
    // timer booked or a message sent from one of Dagda's own threads is posted to the world's io
    // and made there, inside a step, never while the world's thread steps.
    void bind_to_world(dannan::NodeConfig& config) {
      auto& world = nodes.network().world();
      auto& io = world.io;
      const auto thread = world_thread;
      if (auto schedule = config.schedule)
        config.schedule = [&io, thread, schedule](std::chrono::milliseconds after, std::function<void()> task) -> dannan::contract::Cancel {
          if (std::this_thread::get_id() == thread) return schedule(after, std::move(task));
          auto booking = std::make_shared<Booking>();
          booking->task = std::move(task);
          post_to_world(io, thread, [schedule, after, booking] {
            std::lock_guard lock(booking->mutex);
            if (booking->task) booking->cancel = schedule(after, std::exchange(booking->task, nullptr));
          });
          return [booking] { booking->take_back(); };
        };
      if (auto transport = config.transport)
        config.transport = [&world, &network = nodes.network(), thread,
                            transport](dannan::net::TransportHooks hooks) -> std::shared_ptr<dannan::net::Transport> {
          hooks.serve = answered_on_world(std::move(hooks.serve), world.io, thread);
          return std::make_shared<WorldBoundTransport>(transport(std::move(hooks)), network, thread);
        };
    }

    NodeOptions node_options(size_t i) {
      NodeOptions out;
      out.state = paths.at(i) / "dagda";
      if (options.keeps_backend) out.pool.backends.push_back({out.state.parent_path() / "data", options.limit, 0});
      out.heads = true;
      out.maintenance.automatic = options.maintenance;
      out.exchange.dead_after = std::chrono::milliseconds(2000);
      // Dates on disk in real time, as a real node's; its files through the root's.
      out.wall = &ports.wall();
      out.files = &ports.files();
      out.store_files = &ports.store_files();
      if (options.configure) options.configure(i, out);
      return out;
    }

    void build(size_t i, dannan::Node& node) {
      if (stores.size() <= i) stores.resize(i + 1);
      if (options.runs_store && !options.runs_store(i)) return;
      if (options.keeps_backend) std::filesystem::create_directories(paths.at(i) / "data");
      stores[i].reset();
      if (contexts.size() <= i) contexts.resize(i + 1);
      contexts[i] = std::make_unique<CheckedContext>(node.context());
      stores[i] = std::make_unique<dagda::Node>(*contexts[i], ports.crypto.suite, known_answer_key(), node_options(i), dagda::Node::OpenLater{});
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

    // A store's stop joins its own threads, and one of them may be waiting on a call only the
    // world can answer. So the stop runs on a thread of its own while this one, the world's,
    // keeps stepping (paced, as run_paced does) until it ends. Checked before that thread starts: a
    // step that threw would leave it waiting.
    void close(size_t i) {
      if (i >= stores.size() || !stores[i]) return;
      require_world_thread(world_thread);
      std::atomic<bool> stopped{false};
      std::thread stopper([&] {
        stores[i]->stop();
        stopped = true;
      });
      (void)run_paced(nodes.network().world(), [&] { return stopped.load(); }, std::chrono::minutes(10));
      stopper.join();
      stores[i].reset();
      contexts[i].reset();
    }

    dannan::test::sim::SimNodes& nodes;
    Options options;
    // The thread that steps the world: the test's, which makes the fixture.
    const std::thread::id world_thread = std::this_thread::get_id();
    // Custody is made under the identity algorithm SimNodes' own Suite signs with (Dannan's
    // StandardSuite, ML-DSA-65), so its nodes open it; before the authority, which uses it.
    dannan::crypto::openssl::StandardSuite identities;
    Authority ca{identities.suite()};
    uint64_t serial = 0;
    std::vector<std::filesystem::path> paths;
    // The tests' root: the crypto ports, the wall clock and the files every store is given;
    // before the stores, so it outlives them.
    TestPorts ports;
    // What each store was given, which outlives it.
    std::vector<std::unique_ptr<CheckedContext>> contexts;
    std::vector<std::unique_ptr<dagda::Node>> stores;
  };

  std::shared_ptr<Shared> _shared;
};

}  // namespace dagda::test
