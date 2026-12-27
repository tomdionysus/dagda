//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A Context a host holds across Node::stop() (0.8.6's known issue). The Context lives as long as
// the node; a call on a node that is not open, or is stopping, answers through its own outcome,
// "the node is stopping", and an asynchronous one completes on the caller's executor, never
// inline. None crashes.

#include <gtest/gtest.h>

#include <atomic>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <chrono>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "dagda/context.h"
#include "dagda/heads/operation_hold.h"
#include "dagda/node.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/heads_space.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace dagda {
namespace {

using test::Cluster;
using test::ClusterNodeOptions;

const std::string stopping = "the node is stopping";

// Calls `call` from inside `strand`, handing it a completion that records whether it ran on
// that strand after the call had returned, as context_test.cpp's helper of the same name.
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

// The forms that put under a writer's hold, the hold taken before the stop and kept past it.
TEST(ContextAfterStop, APutUnderAHoldIsRefusedByName) {
  Cluster cluster;
  auto& a = cluster.add("a");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto deadline = std::chrono::milliseconds(10000);
  auto strand = boost::asio::make_strand(cluster.io().context);
  Context& api = a.api();
  const auto opened = api.heads().open(test::founded_spec("test/after-stop-hold"), deadline);
  ASSERT_TRUE(opened.opened) << opened.why;
  const auto read = api.heads().read(opened.space, HeadRead::converged, deadline);
  ASSERT_TRUE(read.view) << read.why;
  const auto held = api.heads().hold(opened.space, *read.view);
  ASSERT_TRUE(held.hold) << held.why;
  a.dagda_node().stop();

  auto& hold = *held.hold;
  const store::Bytes data{1, 2, 3, 4};
  const auto id = store::object_id(data);
  WriteOptions options;
  options.deadline = deadline;
  EXPECT_TRUE(on_strand<WriteEvidence>(strand, [&](boost::asio::any_io_executor executor, Context::Objects::WriteDone done) {
                api.objects().write(hold, data, options, deadline, executor, std::move(done));
              }).lost);
  EXPECT_TRUE(on_strand<WriteEvidence>(strand, [&](boost::asio::any_io_executor executor, Context::Objects::WriteDone done) {
                api.objects().write(hold, id, data, options, executor, std::move(done));
              }).lost);
  EXPECT_TRUE(api.objects().write(hold, std::span<const uint8_t>(data), options, deadline).lost);
  EXPECT_TRUE(api.objects().write(hold, id, std::span<const uint8_t>(data), options).lost);
  EXPECT_EQ(api.control().put(hold, id, data, deadline).why, stopping);
  EXPECT_EQ(
      on_strand<store::ControlOffer>(strand, [&](boost::asio::any_io_executor executor,
                                                 Context::Control::OfferDone done) { api.control().offer(hold, {id}, deadline, executor, std::move(done)); })
          .why,
      stopping);
  EXPECT_EQ(api.control().offer(hold, {id}, deadline).why, stopping);
}

// Every call that touches the node's parts, made through a Context taken before the stop,
// answers refused, and the asynchronous forms complete on the caller's strand. The calls that
// touch no part (the version check, the domains, the space ids, the register clock) still answer.
TEST(ContextAfterStop, EveryCallOnAStoppedNodeIsRefusedAndNoneCrashes) {
  Cluster cluster;
  auto& a = cluster.add("a");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto deadline = std::chrono::milliseconds(10000);
  auto strand = boost::asio::make_strand(cluster.io().context);
  auto register_options = Context::Registers::defaults();
  register_options.hlc = &a.context().hlc();
  const dannan::test::SteppedWall owner_wall;
  const dannan::test::SteppedTime owner_time;
  const heads::RegisterMap owner(register_options, owner_wall, owner_time);
  const auto& tree = owner.tree();
  const store::Bytes data{1, 2, 3, 4};
  const auto id = store::object_id(data);
  const contract::RetentionDot dot{a.id(), 1};
  const lease::Lease mine{a.id(), 1, 0};
  const heads::MutationFactory nothing = [](const heads::State&) { return std::unique_ptr<heads::Mutation>(); };
  const heads::HeadIdentity head{};

  // Taken before the stop, as a host holds it.
  Context& api = a.api();
  const auto space = api.heads().id_of("test/after-stop");
  a.dagda_node().stop();
  ASSERT_FALSE(a.dagda_node().running());

  // What touches no part.
  EXPECT_EQ(api.version(), context_version);
  EXPECT_TRUE(api.check_version(context_version).accepted);
  EXPECT_NO_THROW(api.require_version(context_version));
  EXPECT_EQ(api.domains().list().size(), 1u);
  EXPECT_EQ(api.heads().id_of("test/after-stop"), space);
  EXPECT_GT(api.registers().now(), 0);

  // A restore.
  EXPECT_EQ(api.state_restored().why, stopping);
  EXPECT_FALSE(api.clear_state_restored({}));

  // Objects.
  WriteOptions write;
  const auto written = on_strand<WriteEvidence>(strand, [&](boost::asio::any_io_executor executor, Context::Objects::WriteDone done) {
    api.objects().write(data, write, deadline, executor, std::move(done));
  });
  EXPECT_TRUE(written.lost);
  EXPECT_FALSE(written.met);
  EXPECT_TRUE(api.objects().write(std::span<const uint8_t>(data), write, deadline).lost);
  const auto read = on_strand<ReadResult>(
      strand, [&](boost::asio::any_io_executor executor, Context::Objects::ReadDone done) { api.objects().read(id, {}, deadline, executor, std::move(done)); });
  EXPECT_FALSE(read.object);
  EXPECT_EQ(read.end, store::ReadEnd::unavailable);
  EXPECT_EQ(api.objects().read(id, {}, deadline).end, store::ReadEnd::unavailable);
  const auto named = on_strand<WriteEvidence>(strand, [&](boost::asio::any_io_executor executor, Context::Objects::WriteDone done) {
    api.objects().write(id, data, write, executor, std::move(done));
  });
  EXPECT_TRUE(named.lost);
  EXPECT_EQ(named.id, id);
  EXPECT_TRUE(api.objects().write(id, std::span<const uint8_t>(data), write).lost);
  EXPECT_EQ(api.objects().read(id, ReadOptions{}).end, store::ReadEnd::unavailable);
  EXPECT_FALSE(api.objects().put_here(id, data));
  EXPECT_TRUE(api.objects().put_deferred_here(id, data).lost);
  EXPECT_FALSE(api.objects().put_here(id, data, dannan::sched::FrameType::loader, deadline));
  EXPECT_TRUE(api.objects().put_deferred_here(id, data, dannan::sched::FrameType::loader, deadline).lost);
  EXPECT_FALSE(api.objects().locally_available(id));
  EXPECT_FALSE(api.objects().cache_local(id, data));
  EXPECT_FALSE(api.objects().hydration_available());
  EXPECT_FALSE(api.objects().hydrate(id));
  EXPECT_FALSE(api.objects().ensure_local(id));
  const auto data_local = on_strand<store::DataLocal>(strand, [&](boost::asio::any_io_executor executor, Context::Objects::LocalDone done) {
    api.objects().ensure_local(id, {}, deadline, executor, std::move(done));
  });
  EXPECT_FALSE(data_local.held);
  EXPECT_EQ(data_local.why, stopping);
  EXPECT_EQ(api.objects().ensure_local(id, {}, deadline).why, stopping);
  EXPECT_EQ(api.objects().reachability_epoch(), 0u);
  EXPECT_FALSE(api.objects().has(id));
  (void)api.objects().logical_capacity();
  const auto copies = on_strand<store::DistributedStore::CopyCount>(
      strand, [&](boost::asio::any_io_executor executor, Context::Objects::CopiesDone done) { api.objects().copies(id, deadline, executor, std::move(done)); });
  EXPECT_EQ(copies.id, id);
  EXPECT_EQ(copies.held, 0u);
  EXPECT_EQ(api.objects().copies(id, deadline).held, 0u);
  const auto removed = on_strand<RemoveEvidence>(strand, [&](boost::asio::any_io_executor executor, Context::Objects::RemoveDone done) {
    api.objects().remove({id}, {{a.id(), 1}}, {}, deadline, executor, std::move(done));
  });
  EXPECT_FALSE(removed.finished);
  EXPECT_EQ(removed.why, stopping);
  EXPECT_EQ(api.objects().remove({id}, {{a.id(), 1}}, {}, deadline).why, stopping);

  // Claims.
  const auto claimed = on_strand<ClaimEvidence>(strand, [&](boost::asio::any_io_executor executor, Context::Claims::Done done) {
    api.claims().retain(contract::RetentionClass::data, {id}, dot, {}, deadline, executor, std::move(done));
  });
  EXPECT_FALSE(claimed.finished);
  EXPECT_EQ(claimed.why, stopping);
  EXPECT_EQ(api.claims().retain(contract::RetentionClass::data, {id}, dot, {}, deadline).why, stopping);
  EXPECT_FALSE(api.claims().retained(contract::RetentionClass::data, id));
  EXPECT_EQ(api.claims().retain_data_here({id, id}, dot), std::vector<ObjectId>{id});

  // Leases.
  const auto acquired = on_strand<lease::Acquisition>(strand, [&](boost::asio::any_io_executor executor, Context::Leases::Done done) {
    api.leases().acquire("test", "work", deadline, executor, std::move(done));
  });
  EXPECT_EQ(acquired.outcome, lease::Acquisition::Outcome::failed);
  EXPECT_EQ(acquired.why, stopping);
  EXPECT_EQ(api.leases().acquire("test", "work", deadline).why, stopping);
  const auto taken = on_strand<lease::Acquisition>(strand, [&](boost::asio::any_io_executor executor, Context::Leases::Done done) {
    api.leases().take_over("test", "work", deadline, executor, std::move(done));
  });
  EXPECT_EQ(taken.outcome, lease::Acquisition::Outcome::failed);
  EXPECT_EQ(taken.why, stopping);
  EXPECT_EQ(api.leases().take_over("test", "work", deadline).why, stopping);
  const auto released = on_strand<lease::Release>(strand, [&](boost::asio::any_io_executor executor, Context::Leases::Released done) {
    api.leases().release("test", "work", mine, deadline, executor, std::move(done));
  });
  EXPECT_FALSE(released.released);
  EXPECT_EQ(released.why, stopping);
  EXPECT_EQ(api.leases().release("test", "work", mine, deadline).why, stopping);
  // Nothing was written, and the node says so as a value too (contract version 9).
  EXPECT_EQ(acquired.settled, lease::Settled::refused) << lease::settled_name(acquired.settled);
  EXPECT_EQ(taken.settled, lease::Settled::refused) << lease::settled_name(taken.settled);
  EXPECT_EQ(released.settled, lease::Settled::refused) << lease::settled_name(released.settled);
  EXPECT_FALSE(api.leases().read("test", "work"));
  const auto standing = api.leases().standing("test", "work", mine);
  EXPECT_FALSE(standing.holds);
  EXPECT_EQ(standing.why, stopping);

  // Heads.
  const auto opened = on_strand<SpaceOpened>(strand, [&](boost::asio::any_io_executor executor, Context::Heads::Opened done) {
    api.heads().open(owner.spec("test/after-stop"), deadline, executor, std::move(done));
  });
  EXPECT_FALSE(opened.opened);
  EXPECT_EQ(opened.why, stopping);
  EXPECT_EQ(api.heads().open(owner.spec("test/after-stop"), deadline).why, stopping);
  EXPECT_EQ(api.heads().current(space).why, stopping);
  const auto head_read = on_strand<HeadReadEvidence>(strand, [&](boost::asio::any_io_executor executor, Context::Heads::Read done) {
    api.heads().read(space, HeadRead::current, deadline, executor, std::move(done));
  });
  EXPECT_FALSE(head_read.finished);
  EXPECT_EQ(head_read.why, stopping);
  EXPECT_EQ(api.heads().read(space, HeadRead::current, deadline).why, stopping);
  const auto mutated = on_strand<MutationEvidence>(strand, [&](boost::asio::any_io_executor executor, Context::Heads::Committed done) {
    api.heads().mutate(space, nothing, deadline, executor, std::move(done));
  });
  EXPECT_FALSE(mutated.finished);
  EXPECT_EQ(mutated.why, stopping);
  EXPECT_EQ(api.heads().mutate(space, nothing, deadline).why, stopping);
  const auto delta = on_strand<MutationEvidence>(strand, [&](boost::asio::any_io_executor executor, Context::Heads::Committed done) {
    api.heads().mutate_delta(space, nothing, deadline, executor, std::move(done));
  });
  EXPECT_EQ(delta.why, stopping);
  EXPECT_EQ(api.heads().mutate_delta(space, nothing, deadline).why, stopping);
  const auto heads_of = api.heads().heads(space);
  EXPECT_FALSE(heads_of.known);
  EXPECT_EQ(heads_of.why, stopping);
  const auto watched = api.heads().watch(space, strand, [](heads::HeadMoved) { ADD_FAILURE() << "a stopped node told a move"; });
  EXPECT_FALSE(watched.watching);
  EXPECT_EQ(watched.why, stopping);
  api.heads().unwatch(space, 1);
  const auto caught_up = on_strand<CaughtUp>(strand, [&](boost::asio::any_io_executor executor, std::function<void(CaughtUp)> done) {
    api.heads().caught_up(space, heads::Freshness::table, deadline, executor, std::move(done));
  });
  EXPECT_FALSE(caught_up.finished);
  EXPECT_FALSE(caught_up.caught_up);
  EXPECT_EQ(caught_up.why, stopping);
  const auto caught_up_watch = api.heads().watch_caught_up(space, strand, [](CaughtUp) { ADD_FAILURE() << "a stopped node told a catch-up"; });
  EXPECT_FALSE(caught_up_watch.watching);
  EXPECT_EQ(caught_up_watch.why, stopping);
  api.heads().unwatch_caught_up(space, 1);
  EXPECT_EQ(api.heads().restored(space).why, stopping);
  const auto restored_watch = api.heads().watch_restored(space, strand, [](heads::RestoreMark) { ADD_FAILURE() << "a stopped node told a restore"; });
  EXPECT_FALSE(restored_watch.watching);
  EXPECT_EQ(restored_watch.why, stopping);
  api.heads().unwatch_restored(space, 1);
  EXPECT_FALSE(api.heads().clear_restored(space, {}));
  dannan::sched::Budget budget;
  const auto changes = api.heads().changed(tree, space, head, head, {}, budget);
  EXPECT_FALSE(changes.finished);
  EXPECT_EQ(changes.why, stopping);
  const auto looked =
      on_strand<HeadLookup<heads::Register>>(strand, [&](boost::asio::any_io_executor executor, std::function<void(HeadLookup<heads::Register>)> done) {
        api.heads().lookup(tree, space, std::nullopt, "k", deadline, executor, std::move(done));
      });
  EXPECT_FALSE(looked.finished);
  EXPECT_EQ(looked.why, stopping);
  const auto listed =
      on_strand<HeadListing<heads::Register>>(strand, [&](boost::asio::any_io_executor executor, std::function<void(HeadListing<heads::Register>)> done) {
        api.heads().list(tree, space, std::nullopt, "", {}, 10, deadline, executor, std::move(done));
      });
  EXPECT_FALSE(listed.finished);
  EXPECT_EQ(listed.why, stopping);

  // Registers.
  const auto register_opened = on_strand<SpaceOpened>(strand, [&](boost::asio::any_io_executor executor, Context::Registers::Opened done) {
    api.registers().open("test/after-stop", Context::Registers::defaults(), deadline, executor, std::move(done));
  });
  EXPECT_FALSE(register_opened.opened);
  EXPECT_EQ(register_opened.why, stopping);
  EXPECT_EQ(api.registers().open("test/after-stop", Context::Registers::defaults(), deadline).why, stopping);
  const auto committed = on_strand<RegisterEvidence>(strand, [&](boost::asio::any_io_executor executor, Context::Registers::Committed done) {
    api.registers().commit(space, {}, deadline, executor, std::move(done));
  });
  EXPECT_EQ(committed.mutation.why, stopping);
  EXPECT_EQ(api.registers().commit(space, {}, deadline).mutation.why, stopping);
  const auto got = on_strand<RegisterRead>(strand, [&](boost::asio::any_io_executor executor, Context::Registers::Read done) {
    api.registers().get(space, "k", deadline, executor, std::move(done));
  });
  EXPECT_FALSE(got.finished);
  EXPECT_EQ(got.why, stopping);
  EXPECT_EQ(api.registers().get(space, "k", deadline).why, stopping);
  const auto got_register = on_strand<RegisterRead>(strand, [&](boost::asio::any_io_executor executor, Context::Registers::Read done) {
    api.registers().get_register(space, "k", deadline, executor, std::move(done));
  });
  EXPECT_EQ(got_register.why, stopping);
  EXPECT_EQ(api.registers().get_register(space, "k", deadline).why, stopping);
  const auto register_list = on_strand<RegisterList>(strand, [&](boost::asio::any_io_executor executor, Context::Registers::Listed done) {
    api.registers().list(space, "", {}, 10, deadline, executor, std::move(done));
  });
  EXPECT_EQ(register_list.why, stopping);
  EXPECT_EQ(api.registers().list(space, "", {}, 10, deadline).why, stopping);
  const auto got_at = on_strand<RegisterRead>(strand, [&](boost::asio::any_io_executor executor, Context::Registers::Read done) {
    api.registers().get_at(space, head, "k", deadline, executor, std::move(done));
  });
  EXPECT_EQ(got_at.why, stopping);
  EXPECT_EQ(api.registers().get_at(space, head, "k", deadline).why, stopping);
  const auto got_register_at = on_strand<RegisterRead>(strand, [&](boost::asio::any_io_executor executor, Context::Registers::Read done) {
    api.registers().get_register_at(space, head, "k", deadline, executor, std::move(done));
  });
  EXPECT_EQ(got_register_at.why, stopping);
  EXPECT_EQ(api.registers().get_register_at(space, head, "k", deadline).why, stopping);
  const auto listed_at = on_strand<RegisterList>(strand, [&](boost::asio::any_io_executor executor, Context::Registers::Listed done) {
    api.registers().list_at(space, head, "", {}, 10, deadline, executor, std::move(done));
  });
  EXPECT_EQ(listed_at.why, stopping);
  EXPECT_EQ(api.registers().list_at(space, head, "", {}, 10, deadline).why, stopping);
  const auto register_changes = on_strand<RegisterChanges>(strand, [&](boost::asio::any_io_executor executor, Context::Registers::Changed done) {
    api.registers().changed(space, head, head, "", {}, 10, deadline, executor, std::move(done));
  });
  EXPECT_EQ(register_changes.why, stopping);
  EXPECT_EQ(api.registers().changed(space, head, head, "", {}, 10, deadline).why, stopping);

  // Tickets: none is known.
  const Ticket ticket{};
  EXPECT_FALSE(api.tickets().status(ticket));
  const auto waited = on_strand<std::optional<WriteEvidence>>(
      strand, [&](boost::asio::any_io_executor executor, Context::Tickets::Done done) { api.tickets().wait(ticket, deadline, executor, std::move(done)); });
  EXPECT_FALSE(waited);
  EXPECT_FALSE(api.tickets().wait(ticket, deadline));
  const auto completed = on_strand<std::optional<WriteEvidence>>(strand, [&](boost::asio::any_io_executor executor, Context::Tickets::Done done) {
    api.tickets().wait_complete(ticket, deadline, executor, std::move(done));
  });
  EXPECT_FALSE(completed);
  EXPECT_FALSE(api.tickets().wait_complete(ticket, deadline));
  const std::vector<Ticket> tickets{ticket, ticket};
  const auto many = on_strand<std::vector<WriteEvidence>>(strand, [&](boost::asio::any_io_executor executor, Context::Tickets::ManyDone done) {
    api.tickets().wait(tickets, deadline, executor, std::move(done));
  });
  ASSERT_EQ(many.size(), 2u);
  EXPECT_TRUE(many[0].settled);
  const auto many_blocking = api.tickets().wait(tickets, deadline);
  ASSERT_EQ(many_blocking.size(), 2u);
  EXPECT_TRUE(many_blocking[1].settled);

  // Activity.
  api.activity().note(dannan::sched::WorkClass::foreground);
  api.activity().note(dannan::sched::FrameType::foreground, 1);
  EXPECT_EQ(api.activity().idle_for(dannan::sched::WorkClass::foreground), std::chrono::milliseconds(0));
  EXPECT_EQ(api.activity().take_bytes(dannan::sched::FrameType::foreground), 0u);

  // Control.
  EXPECT_FALSE(api.control().has(id));
  EXPECT_FALSE(api.control().get(id));
  EXPECT_FALSE(api.control().put(id, data));
  EXPECT_FALSE(api.control().ensure_local(id));
  const auto made_local = on_strand<store::ControlLocal>(strand, [&](boost::asio::any_io_executor executor, Context::Control::LocalDone done) {
    api.control().ensure_local(id, deadline, executor, std::move(done));
  });
  EXPECT_FALSE(made_local.held);
  EXPECT_EQ(made_local.why, stopping);
  EXPECT_EQ(api.control().ensure_local(id, deadline).why, stopping);
  EXPECT_EQ(api.control().offer({id}).held_by, 0u);
  const auto offered = on_strand<store::ControlOffer>(
      strand, [&](boost::asio::any_io_executor executor, Context::Control::OfferDone done) { api.control().offer({id}, deadline, executor, std::move(done)); });
  EXPECT_EQ(offered.held_by, 0u);
  EXPECT_EQ(api.control().offer({id}, deadline).held_by, 0u);
  const auto control_copies = on_strand<store::DistributedStore::CopyCount>(
      strand, [&](boost::asio::any_io_executor executor, Context::Control::CopiesDone done) { api.control().copies(id, deadline, executor, std::move(done)); });
  EXPECT_EQ(control_copies.id, id);
  EXPECT_EQ(control_copies.held, 0u);
  EXPECT_EQ(api.control().copies(id, deadline).held, 0u);

  // Devices.
  EXPECT_FALSE(api.devices().admit_data(dannan::sched::FrameType::loader, 1, std::chrono::milliseconds(0)));
  api.devices().note_io(std::chrono::nanoseconds(1), 1);
  EXPECT_FALSE(api.devices().pressured());
  (void)api.devices().sample();
}

// A stopped node does not open again (open_store() is refused once stopped), so there is no
// reopen for a held Context to survive; what it can survive is the other edge. A Context taken
// before the store opens (NodeOptions' OpenLater) refuses until the open, then the same
// reference serves; a reopen after the stop is refused, and the Context goes on refusing.
TEST(ContextAfterStop, TheSameContextServesFromTheOpenAndRefusesAfterTheStop) {
  Cluster cluster;
  ClusterNodeOptions options;
  options.open_later = true;
  auto& a = cluster.add("a", options);
  a.start();
  const auto deadline = std::chrono::milliseconds(10000);
  const lease::Lease mine{a.id(), 1, 0};

  Context& api = a.api();
  EXPECT_EQ(api.leases().standing("test", "work", mine).why, stopping);
  EXPECT_EQ(api.registers().open("test/served", Context::Registers::defaults(), deadline).why, stopping);

  a.dagda_node().open_store();
  ASSERT_TRUE(a.dagda_node().running());
  ASSERT_TRUE(cluster.converged());
  const auto opened = api.registers().open("test/served", Context::Registers::defaults(), deadline);
  EXPECT_TRUE(opened.opened) << opened.why;
  EXPECT_NE(api.leases().standing("test", "work", mine).why, stopping);

  a.dagda_node().stop();
  EXPECT_ANY_THROW(a.dagda_node().open_store());
  EXPECT_FALSE(a.dagda_node().running());
  EXPECT_EQ(api.leases().standing("test", "work", mine).why, stopping);
  EXPECT_EQ(api.registers().get(opened.space, "k", deadline).why, stopping);
}

// A host may still hold a DATA admission when the node stops: the credit and the slot it names
// stay until the node is destroyed, so dropping it after the stop gives them back into live parts
// (ASan names the freed arbiter otherwise). One still waiting is refused by the stop, not its wait.
TEST(ContextAfterStop, AnAdmissionHeldAcrossTheStopIsDroppedSafely) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  ASSERT_TRUE(a.dagda_node().running());
  auto& devices = a.api().devices();
  // Dropped at the end of the case: after the stop, before the cluster and its node.
  const auto held = devices.admit_data(dannan::sched::FrameType::loader, 4096, std::chrono::milliseconds(1000));
  ASSERT_TRUE(held);
  ASSERT_TRUE(held->credit);
  a.dagda_node().stop();
  EXPECT_FALSE(devices.admit_data(dannan::sched::FrameType::loader, 4096, std::chrono::milliseconds(0)));
}

// One thread calls through the Context while another stops the node: every call answers, each
// asynchronous one on the executor it named, and none crashes. Calls land before the stop, while
// it runs and after it returns.
TEST(ContextAfterStop, CallsRacingTheStopEachAnswerAndNoneCrashes) {
  Cluster cluster;
  auto& a = cluster.add("a");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto deadline = std::chrono::milliseconds(10000);
  const auto executor = a.context().time().executor();
  const lease::Lease mine{a.id(), 1, 0};
  const store::Bytes data{5, 6, 7};
  const auto id = store::object_id(data);
  Context& api = a.api();

  // Shared with the completions, which may outlive a failed case.
  struct Tally {
    std::mutex mutex;
    std::condition_variable changed;
    size_t issued = 0;
    size_t answered = 0;
    size_t refused = 0;
  };
  auto tally = std::make_shared<Tally>();
  std::atomic<bool> stopped{false};
  std::promise<void> calling;
  std::thread caller([&] {
    size_t after = 0;
    bool told = false;
    while (after < 100) {
      if (stopped.load(std::memory_order_acquire)) ++after;
      {
        std::lock_guard lock(tally->mutex);
        ++tally->issued;
      }
      api.leases().release("test", "work", mine, deadline, executor, [tally](lease::Release release) {
        EXPECT_FALSE(release.released);
        std::lock_guard lock(tally->mutex);
        ++tally->answered;
        if (release.why == stopping) ++tally->refused;
        tally->changed.notify_all();
      });
      EXPECT_FALSE(api.objects().has(id));
      EXPECT_FALSE(api.leases().standing("test", "work", mine).holds);
      if (!told) {
        calling.set_value();
        told = true;
      }
    }
  });
  calling.get_future().wait();
  a.dagda_node().stop();
  stopped.store(true, std::memory_order_release);
  caller.join();

  std::unique_lock lock(tally->mutex);
  EXPECT_TRUE(tally->changed.wait_for(lock, std::chrono::seconds(30), [&] { return tally->answered == tally->issued; }))
      << tally->answered << " of " << tally->issued << " answered";
  // The last hundred came after the stop returned.
  EXPECT_GE(tally->refused, 100u);
}

}  // namespace
}  // namespace dagda
