//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The Dannan context a fixture gives a dagda::Node: the node's own, but every call the product
// makes is checked against the wire rules its type was registered with. A type sent in a frame
// class it refuses never leaves the node (the session refuses it before it is queued), and the
// caller sees only one more call without a reply, so a path that always does it looks like a
// silent peer. Here it fails the case, whichever case it is, a peer listening or not.

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "dannan/context.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/net/routes.h"

namespace dagda::test {

// Routes that keep the rules of each type registered through them, and note each call they refuse.
class CheckedRoutes final : public dannan::Routes {
 public:
  explicit CheckedRoutes(dannan::Routes& inner) : _inner(inner) {}

  dannan::net::MessageType add(dannan::net::Registration registration, dannan::net::RequestHandler handler = {}) override {
    const auto type = _inner.add(registration, std::move(handler));
    (void)_table.add(std::move(registration));
    return type;
  }
  void retire(const std::string& name) override {
    _inner.retire(name);
    _table.retire(name);
  }
  void bind(dannan::net::MessageType type, dannan::net::RequestHandler handler) override { _inner.bind(type, std::move(handler)); }
  void bind_deferred(dannan::net::MessageType type, dannan::net::DeferringHandler handler) override { _inner.bind_deferred(type, std::move(handler)); }
  void unbind(dannan::net::MessageType type) override { _inner.unbind(type); }

  std::shared_ptr<dannan::net::CallHandle> call(const dannan::membership::NodeRecord& peer, dannan::net::MessageType type, dannan::net::Bytes payload,
                                                dannan::sched::FrameType frame, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                                                Done done, dannan::net::CallWatch watch = {}) override {
    check(type, frame);
    return _inner.call(peer, type, std::move(payload), frame, deadline, std::move(executor), std::move(done), watch);
  }
  std::shared_ptr<dannan::net::CallHandle> call(const dannan::net::Endpoint& endpoint, dannan::net::MessageType type, dannan::net::Bytes payload,
                                                dannan::sched::FrameType frame, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                                                Done done, dannan::net::CallWatch watch = {}) override {
    check(type, frame);
    return _inner.call(endpoint, type, std::move(payload), frame, deadline, std::move(executor), std::move(done), watch);
  }
  dannan::net::CallOutcome call_and_wait(const dannan::membership::NodeRecord& peer, dannan::net::MessageType type, dannan::net::Bytes payload,
                                         dannan::sched::FrameType frame, std::chrono::milliseconds deadline, dannan::net::CallWatch watch = {}) override {
    check(type, frame);
    return _inner.call_and_wait(peer, type, std::move(payload), frame, deadline, watch);
  }
  dannan::net::CallOutcome call_and_wait(const dannan::net::Endpoint& endpoint, dannan::net::MessageType type, dannan::net::Bytes payload,
                                         dannan::sched::FrameType frame, std::chrono::milliseconds deadline, dannan::net::CallWatch watch = {}) override {
    check(type, frame);
    return _inner.call_and_wait(endpoint, type, std::move(payload), frame, deadline, watch);
  }

  // The calls refused since the last take, each "name as class".
  std::vector<std::string> take_refused() {
    dannan::contract::Lock lock(_mutex);
    return std::exchange(_refused, {});
  }

 private:
  // The lane follows from the type, so a class is refused only when neither lane takes it.
  void check(dannan::net::MessageType type, dannan::sched::FrameType frame) {
    using dannan::net::Lane;
    if (_table.allowed(type, Lane::control, frame) || _table.allowed(type, Lane::data, frame)) return;
    dannan::contract::Lock lock(_mutex);
    _refused.push_back(_table.name(type) + " as " + dannan::sched::frame_type_name(frame));
  }

  dannan::Routes& _inner;
  // Written before the node starts, as Dannan's own is, and only read after.
  dannan::net::RouteTable _table = dannan::net::RouteTable::with_dannan_types();
  dannan::contract::Mutex _mutex;
  std::vector<std::string> _refused DANNAN_GUARDED_BY(_mutex);
};

// The node's context with CheckedRoutes in place of its routes. Outlives the dagda::Node given it, and
// as it goes fails the case for every refused call nobody took.
class CheckedContext final : public dannan::Context {
 public:
  explicit CheckedContext(dannan::Context& inner) : _inner(inner), _routes(inner.routes()) {}
  ~CheckedContext() override {
    for (const auto& refused : _routes.take_refused()) ADD_FAILURE() << "the store sent " << refused << ", a frame class the type refuses";
  }
  CheckedContext(const CheckedContext&) = delete;
  CheckedContext& operator=(const CheckedContext&) = delete;

  CheckedRoutes& routes() override { return _routes; }

  uint32_t version() const noexcept override { return _inner.version(); }
  dannan::Nodes& nodes() override { return _inner.nodes(); }
  const dannan::Nodes& nodes() const override { return std::as_const(_inner).nodes(); }
  dannan::Channels& channels() override { return _inner.channels(); }
  dannan::Identity& identity() override { return _inner.identity(); }
  const dannan::Identity& identity() const override { return std::as_const(_inner).identity(); }
  dannan::Budget& budget() override { return _inner.budget(); }
  dannan::Faults& faults() override { return _inner.faults(); }
  dannan::Time& time() override { return _inner.time(); }
  dannan::Telemetry& telemetry() override { return _inner.telemetry(); }
  dannan::status::Surface& status() override { return _inner.status(); }
  dannan::status::ScopedLogger logger(std::string scope) const override { return _inner.logger(std::move(scope)); }
  dannan::status::NodeEvents& events() override { return _inner.events(); }
  dannan::status::Readiness& readiness() override { return _inner.readiness(); }
  const dannan::status::Readiness& readiness() const override { return std::as_const(_inner).readiness(); }
  dannan::status::ActivityClocks& activity() override { return _inner.activity(); }
  dannan::status::Observations& observations() override { return _inner.observations(); }
  dannan::sched::WaitGuard& wait_guard() override { return _inner.wait_guard(); }
  dannan::supervise::SupervisedThreads& threads() override { return _inner.threads(); }
  const dannan::supervise::SupervisedThreads& threads() const override { return std::as_const(_inner).threads(); }
  dannan::sched::ClassGates& gates() override { return _inner.gates(); }
  dannan::sched::WorkerPool& workers() override { return _inner.workers(); }
  std::shared_ptr<dannan::sched::BufferPool> buffers() override { return _inner.buffers(); }
  dannan::agree::Agreement& agreement() override { return _inner.agreement(); }
  dannan::agree::Founding& founding() override { return _inner.founding(); }
  bool fresh(const std::string& space) const override { return _inner.fresh(space); }
  dannan::contract::HlcClock& hlc() override { return _inner.hlc(); }
  dannan::Diagnostics diagnostics() const override { return _inner.diagnostics(); }

 private:
  dannan::Context& _inner;
  CheckedRoutes _routes;
};

}  // namespace dagda::test
