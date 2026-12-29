//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <algorithm>
#include <boost/asio/any_io_executor.hpp>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "dannan/net/transport.h"

namespace dagda::test {

/// A peer that is present and answers none of the store calls chosen, as one node sees it. Such a
/// call is lost on the way: the simulated network is handed it for an address nobody has, so it
/// never arrives, and the call's own no-progress watch or its caller's deadline is all that ends
/// it. The peer is the one named(), or else the first one asked after arm(), so whichever the store
/// asks first is the silent one. The seam is Ilmarinen's (2026-12-21).
///
/// Not thread-safe: used on the world's thread, by the test and by the transport it wraps, which
/// WorldBoundTransport calls there.
class SilentPeer {
 public:
  /// Holds calls of the `held` types and records, once a peer is silent, each `watched` call to it.
  SilentPeer(std::set<dannan::net::MessageType> held, std::set<dannan::net::MessageType> watched) : _held(std::move(held)), _watched(std::move(watched)) {}

  /// From now on the first peer sent a call of a held type is silent to all of them.
  void arm() { _armed = true; }
  /// `peer` is the silent one, whoever is asked first. Before arm().
  void named(const dannan::identity::NodeId& peer) { _peer = peer; }
  /// Only calls whose payload holds `needle` are lost, and the first peer sent one is the silent one.
  void only(dannan::net::Bytes needle) { _needle = std::move(needle); }
  /// `told` is called before each call of a held or watched type leaves for the silent peer.
  void before_each(std::function<void(dannan::net::MessageType)> told) { _told = std::move(told); }
  /// The peer answers again, from its next call on; those already lost end at their deadline.
  void release() { _armed = false; }
  /// The silent peer: the one named, or none until one is asked something.
  const std::optional<dannan::identity::NodeId>& peer() const { return _peer; }
  /// How many `type` calls were made to the silent peer since it fell silent, held or not.
  size_t asked(dannan::net::MessageType type) const {
    const auto found = _asked.find(type);
    return found == _asked.end() ? 0 : found->second;
  }

  /// How many of those calls carried `needle` in their payload.
  size_t carried(const dannan::net::Bytes& needle) const {
    return static_cast<size_t>(std::count_if(_payloads.begin(), _payloads.end(), [&](const dannan::net::Bytes& payload) {
      return std::search(payload.begin(), payload.end(), needle.begin(), needle.end()) != payload.end();
    }));
  }

  /// `inner` with this peer's silence laid over it.
  std::shared_ptr<dannan::net::Transport> over(std::shared_ptr<dannan::net::Transport> inner) { return std::make_shared<Over>(std::move(inner), *this); }

 private:
  // Whether this call is lost.
  bool takes(const dannan::identity::NodeId& peer, dannan::net::MessageType type, const dannan::net::Bytes& payload) {
    if (!_armed) return false;
    const bool holds =
        _held.contains(type) && (_needle.empty() || std::search(payload.begin(), payload.end(), _needle.begin(), _needle.end()) != payload.end());
    if (!_peer && holds) _peer = peer;
    if (_peer != peer) return false;
    if (holds || _watched.contains(type)) {
      ++_asked[type];
      _payloads.push_back(payload);
      if (_told) _told(type);
    }
    return holds;
  }

  class Over final : public dannan::net::Transport {
   public:
    Over(std::shared_ptr<dannan::net::Transport> inner, SilentPeer& silent) : _inner(std::move(inner)), _silent(silent) {}
    void listen() override { _inner->listen(); }
    void start() override { _inner->start(); }
    uint16_t bound_port() const override { return _inner->bound_port(); }
    void stop_serving() override { _inner->stop_serving(); }
    void stop_calling() override { _inner->stop_calling(); }
    std::shared_ptr<dannan::net::CallHandle> call(const dannan::membership::NodeRecord& peer, dannan::net::MessageType type, dannan::net::Bytes payload,
                                                  dannan::sched::FrameType frame, boost::asio::any_io_executor executor, dannan::net::Client::Done done,
                                                  dannan::net::CallWatch watch = {}) override {
      if (_silent.takes(peer.id, type, payload))
        return _inner->call(dannan::net::Endpoint{}, type, std::move(payload), frame, std::move(executor), std::move(done), watch);
      return _inner->call(peer, type, std::move(payload), frame, std::move(executor), std::move(done), watch);
    }
    std::shared_ptr<dannan::net::CallHandle> call(const dannan::net::Endpoint& endpoint, dannan::net::MessageType type, dannan::net::Bytes payload,
                                                  dannan::sched::FrameType frame, boost::asio::any_io_executor executor, dannan::net::Client::Done done,
                                                  dannan::net::CallWatch watch = {}) override {
      return _inner->call(endpoint, type, std::move(payload), frame, std::move(executor), std::move(done), watch);
    }
    bool send(const dannan::identity::NodeId& peer, dannan::net::Lane lane, const dannan::net::Message& message, dannan::sched::FrameType frame,
              bool best_effort = false) override {
      return _inner->send(peer, lane, message, frame, best_effort);
    }
    size_t broadcast(const dannan::net::Message& message) override { return _inner->broadcast(message); }
    size_t broadcast_best_effort(const dannan::net::Message& message, dannan::sched::FrameType frame) override {
      return _inner->broadcast_best_effort(message, frame);
    }
    size_t broadcast_notify(const dannan::net::Message& message, dannan::sched::FrameType frame) override { return _inner->broadcast_notify(message, frame); }
    bool has_route(const dannan::identity::NodeId& peer, dannan::net::Lane lane) const override { return _inner->has_route(peer, lane); }
    void close_route(const dannan::identity::NodeId& peer, dannan::net::Lane lane, const std::string& why) override { _inner->close_route(peer, lane, why); }
    void note_peer(const dannan::membership::NodeRecord& peer) override { _inner->note_peer(peer); }
    void set_maintained_peers(std::function<std::vector<dannan::membership::NodeRecord>()> peers) override { _inner->set_maintained_peers(std::move(peers)); }
    void invalidate_identity_association(const dannan::membership::IdentityReset& reset) override { _inner->invalidate_identity_association(reset); }
    dannan::net::ClientStats stats() const override { return _inner->stats(); }
    dannan::net::WorkStats work_stats() const override { return _inner->work_stats(); }
    std::optional<std::chrono::milliseconds> peer_latency(const dannan::identity::NodeId& peer) const override { return _inner->peer_latency(peer); }
    std::map<dannan::identity::NodeId, std::chrono::milliseconds> peer_latencies() const override { return _inner->peer_latencies(); }
    std::optional<dannan::net::Purpose> path_of(const dannan::identity::NodeId& peer, dannan::net::Lane lane) const override {
      return _inner->path_of(peer, lane);
    }
    size_t release_stalled(const std::optional<dannan::identity::NodeId>& peer) override { return _inner->release_stalled(peer); }
    size_t stalled() const override { return _inner->stalled(); }

   private:
    const std::shared_ptr<dannan::net::Transport> _inner;
    SilentPeer& _silent;
  };

  const std::set<dannan::net::MessageType> _held;
  const std::set<dannan::net::MessageType> _watched;
  // Empty: every call of a held type.
  dannan::net::Bytes _needle;
  std::function<void(dannan::net::MessageType)> _told;
  bool _armed = false;
  std::optional<dannan::identity::NodeId> _peer;
  std::map<dannan::net::MessageType, size_t> _asked;
  std::vector<dannan::net::Bytes> _payloads;
};

}  // namespace dagda::test
