//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Step 7a: dagda::Context, the API a hosted system holds (requirements C1,
// C2; stack document, "Async shape" and "Versions and message numbers"):
// the version check, and each noun's call completing on the executor the
// caller passed, never inline, on a two-node cluster.

#include "dagda/context.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/reachability.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace dagda {
namespace {

using test::Cluster;
using test::ClusterNodeOptions;

// Version 3 (registers(), 0.5.0) is served, and every version before it down to version 1,
// frozen at 0.1.4 (the maintainer, 2026-11-13, "Ruled" 3), since each only adds to the one
// before: a system built against any of them is accepted, any other refused.
TEST(Context, TheVersionCheckRefusesAMismatch) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  auto& api = a.api();
  EXPECT_EQ(api.version(), 9u);
  EXPECT_EQ(api.version(), context_version);
  EXPECT_TRUE(api.check_version(2).accepted);
  EXPECT_TRUE(api.check_version(3).accepted);
  EXPECT_TRUE(api.check_version(4).accepted);
  EXPECT_TRUE(api.check_version(5).accepted);
  EXPECT_TRUE(api.check_version(6).accepted);
  EXPECT_TRUE(api.check_version(7).accepted);
  EXPECT_TRUE(api.check_version(8).accepted);
  const auto same = api.check_version(context_version);
  EXPECT_TRUE(same.accepted);
  EXPECT_TRUE(same.why.empty());
  const auto frozen = api.check_version(context_version_frozen);
  EXPECT_EQ(context_version_frozen, 1u);
  EXPECT_TRUE(frozen.accepted);
  EXPECT_TRUE(frozen.why.empty());
  const auto other = api.check_version(context_version + 1);
  EXPECT_FALSE(other.accepted);
  EXPECT_EQ(other.built_against, context_version + 1);
  EXPECT_EQ(other.served, context_version);
  EXPECT_NE(other.why.find("version 10 was asked for"), std::string::npos) << other.why;
  EXPECT_NO_THROW(api.require_version(context_version));
  EXPECT_NO_THROW(api.require_version(context_version_frozen));
  EXPECT_THROW(api.require_version(0), ContextVersionMismatch);
  a.stop();
}

// Calls `call` from inside `strand`, handing it a completion that records
// whether it ran on that strand after the call had returned. The strand runs
// one handler at a time, so a completion called inline would see the call
// still in progress.
template <class T, class Call>
T on_strand(boost::asio::strand<boost::asio::io_context::executor_type>& strand, Call call) {
  auto promise = std::make_shared<std::promise<T>>();
  auto future = promise->get_future();
  auto in_call = std::make_shared<bool>(false);
  boost::asio::post(strand, [&strand, promise, in_call, call]() mutable {
    *in_call = true;
    call(boost::asio::any_io_executor(strand), [&strand, promise, in_call](T value) {
      EXPECT_TRUE(strand.running_in_this_thread()) << "completed off the caller's strand";
      EXPECT_FALSE(*in_call) << "completed inline";
      promise->set_value(std::move(value));
    });
    *in_call = false;
  });
  EXPECT_EQ(future.wait_for(std::chrono::seconds(30)), std::future_status::ready);
  return future.get();
}

TEST(Context, EachNounCompletesOnTheCallersStrandOnATwoNodeCluster) {
  Cluster cluster;
  ClusterNodeOptions options;
  options.store.replication = 2;
  options.store.write_copies = 2;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto strand = boost::asio::make_strand(cluster.io().context);
  const auto deadline = std::chrono::milliseconds(10000);

  const auto domains = a.api().domains().list();
  ASSERT_EQ(domains.size(), 1u);
  EXPECT_EQ(domains[0].id, domain::domain_v1);
  EXPECT_TRUE(a.api().domains().describe(domain::domain_v1).has_value());
  EXPECT_FALSE(a.api().domains().describe(domain::node_local_domain(a.id())).has_value());

  // Write on a, replicated: both nodes, by node id.
  const auto data = test::numbered(42);
  const auto id = store::object_id(data);
  WriteOptions write;
  write.ack_level = Durability::replicated;
  const auto evidence = on_strand<WriteEvidence>(strand, [&](boost::asio::any_io_executor executor, Context::Objects::WriteDone done) {
    a.api().objects().write(data, write, deadline, executor, std::move(done));
  });
  EXPECT_EQ(evidence.id, id);
  EXPECT_TRUE(evidence.met);
  EXPECT_EQ(evidence.acknowledged(), 2u);
  ASSERT_TRUE(evidence.ticket.valid());
  EXPECT_NE(evidence.on(b.id()), nullptr);

  // Read on b.
  const auto read = on_strand<ReadResult>(strand, [&](boost::asio::any_io_executor executor, Context::Objects::ReadDone done) {
    b.api().objects().read(id, {}, deadline, executor, std::move(done));
  });
  ASSERT_EQ(read.answer, store::FetchAnswer::ok);
  ASSERT_TRUE(read.object);
  EXPECT_EQ(read.object->bytes, data);

  // The ticket, waited for.
  const auto waited = on_strand<std::optional<WriteEvidence>>(strand, [&](boost::asio::any_io_executor executor, Context::Tickets::Done done) {
    a.api().tickets().wait(evidence.ticket, deadline, executor, std::move(done));
  });
  ASSERT_TRUE(waited.has_value());
  EXPECT_TRUE(waited->settled);
  EXPECT_TRUE(a.api().tickets().status(evidence.ticket).has_value());

  // A DATA claim from a: held where the object is.
  const contract::RetentionDot dot{a.id(), 1};
  const auto claim = on_strand<ClaimEvidence>(strand, [&](boost::asio::any_io_executor executor, Context::Claims::Done done) {
    a.api().claims().retain(contract::RetentionClass::data, {id}, dot, {}, deadline, executor, std::move(done));
  });
  EXPECT_TRUE(claim.finished) << claim.why;
  EXPECT_EQ(claim.sought, 1u);
  EXPECT_TRUE(claim.unheld.empty());
  EXPECT_TRUE(a.api().claims().retained(contract::RetentionClass::data, id) || b.api().claims().retained(contract::RetentionClass::data, id));

  // A CONTROL claim names what it could not claim, and does not call a claim of nothing held.
  const auto node = test::numbered(45);
  const auto kept = store::object_id(node);
  const auto missing = store::object_id(test::numbered(46));
  ASSERT_TRUE(a.api().control().put(kept, node));
  const auto partly = a.api().claims().retain(contract::RetentionClass::control, {kept, missing}, {a.id(), 3}, {}, deadline);
  EXPECT_TRUE(partly.finished) << partly.why;
  EXPECT_TRUE(partly.held_here);
  EXPECT_EQ(partly.unheld, std::vector<ObjectId>{missing});
  EXPECT_TRUE(a.api().claims().retained(contract::RetentionClass::control, kept));
  EXPECT_FALSE(a.api().claims().retained(contract::RetentionClass::control, missing));
  const auto none = a.api().claims().retain(contract::RetentionClass::control, {missing}, {a.id(), 4}, {}, deadline);
  EXPECT_TRUE(none.finished) << none.why;
  EXPECT_FALSE(none.held_here);
  EXPECT_EQ(none.unheld, std::vector<ObjectId>{missing});

  // A lease: taken by a, then held.
  const auto taken = on_strand<lease::Acquisition>(strand, [&](boost::asio::any_io_executor executor, Context::Leases::Done done) {
    a.api().leases().acquire("test", "work", deadline, executor, std::move(done));
  });
  EXPECT_EQ(taken.outcome, lease::Acquisition::Outcome::taken) << taken.why;
  ASSERT_TRUE(taken.lease.has_value());
  EXPECT_EQ(taken.lease->holder, a.id());
  EXPECT_TRUE(a.api().leases().standing("test", "work", *taken.lease).holds);

  // The blocking forms wait on the same completions.
  const auto again = a.api().leases().acquire("test", "work", deadline);
  EXPECT_EQ(again.outcome, lease::Acquisition::Outcome::held) << again.why;
  const auto more = test::numbered(43);
  const auto blocking = a.api().objects().write(std::span<const uint8_t>(more), write, deadline);
  EXPECT_TRUE(blocking.met);
  EXPECT_EQ(b.api().objects().read(blocking.id, {}, deadline).answer, store::FetchAnswer::ok);
  const auto second_claim = a.api().claims().retain(contract::RetentionClass::data, {blocking.id}, {a.id(), 2}, {}, deadline);
  EXPECT_TRUE(second_claim.finished) << second_claim.why;

  // The instant delete (step 7b): a's claim, observed, goes, and with it
  // every copy, the answer on the caller's strand; the blocking form waits
  // on the same completion. Each node has published an inventory referring to
  // nothing, whose owner stays registered; one with an owner and none published keeps its
  // copy.
  test::TestProvider nothing;
  nothing.answer.complete = true;
  for (auto* each : {&a, &b}) {
    each->dagda_node().register_reachability(domain::domain_v1, nothing);
    ASSERT_TRUE(each->dagda_node().publish_inventory());
  }
  const auto removed = on_strand<RemoveEvidence>(strand, [&](boost::asio::any_io_executor executor, Context::Objects::RemoveDone done) {
    a.api().objects().remove({id}, {{a.id(), 1}}, {}, deadline, executor, std::move(done));
  });
  EXPECT_TRUE(removed.finished) << removed.why;
  EXPECT_EQ(removed.state(a.id(), id), RemoveState::removed);
  EXPECT_EQ(removed.state(b.id(), id), RemoveState::removed);
  const auto blocking_removed = b.api().objects().remove({blocking.id}, {{a.id(), 2}}, {}, deadline);
  EXPECT_EQ(blocking_removed.removed(), 2u);
  EXPECT_FALSE(a.api().objects().has(blocking.id));
  for (auto* each : {&a, &b}) each->dagda_node().unregister_reachability(domain::domain_v1);

  // Arguments a contract refuses: no deadline, a dot with no sequence.
  EXPECT_THROW(a.api().objects().remove({id}, {}, {}, std::chrono::milliseconds(0)), std::invalid_argument);
  EXPECT_THROW(a.api().objects().read(id, {}, std::chrono::milliseconds(0)), std::invalid_argument);
  // The calls that take their deadline in the options refuse none as the others do: no call is without one.
  EXPECT_THROW((void)a.api().objects().write(id, std::span<const uint8_t>(data), write), std::invalid_argument);
  EXPECT_THROW(a.api().objects().write(id, store::Bytes(data.begin(), data.end()), write, strand, [](WriteEvidence) {}), std::invalid_argument);
  EXPECT_THROW((void)a.api().objects().read(id, ReadOptions{}), std::invalid_argument);
  EXPECT_THROW((void)a.api().objects().hydrate(id, ReadOptions{}), std::invalid_argument);
  EXPECT_THROW(a.api().claims().retain(contract::RetentionClass::data, {id}, {a.id(), 0}, {}, deadline), std::invalid_argument);
}

// Contract version 2's object forms, Macha's (the maintainer, 2026-11-14, the route: Context
// serves every store call Macha makes, with Macha's semantics): a write naming its
// id, hashed once; a blocking read and write on the caller's own thread, no worker
// hop, their deadline in the options and never without one; and one wait over
// many tickets, one barrier a place.
TEST(Context, VersionTwoServesMachasObjectForms) {
  Cluster cluster;
  ClusterNodeOptions options;
  options.store.replication = 2;
  options.store.write_copies = 2;
  struct Stages {
    std::mutex mutex;
    std::vector<std::thread::id> on;
  };
  auto stages = std::make_shared<Stages>();
  auto& a = cluster.add("a", [&] {
    auto out = options;
    out.store.read_trace = [stages](std::string_view) {
      std::lock_guard lock(stages->mutex);
      stages->on.push_back(std::this_thread::get_id());
    };
    return out;
  }());
  cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  const auto data = test::numbered(44);
  const auto id = store::object_id(data);
  WriteOptions write;
  write.ack_level = Durability::replicated;
  write.deadline = std::chrono::seconds(10);
  const auto written = a.api().objects().write(id, std::span<const uint8_t>(data), write);
  EXPECT_EQ(written.id, id);
  EXPECT_TRUE(written.met);
  // A wrong id is refused before anything is written.
  EXPECT_THROW((void)a.api().objects().write(store::object_id(test::numbered(45)), std::span<const uint8_t>(data), write), std::exception);

  {
    std::lock_guard lock(stages->mutex);
    stages->on.clear();
  }
  ReadOptions reading;
  reading.deadline = std::chrono::seconds(10);
  const auto read = a.api().objects().read(id, reading);
  ASSERT_NE(read.object, nullptr);
  EXPECT_EQ(read.end, store::ReadEnd::served);
  {
    std::lock_guard lock(stages->mutex);
    ASSERT_FALSE(stages->on.empty());
    EXPECT_NE(std::find(stages->on.begin(), stages->on.end(), std::this_thread::get_id()), stages->on.end()) << "a blocking read hopped to a worker";
  }

  // Deferred writes, then one wait over all their tickets.
  WriteOptions deferred = write;
  deferred.deferred = true;
  std::vector<Ticket> tickets;
  for (int n = 46; n < 50; ++n) {
    const auto bytes = test::numbered(n);
    tickets.push_back(a.api().objects().write(store::object_id(bytes), std::span<const uint8_t>(bytes), deferred).ticket);
  }
  const auto waited = a.api().tickets().wait(tickets, std::chrono::seconds(10));
  ASSERT_EQ(waited.size(), tickets.size());
  for (const auto& one : waited) EXPECT_TRUE(one.met);

  auto strand = boost::asio::make_strand(cluster.io().context);
  const auto many = on_strand<std::vector<WriteEvidence>>(strand, [&](boost::asio::any_io_executor executor, Context::Tickets::ManyDone done) {
    a.api().tickets().wait(tickets, std::chrono::seconds(10), executor, std::move(done));
  });
  ASSERT_EQ(many.size(), tickets.size());
  for (const auto& one : many) EXPECT_TRUE(one.met);
}

// Every call that may wait on another node or on room here has its caller's deadline (contract
// version 10; the maintainer, 2026-12-26, "All calls are bounded as per the laws"): the forms
// that took none are gone, and the forms with one are there.
template <class Objects>
constexpr bool objects_wait_without_a_deadline =
    requires(Objects& objects, const ObjectId& id, std::span<const uint8_t> data) { objects.put_here(id, data); } ||
    requires(Objects& objects, const ObjectId& id, std::span<const uint8_t> data) { objects.put_here(id, data, dannan::sched::FrameType::loader); } ||
    requires(Objects& objects, const ObjectId& id, std::span<const uint8_t> data) { objects.put_deferred_here(id, data); } ||
    requires(Objects& objects, const ObjectId& id, std::span<const uint8_t> data) { objects.put_deferred_here(id, data, dannan::sched::FrameType::loader); } ||
    requires(Objects& objects, const ObjectId& id, std::span<const uint8_t> data) { objects.cache_local(id, data); } ||
    requires(Objects& objects, const ObjectId& id) { objects.ensure_local(id); } ||
    requires(Objects& objects, const ObjectId& id) { objects.ensure_local(id, true); };

template <class Control>
constexpr bool control_waits_without_a_deadline = requires(Control& control, const ObjectId& id) { control.ensure_local(id); } ||
                                                  requires(Control& control, const std::vector<ObjectId>& ids) { control.offer(ids); };

template <class Devices>
constexpr bool devices_wait_without_a_deadline = requires(Devices& devices) { devices.admit_data(dannan::sched::FrameType::loader, 1, std::nullopt); };

template <class Objects, class Control>
constexpr bool deadline_forms_stand = requires(Objects& objects, Control& control, const ObjectId& id, std::span<const uint8_t> data,
                                               const std::vector<ObjectId>& ids, std::chrono::milliseconds deadline) {
  objects.put_here(id, data, dannan::sched::FrameType::loader, deadline);
  objects.put_deferred_here(id, data, dannan::sched::FrameType::loader, deadline);
  objects.cache_local(id, data, deadline);
  objects.ensure_local(id, ReadOptions{}, deadline);
  control.ensure_local(id, deadline);
  control.offer(ids, deadline);
};

TEST(Context, NoFormThatMayWaitGoesWithoutADeadline) {
  EXPECT_FALSE(objects_wait_without_a_deadline<Context::Objects>);
  EXPECT_FALSE(control_waits_without_a_deadline<Context::Control>);
  EXPECT_FALSE(devices_wait_without_a_deadline<Context::Devices>);
  EXPECT_TRUE((deadline_forms_stand<Context::Objects, Context::Control>));
}

// Contract version 2's filesystem forms, Macha's (distributed_store.hpp at f0597a4,
// the callers' map's filesystem and FUSE sections): a write durable here with the
// further copies owed, and its deferred form; the local view (pool, then cache);
// the cache written through and hydrated; a DATA object made local; claims here for
// what is held; and the reachability epoch a parked write retries on.
TEST(Context, VersionTwoServesMachasFilesystemForms) {
  Cluster cluster;
  ClusterNodeOptions options;
  options.store.replication = 2;
  options.store.write_copies = 2;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto& objects = a.api().objects();

  const auto here = test::numbered(70);
  const auto here_id = store::object_id(here);
  EXPECT_TRUE(objects.put_here(here_id, std::span<const uint8_t>(here), dannan::sched::FrameType::loader, std::chrono::seconds(10)));
  EXPECT_TRUE(objects.has(here_id));
  EXPECT_TRUE(objects.locally_available(here_id));

  const auto deferred = test::numbered(71);
  const auto deferred_id = store::object_id(deferred);
  const auto evidence = objects.put_deferred_here(deferred_id, std::span<const uint8_t>(deferred), dannan::sched::FrameType::loader, std::chrono::seconds(10));
  ASSERT_TRUE(evidence.ticket.valid());
  const auto waited = a.api().tickets().wait(evidence.ticket, std::chrono::seconds(10));
  ASSERT_TRUE(waited.has_value());
  EXPECT_NE(waited->on(a.id()), nullptr);

  // Made local on b from a, then held there.
  EXPECT_TRUE(b.api().objects().ensure_local(here_id, {}, std::chrono::seconds(10)).held);
  EXPECT_TRUE(b.api().objects().has(here_id));

  // Claims here: what a holds, claimed; the rest returned.
  const auto absent = store::object_id(test::numbered(72));
  const auto rest = a.api().claims().retain_data_here({here_id, absent}, {a.id(), 9});
  ASSERT_EQ(rest.size(), 1u);
  EXPECT_EQ(rest[0], absent);
  EXPECT_TRUE(a.api().claims().retained(contract::RetentionClass::data, here_id));

  // No cache configured here: nothing to hydrate into, nothing written through.
  EXPECT_EQ(objects.hydration_available(), a.dagda_node().store().hydration_available());
  EXPECT_EQ(objects.reachability_epoch(), a.dagda_node().store().reachability_epoch());
}

// Contract version 2's device forms, for Macha's own disk I/O (a torrent's reads and
// writes): DATA admission on the same credit and device reserve the store's own work
// takes, and the pool's service monitor fed and read, as Macha's MachaDiskIo did on
// NodeResources (the callers' map, ingest and torrent).
TEST(Context, VersionTwoAdmitsTheOwnersDiskIo) {
  Cluster cluster;
  auto& a = cluster.add("a");
  cluster.start_all();
  auto& devices = a.api().devices();

  const auto admitted = devices.admit_data(dannan::sched::FrameType::loader, 1024 * 1024, std::chrono::milliseconds(0));
  EXPECT_TRUE(admitted.has_value());
  EXPECT_THROW((void)devices.admit_data(dannan::sched::FrameType::control, 1, std::chrono::milliseconds(0)), std::invalid_argument);

  const auto before = devices.sample().operations;
  devices.note_io(std::chrono::milliseconds(3), 4096);
  EXPECT_EQ(devices.sample().operations, before + 1);
  EXPECT_EQ(devices.pressured(), a.dagda_node().data().service_monitor().pressured());
}

// Contract version 2's bare CONTROL forms, Macha's catalogue and metadata calls (the
// callers' map, Macha d53ddfe): held here and read back; a strict local put, durable,
// that offers and claims nothing; a fetch to local from a peer, verified, that claims
// nothing; and an offer to every node, writing no claim. Claims stay Claims::retain.
TEST(Context, VersionTwoServesMachasBareControlForms) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  const auto data = test::numbered(60);
  const auto id = store::object_id(data);
  EXPECT_FALSE(a.api().control().has(id));
  EXPECT_FALSE(a.api().control().get(id).has_value());
  EXPECT_TRUE(a.api().control().put(id, std::span<const uint8_t>(data)));
  EXPECT_TRUE(a.api().control().has(id));
  ASSERT_TRUE(a.api().control().get(id).has_value());
  EXPECT_EQ(*a.api().control().get(id), data);
  EXPECT_FALSE(b.api().control().has(id));
  EXPECT_FALSE(a.api().claims().retained(contract::RetentionClass::control, id));
  EXPECT_THROW((void)a.api().control().put(store::object_id(test::numbered(61)), std::span<const uint8_t>(data)), std::exception);

  // Fetched to b from a, nothing claimed.
  EXPECT_TRUE(b.api().control().ensure_local(id, std::chrono::seconds(10)).held);
  ASSERT_TRUE(b.api().control().get(id).has_value());
  EXPECT_EQ(*b.api().control().get(id), data);
  EXPECT_FALSE(b.api().claims().retained(contract::RetentionClass::control, id));
  EXPECT_FALSE(b.api().control().ensure_local(store::object_id(test::numbered(62)), std::chrono::seconds(10)).held);

  // Offered from a to every node, nothing claimed.
  const auto more = test::numbered(63);
  const auto more_id = store::object_id(more);
  ASSERT_TRUE(a.api().control().put(more_id, std::span<const uint8_t>(more)));
  const auto offered = a.api().control().offer({more_id}, std::chrono::seconds(10));
  EXPECT_EQ(offered.held_by, 2u);
  EXPECT_TRUE(b.api().control().has(more_id));
  EXPECT_FALSE(b.api().claims().retained(contract::RetentionClass::control, more_id));
  EXPECT_FALSE(a.api().claims().retained(contract::RetentionClass::control, more_id));
}

// Contract version 2's logical capacity, Macha's statfs (FileSystem::logical_capacity,
// filesystem.cpp:2412 at f0597a4; the Macha session's port, R2): over the active nodes
// that host extents, the water level at min(replication, nodes) replicas across failure
// domains, and their advertised used over that many replicas, never above the total. An
// edge node holding no extents is not in it; with no hosting node known, this node's
// own pool.
TEST(Context, VersionTwoGivesTheLogicalCapacityAsMachasStatfs) {
  Cluster cluster;
  ClusterNodeOptions options;
  options.store.replication = 2;
  options.store.write_copies = 2;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  auto edge_options = options;
  edge_options.hosts_extents = false;
  auto& c = cluster.add("c", edge_options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  const auto data = test::numbered(70);
  WriteOptions write;
  write.ack_level = Durability::replicated;
  write.deadline = std::chrono::seconds(10);
  ASSERT_TRUE(a.api().objects().write(store::object_id(data), std::span<const uint8_t>(data), write).met);

  // Two domains of one pool each at two replicas: one pool's worth of logical space.
  const auto expected_used = [&] { return (a.data().used() + b.data().used()) / 2; };
  for (auto* node : {&a, &b, &c}) {
    EXPECT_TRUE(test::wait_until([&] {
      const auto capacity = node->api().objects().logical_capacity();
      return capacity.total == options.limit && capacity.used == expected_used() && capacity.used > 0;
    })) << "total "
        << node->api().objects().logical_capacity().total << " used " << node->api().objects().logical_capacity().used << " expected " << expected_used();
  }

  // Alone, a node's figure is its own pool's.
  Cluster single;
  auto& d = single.add("d", options);
  single.start_all();
  EXPECT_TRUE(test::wait_until([&] {
    const auto capacity = d.api().objects().logical_capacity();
    return capacity.total == d.data().limit() && capacity.used == std::min(d.data().limit(), d.data().used());
  }));
}

// D6's case 25: the register map through the contract on a two-node cluster. A space opened
// on both nodes (HLC by default), a commit naming each key's version, the read and the list at
// the current view, a stale conditional write answered with the register found and nothing
// committed, the change between two heads with both sides, and the commit reaching the other
// node through acceptance, its HLC stamp admitted there.
TEST(Context, RegistersOpenCommitReadAndConflictOnATwoNodeCluster) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto deadline = std::chrono::milliseconds(10000);
  const auto bytes = [](std::string_view text) { return store::Bytes(text.begin(), text.end()); };

  const auto on_a = a.api().registers().open("test/registers", Context::Registers::defaults(), deadline);
  ASSERT_TRUE(on_a.opened) << on_a.why;
  const auto on_b = b.api().registers().open("test/registers", Context::Registers::defaults(), deadline);
  ASSERT_TRUE(on_b.opened) << on_b.why;
  ASSERT_EQ(on_a.space, on_b.space);
  const auto space = on_a.space;

  // An opened space has no decoded head until a read or a commit stands on one.
  const auto before = a.api().heads().read(space, HeadRead::converged, deadline).view;
  ASSERT_TRUE(before);
  const auto put = a.api().registers().commit(space, {heads::RegisterOp::put("k", bytes("v")), heads::RegisterOp::put("other", bytes("o"))}, deadline);
  ASSERT_TRUE(put.mutation.finished) << put.mutation.why;
  ASSERT_EQ(put.written.size(), 2u);
  const auto version = put.written.at("k");
  EXPECT_EQ(version.node, a.id());
  EXPECT_GT(dannan::contract::HlcStamp{version.stamp}.unix_ms(), 0u) << "an HLC stamp carries wall milliseconds";

  const auto read = a.api().registers().get(space, "k", deadline);
  ASSERT_TRUE(read.finished) << read.why;
  ASSERT_TRUE(read.value);
  EXPECT_EQ(read.value->value, bytes("v"));
  EXPECT_EQ(read.value->version(), version);
  EXPECT_FALSE(a.api().registers().get(space, "absent", deadline).value);

  const auto listed = a.api().registers().list(space, "", {}, 100, deadline);
  ASSERT_TRUE(listed.finished) << listed.why;
  EXPECT_EQ(listed.page.items.size(), 2u);

  // Expecting the key absent: refused on this node's view, the register found, nothing committed.
  const auto refused = a.api().registers().commit(space, {heads::RegisterOp::put("k", bytes("w"), {}, {}, heads::RegisterExpect::absent())}, deadline);
  EXPECT_FALSE(refused.mutation.finished);
  ASSERT_TRUE(refused.conflict);
  EXPECT_EQ(*refused.conflict, "k");
  ASSERT_TRUE(refused.found);
  EXPECT_EQ(refused.found->version(), version);
  EXPECT_EQ(a.api().registers().get(space, "k", deadline).value->value, bytes("v"));

  // The change from before the commit to now names both keys, with both sides.
  const auto after = a.api().heads().current(space).view;
  ASSERT_TRUE(after);
  const auto changes = a.api().registers().changed(space, {before->generation, before->hash}, {after->generation, after->hash}, "", {}, 100, deadline);
  ASSERT_TRUE(changes.finished) << changes.why;
  ASSERT_EQ(changes.page.items.size(), 2u);
  EXPECT_FALSE(changes.page.items[0].before);
  EXPECT_TRUE(changes.page.items[0].after);

  // The other node takes the commit through acceptance, its stamp admitted.
  EXPECT_TRUE(test::wait_until([&] {
    (void)b.api().heads().read(space, HeadRead::converged, deadline);
    const auto there = b.api().registers().get(space, "k", deadline);
    return there.finished && there.value && there.value->version() == version;
  })) << "b never held a's register";

  // A space never opened through registers() is named as such.
  heads::SpaceId unknown{};
  unknown.bytes.fill(0x33);
  const auto none = a.api().registers().get(unknown, "k", deadline);
  EXPECT_FALSE(none.finished);
  EXPECT_FALSE(none.why.empty());
}
// Exactly one way a mutation settled, and the flags agree with it (the coordinator, for Louhi,
// 2026-12-23): a host tells "refused, nothing written" from "may yet land" by `settled` alone.
void expect_settled(const MutationEvidence& got, MutationSettled want, const std::string& where) {
  EXPECT_EQ(got.settled, want) << where << ": " << got.why;
  EXPECT_EQ(got.finished, got.settled == MutationSettled::finished) << where;
  EXPECT_EQ(got.short_of_majority, got.settled == MutationSettled::short_of_majority) << where;
  EXPECT_EQ(got.stopped, got.settled == MutationSettled::stopped) << where;
  if (got.settled == MutationSettled::refused) {
    EXPECT_FALSE(got.outcome) << where << ": a refusal wrote nothing";
  }
}

// Each of the three ways to commit, Heads' mutate and mutate_delta and Registers' commit, says how
// it settled: finished, refused, or, its deadline answering first, may yet land.
TEST(Context, EveryCommitSaysHowItSettled) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto deadline = std::chrono::milliseconds(10000);
  const auto bytes = [](std::string_view text) { return store::Bytes(text.begin(), text.end()); };
  const auto opened = a.api().registers().open("test/settled", Context::Registers::defaults(), deadline);
  ASSERT_TRUE(opened.opened) << opened.why;
  ASSERT_TRUE(b.api().registers().open("test/settled", Context::Registers::defaults(), deadline).opened);
  const auto space = opened.space;

  expect_settled(a.api().registers().commit(space, {heads::RegisterOp::put("k", bytes("v"))}, deadline).mutation, MutationSettled::finished, "a commit");
  expect_settled(a.api().registers().commit(space, {heads::RegisterOp::put("k", bytes("w"), {}, {}, heads::RegisterExpect::absent())}, deadline).mutation,
                 MutationSettled::refused, "a conditional write refused");
  heads::SpaceId unknown{};
  unknown.bytes.fill(0x55);
  expect_settled(a.api().registers().commit(unknown, {heads::RegisterOp::put("k", bytes("v"))}, deadline).mutation, MutationSettled::refused,
                 "a register space never opened");
  const heads::MutationFactory never = [](const heads::State&) -> std::unique_ptr<heads::Mutation> { return nullptr; };
  expect_settled(a.api().heads().mutate(unknown, never, deadline), MutationSettled::refused, "mutate, no such space");
  expect_settled(a.api().heads().mutate_delta(unknown, never, deadline), MutationSettled::refused, "mutate_delta, no such space");

  // The spaces' thread held, each is answered by its deadline: the mutation may yet run.
  std::promise<void> release;
  auto released = release.get_future().share();
  std::promise<void> holding;
  ASSERT_TRUE(a.dagda_node().spaces()->submit([released, &holding] {
    holding.set_value();
    released.wait();
  }));
  holding.get_future().wait();
  const auto quick = std::chrono::milliseconds(50);
  auto committed = std::async(std::launch::async, [&] { return a.api().registers().commit(space, {heads::RegisterOp::put("k", bytes("x"))}, quick); });
  auto mutated = std::async(std::launch::async, [&] { return a.api().heads().mutate(space, never, quick); });
  auto delta = std::async(std::launch::async, [&] { return a.api().heads().mutate_delta(space, never, quick); });
  const auto by_deadline = [](auto& future) { return future.wait_for(std::chrono::seconds(30)) == std::future_status::ready; };
  const bool all = by_deadline(committed) && by_deadline(mutated) && by_deadline(delta);
  release.set_value();
  ASSERT_TRUE(all) << "a deadline did not answer while the spaces' thread was held";
  expect_settled(committed.get().mutation, MutationSettled::may_land, "Registers' commit past its deadline");
  expect_settled(mutated.get(), MutationSettled::may_land, "mutate past its deadline");
  expect_settled(delta.get(), MutationSettled::may_land, "mutate_delta past its deadline");
}

// The blocking forms wait for the asynchronous one's answer by the node's time, as its deadline is
// (the clock audit, 2026-12-13): with the spaces' thread busy and a stepped clock standing still,
// a blocking read with a short deadline is not given up when the real clock passes it and the
// completion margin, and it answers once the thread is free.
TEST(Context, ABlockingFormWaitsOnTheNodesClock) {
  dannan::test::SteppedTime time;
  Cluster cluster;
  ClusterNodeOptions stepped;
  stepped.time = &time;
  auto& a = cluster.add("a", stepped);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  std::promise<void> release;
  auto released = release.get_future().share();
  std::promise<void> holding;
  ASSERT_TRUE(a.dagda_node().spaces()->submit([released, &holding] {
    holding.set_value();
    released.wait();
  }));
  holding.get_future().wait();
  auto read = std::async(std::launch::async, [&] { return a.api().heads().read(heads::SpaceId{}, HeadRead::converged, std::chrono::milliseconds(10)); });
  EXPECT_EQ(read.wait_for(std::chrono::seconds(6)), std::future_status::timeout) << "the blocking form gave up on the real clock";
  release.set_value();
  ASSERT_EQ(read.wait_for(std::chrono::seconds(10)), std::future_status::ready);
  const auto answer = read.get();
  EXPECT_FALSE(answer.finished);
}

// Every call is bounded by its caller's figure (the maintainer, 2026-12-26), the blocking forms by no
// margin past it: with the spaces' thread held and the clock a little short of the deadline, the
// evidence is already in the caller's hands.
TEST(Context, ABlockingFormHasItsEvidenceInsideTheDeadline) {
  dannan::test::SteppedTime time;
  Cluster cluster;
  ClusterNodeOptions stepped;
  stepped.time = &time;
  auto& a = cluster.add("a", stepped);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  std::promise<void> release;
  auto released = release.get_future().share();
  std::promise<void> holding;
  ASSERT_TRUE(a.dagda_node().spaces()->submit([released, &holding] {
    holding.set_value();
    released.wait();
  }));
  holding.get_future().wait();
  const heads::MutationFactory never = [](const heads::State&) -> std::unique_ptr<heads::Mutation> { return nullptr; };
  std::promise<void> calling;
  auto mutated = std::async(std::launch::async, [&] {
    calling.set_value();
    return a.api().heads().mutate(heads::SpaceId{}, never, std::chrono::milliseconds(10000));
  });
  calling.get_future().wait();
  // The call takes its end time some moments after `calling`: the clock is moved on until it is
  // seen to have been counted, and never by the whole deadline after that.
  bool answered = false;
  for (int step = 0; step < 99 && !answered; ++step) {
    time.advance(std::chrono::milliseconds(100));
    answered = mutated.wait_for(std::chrono::milliseconds(20)) == std::future_status::ready;
  }
  answered = answered || mutated.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
  if (!answered) time.advance(std::chrono::seconds(20));
  release.set_value();
  EXPECT_TRUE(answered) << "9.9 s of a 10 s deadline had passed";
  expect_settled(mutated.get(), MutationSettled::may_land, "mutate, its deadline near");
}

// The completion itself held up: every thread of the executor is busy, so nothing posted runs. The
// caller is answered at its figure all the same, and not a margin later.
TEST(Context, ABlockingFormEndsAtTheDeadlineWhateverHoldsItsCompletion) {
  dannan::test::SteppedTime time;
  Cluster cluster;
  ClusterNodeOptions stepped;
  stepped.time = &time;
  auto& a = cluster.add("a", stepped);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  std::promise<void> release;
  auto released = release.get_future().share();
  const auto executor = a.context().time().executor();
  // One more is posted until one does not get a thread.
  size_t held = 0;
  for (bool ran = true; ran && held < 256; ++held) {
    auto inside = std::make_shared<std::promise<void>>();
    auto entered = inside->get_future();
    boost::asio::post(executor, [inside, released] {
      inside->set_value();
      released.wait();
    });
    ran = entered.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
  }
  std::promise<void> calling;
  auto mutated = std::async(std::launch::async, [&] {
    calling.set_value();
    return a.api().heads().mutate(
        heads::SpaceId{}, [](const heads::State&) -> std::unique_ptr<heads::Mutation> { return nullptr; }, std::chrono::milliseconds(1000));
  });
  calling.get_future().wait();
  // Stepped so that the whole deadline passes and never the margin there was: 3 s at most.
  bool answered = false;
  for (int step = 0; step < 6 && !answered; ++step) {
    time.advance(std::chrono::milliseconds(500));
    answered = mutated.wait_for(std::chrono::milliseconds(1500)) == std::future_status::ready;
  }
  if (!answered) time.advance(std::chrono::seconds(20));
  release.set_value();
  EXPECT_TRUE(answered) << "the caller waited past its deadline for a completion nothing could run";
  expect_settled(mutated.get(), MutationSettled::may_land, "mutate, its completion held up");
}

// A hosted owner reads its own tree-shaped space through the contract (Ilmarinen, 2026-11-30, the
// maintainer: 0.5.1): one key, and a page under a prefix, through the space's own node store, on
// the spaces' thread and completed on the caller's executor, at the current view or at a named
// head. The register map is the owner here, its tree passed as any owner passes its own.
TEST(Context, AnOwnerReadsItsOwnTreeAtAViewOrANamedHead) {
  Cluster cluster;
  auto& a = cluster.add("a");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto deadline = std::chrono::milliseconds(10000);
  const auto bytes = [](std::string_view text) { return store::Bytes(text.begin(), text.end()); };
  auto options = Context::Registers::defaults();
  options.hlc = &a.context().hlc();
  const dannan::test::SteppedWall owner_wall;
  const dannan::test::SteppedTime owner_time;
  const heads::RegisterMap owner(options, owner_wall, owner_time);
  const auto& tree = owner.tree();
  const auto executor = a.context().time().executor();
  const auto wait = [](auto& future) { return future.wait_for(std::chrono::seconds(30)) == std::future_status::ready; };

  const auto opened = a.api().registers().open("test/owner-reads", Context::Registers::defaults(), deadline);
  ASSERT_TRUE(opened.opened) << opened.why;
  const auto space = opened.space;
  ASSERT_TRUE(a.api().heads().read(space, HeadRead::converged, deadline).view);
  ASSERT_TRUE(a.api()
                  .registers()
                  .commit(space,
                          {heads::RegisterOp::put("p/1", bytes("a")), heads::RegisterOp::put("p/2", bytes("b")), heads::RegisterOp::put("q/1", bytes("c"))},
                          deadline)
                  .mutation.finished);

  std::promise<HeadLookup<heads::Register>> looked;
  auto looked_future = looked.get_future();
  a.api().heads().lookup(tree, space, std::nullopt, "p/2", deadline, executor, [&](HeadLookup<heads::Register> read) { looked.set_value(std::move(read)); });
  ASSERT_TRUE(wait(looked_future));
  const auto found = looked_future.get();
  ASSERT_TRUE(found.finished) << found.why;
  ASSERT_TRUE(found.value);
  EXPECT_EQ(found.value->value, bytes("b"));
  const auto head = found.at;

  std::promise<HeadListing<heads::Register>> listed;
  auto listed_future = listed.get_future();
  a.api().heads().list(tree, space, std::nullopt, "p/", {}, 100, deadline, executor,
                       [&](HeadListing<heads::Register> read) { listed.set_value(std::move(read)); });
  ASSERT_TRUE(wait(listed_future));
  const auto page = listed_future.get();
  ASSERT_TRUE(page.finished) << page.why;
  ASSERT_EQ(page.page.items.size(), 2u);
  EXPECT_EQ(page.page.items[0].first, "p/1");
  EXPECT_EQ(page.page.items[1].first, "p/2");
  EXPECT_EQ(page.page.stopped, dannan::sched::Stop::end);

  // The space moves on; a read at the earlier head still answers what it held.
  ASSERT_TRUE(a.api().registers().commit(space, {heads::RegisterOp::put("p/2", bytes("changed"))}, deadline).mutation.finished);
  std::promise<HeadLookup<heads::Register>> then;
  auto then_future = then.get_future();
  a.api().heads().lookup(tree, space, head, "p/2", deadline, executor, [&](HeadLookup<heads::Register> read) { then.set_value(std::move(read)); });
  ASSERT_TRUE(wait(then_future));
  const auto earlier = then_future.get();
  ASSERT_TRUE(earlier.finished) << earlier.why;
  EXPECT_EQ(earlier.value->value, bytes("b"));
  EXPECT_EQ(earlier.at, head);

  // Absent keys and unknown spaces.
  std::promise<HeadLookup<heads::Register>> absent;
  auto absent_future = absent.get_future();
  a.api().heads().lookup(tree, space, std::nullopt, "p/9", deadline, executor, [&](HeadLookup<heads::Register> read) { absent.set_value(std::move(read)); });
  ASSERT_TRUE(wait(absent_future));
  const auto none = absent_future.get();
  EXPECT_TRUE(none.finished) << none.why;
  EXPECT_FALSE(none.value);
  heads::SpaceId unknown{};
  unknown.bytes.fill(0x44);
  std::promise<HeadLookup<heads::Register>> missing;
  auto missing_future = missing.get_future();
  a.api().heads().lookup(tree, unknown, std::nullopt, "p/1", deadline, executor, [&](HeadLookup<heads::Register> read) { missing.set_value(std::move(read)); });
  ASSERT_TRUE(wait(missing_future));
  const auto refused = missing_future.get();
  EXPECT_FALSE(refused.finished);
  EXPECT_FALSE(refused.why.empty());
}

// Get and list at a named head (Louhi, 2026-11-23: a host loads at one head and chains watch
// notices on from it). A read names the head it was at; reads at that head keep answering
// what it held after the space moves on, while the current view answers the new values; a
// head this node does not hold answers unfinished, saying so.
TEST(Context, RegistersReadAtANamedHeadWhileTheSpaceMovesOn) {
  Cluster cluster;
  auto& a = cluster.add("a");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto deadline = std::chrono::milliseconds(10000);
  const auto bytes = [](std::string_view text) { return store::Bytes(text.begin(), text.end()); };

  const auto opened = a.api().registers().open("test/registers-at", Context::Registers::defaults(), deadline);
  ASSERT_TRUE(opened.opened) << opened.why;
  const auto space = opened.space;
  ASSERT_TRUE(a.api().heads().read(space, HeadRead::converged, deadline).view);

  const auto first = a.api().registers().commit(space, {heads::RegisterOp::put("k", bytes("one")), heads::RegisterOp::put("p/1", bytes("x"))}, deadline);
  ASSERT_TRUE(first.mutation.finished) << first.mutation.why;
  const auto loaded = a.api().registers().get(space, "k", deadline);
  ASSERT_TRUE(loaded.finished) << loaded.why;
  ASSERT_TRUE(loaded.value);
  EXPECT_EQ(loaded.value->value, bytes("one"));
  const auto head = loaded.at;
  const auto now = a.api().heads().current(space).view;
  ASSERT_TRUE(now);
  EXPECT_EQ(head, (heads::HeadIdentity{now->generation, now->hash})) << "a read names the head it was at";

  const auto second = a.api().registers().commit(space, {heads::RegisterOp::put("k", bytes("two")), heads::RegisterOp::put("p/2", bytes("y"))}, deadline);
  ASSERT_TRUE(second.mutation.finished) << second.mutation.why;

  const auto current = a.api().registers().get(space, "k", deadline);
  ASSERT_TRUE(current.finished) << current.why;
  EXPECT_EQ(current.value->value, bytes("two"));
  EXPECT_NE(current.at, head);

  const auto then = a.api().registers().get_at(space, head, "k", deadline);
  ASSERT_TRUE(then.finished) << then.why;
  ASSERT_TRUE(then.value);
  EXPECT_EQ(then.value->value, bytes("one"));
  EXPECT_EQ(then.at, head);
  EXPECT_FALSE(a.api().registers().get_at(space, head, "p/2", deadline).value) << "p/2 was written after the head";
  const auto with_flag = a.api().registers().get_register_at(space, head, "k", deadline);
  ASSERT_TRUE(with_flag.finished) << with_flag.why;
  EXPECT_EQ(with_flag.value->value, bytes("one"));

  const auto listed = a.api().registers().list_at(space, head, "p/", {}, 100, deadline);
  ASSERT_TRUE(listed.finished) << listed.why;
  ASSERT_EQ(listed.page.items.size(), 1u);
  EXPECT_EQ(listed.page.items[0].first, "p/1");
  EXPECT_EQ(listed.at, head);
  EXPECT_EQ(a.api().registers().list(space, "p/", {}, 100, deadline).page.items.size(), 2u);

  heads::HeadIdentity never;
  never.generation = head.generation + 1000;
  never.hash.bytes.fill(0x5a);
  const auto missing = a.api().registers().get_at(space, never, "k", deadline);
  EXPECT_FALSE(missing.finished);
  EXPECT_FALSE(missing.why.empty());
}

}  // namespace
}  // namespace dagda
