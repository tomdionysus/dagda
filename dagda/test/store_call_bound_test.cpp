//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Every public call is bounded by its caller (the laws; the maintainer, 2026-12-26). The
// asynchronous forms run on the store's workers, so a call's deadline covers its wait for one:
// with every worker busy it is still answered by the deadline, a call answered so never began,
// and one that begins late has only what is left. The cases hold the store's one worker with a
// call whose peer never answers, and look at what is answered while it is held.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "dagda/store/distributed_store.h"
#include "dagda/store/messages.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/test/fixtures/gate.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace dagda::store {
namespace {

using namespace std::chrono_literals;
using dannan::net::Handled;
using dannan::net::Message;
using dannan::net::MessageType;
using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;
using test::pattern;

// The bound of a call under test, and the test's own patience, far past it and far short of the
// held call's.
constexpr std::chrono::milliseconds bound = 300ms;
constexpr std::chrono::milliseconds patience = 10s;
constexpr std::chrono::milliseconds held_for = 10min;

ClusterNodeOptions one_worker() {
  ClusterNodeOptions out;
  out.store.workers = 1;
  out.store.replication = 1;
  out.store.write_copies = 1;
  return out;
}

// What an asynchronous call answers, kept for the test: co-owned, so an answer after the test gave
// up has somewhere to go. Only the first is kept, and all are counted.
template <typename Answer>
struct Told {
  std::promise<Answer> promise;
  std::future<Answer> answer = promise.get_future();
  std::atomic<int> answers{0};
};

template <typename Answer>
std::function<void(Answer)> tell(const std::shared_ptr<Told<Answer>>& told) {
  return [told](Answer answer) {
    if (told->answers.fetch_add(1) == 0) told->promise.set_value(std::move(answer));
  };
}

// Two nodes, the asker with one worker; the other takes the first get_control_object and keeps it.
class StoreCallBound : public ::testing::Test {
 protected:
  void SetUp() override {
    asker = &cluster.add("asker", one_worker());
    silent = &cluster.add("silent", one_worker());
    cluster.start_all();
    ASSERT_TRUE(cluster.converged());
    silent->interpose([this](MessageType type, const dannan::membership::NodeRecord&, const Message&) -> std::optional<Handled> {
      if (type == message::get_control_object) gate.enter_and_wait();
      return std::nullopt;
    });
    asker->store().ensure_control_local(object_id(pattern(4096, 200)), held_for, executor(), tell(occupying));
    ASSERT_TRUE(gate.wait_for_entries(1, patience)) << "the call that holds the worker never asked its peer";
  }

  // Opened first, so no held handler outlives the cluster's stop.
  void TearDown() override { gate.open(); }

  boost::asio::any_io_executor executor() { return asker->context().time().executor(); }

  // The answer of a call bounded by `bound`; none when it was not answered while the worker was
  // held.
  template <typename Answer>
  std::optional<Answer> answered(const std::shared_ptr<Told<Answer>>& told) {
    if (told->answer.wait_for(patience) != std::future_status::ready) return std::nullopt;
    EXPECT_NE(occupying->answer.wait_for(0ms), std::future_status::ready) << "the worker was free: the case proves nothing";
    return told->answer.get();
  }

  // Frees the worker and waits until everything queued before now has run or been passed over: a
  // listing of what nothing names, queued last on the only worker.
  void drain() {
    gate.open();
    auto last = std::make_shared<Told<UnreferencedEvidence>>();
    asker->store().unreferenced(UnreferencedQuery{}, 60s, executor(), tell(last));
    ASSERT_EQ(last->answer.wait_for(60s), std::future_status::ready);
  }

  dannan::test::Gate gate;
  std::shared_ptr<Told<ControlLocal>> occupying = std::make_shared<Told<ControlLocal>>();
  Cluster cluster;
  ClusterNode* asker = nullptr;
  ClusterNode* silent = nullptr;
};

TEST_F(StoreCallBound, AControlFetchWaitingForAWorkerEndsByItsDeadline) {
  auto told = std::make_shared<Told<ControlLocal>>();
  asker->store().ensure_control_local(object_id(pattern(4096, 1)), bound, executor(), tell(told));
  const auto local = answered(told);
  ASSERT_TRUE(local) << "not answered while the worker was held";
  EXPECT_FALSE(local->held);
  EXPECT_TRUE(local->asked.empty()) << "it never began";
  EXPECT_FALSE(local->why.empty());
  drain();
  EXPECT_EQ(told->answers.load(), 1);
}

TEST_F(StoreCallBound, AControlOfferWaitingForAWorkerEndsByItsDeadline) {
  const auto bytes = pattern(4096, 2);
  const auto id = object_id(bytes);
  ASSERT_TRUE(asker->control().put(id, bytes));
  auto told = std::make_shared<Told<ControlOffer>>();
  asker->store().offer_control({id}, bound, executor(), tell(told));
  const auto offer = answered(told);
  ASSERT_TRUE(offer) << "not answered while the worker was held";
  EXPECT_EQ(offer->objects_sent, 0u);
  EXPECT_EQ(offer->given_up, std::vector<dannan::identity::NodeId>{silent->id()}) << "who has not taken it is named";
  drain();
  EXPECT_EQ(told->answers.load(), 1);
}

TEST_F(StoreCallBound, ACopyCountWaitingForAWorkerEndsByItsDeadline) {
  const auto id = object_id(pattern(4096, 3));
  auto told = std::make_shared<Told<DistributedStore::CopyCount>>();
  asker->store().copies(id, bound, executor(), tell(told));
  const auto count = answered(told);
  ASSERT_TRUE(count) << "not answered while the worker was held";
  EXPECT_EQ(count->id, id);
  EXPECT_TRUE(count->holders.empty());
  EXPECT_FALSE(count->unanswered.empty()) << "an object nobody was asked of reads as one nobody holds";
  drain();
  EXPECT_EQ(told->answers.load(), 1);
}

TEST_F(StoreCallBound, AControlCopyCountWaitingForAWorkerEndsByItsDeadline) {
  const auto id = object_id(pattern(4096, 4));
  auto told = std::make_shared<Told<DistributedStore::CopyCount>>();
  asker->store().control_copies(id, bound, executor(), tell(told));
  const auto count = answered(told);
  ASSERT_TRUE(count) << "not answered while the worker was held";
  EXPECT_EQ(count->id, id);
  EXPECT_TRUE(count->holders.empty());
  EXPECT_FALSE(count->unanswered.empty()) << "an object nobody was asked of reads as one nobody holds";
  drain();
  EXPECT_EQ(told->answers.load(), 1);
}

TEST_F(StoreCallBound, ADataFetchWaitingForAWorkerEndsByItsDeadline) {
  auto told = std::make_shared<Told<DataLocal>>();
  asker->store().ensure_local(object_id(pattern(4096, 5)), ReadOptions{}, bound, executor(), tell(told));
  const auto local = answered(told);
  ASSERT_TRUE(local) << "not answered while the worker was held";
  EXPECT_FALSE(local->held);
  EXPECT_FALSE(local->why.empty());
  drain();
  EXPECT_EQ(told->answers.load(), 1);
}

TEST_F(StoreCallBound, AReadWaitingForAWorkerEndsByItsDeadline) {
  auto told = std::make_shared<Told<ReadResult>>();
  ReadOptions options;
  options.deadline = bound;
  asker->store().read(object_id(pattern(4096, 6)), options, executor(), tell(told));
  const auto result = answered(told);
  ASSERT_TRUE(result) << "not answered while the worker was held";
  EXPECT_FALSE(result->object);
  EXPECT_EQ(result->end, ReadEnd::timed_out);
  EXPECT_EQ(result->answer, FetchAnswer::try_later);
  drain();
  EXPECT_EQ(told->answers.load(), 1);
}

// Answered as landed nowhere, so nothing of it may land afterwards.
TEST_F(StoreCallBound, AWriteWaitingForAWorkerEndsByItsDeadlineAndNeverBegins) {
  const auto bytes = pattern(4096, 7);
  const auto id = object_id(bytes);
  auto told = std::make_shared<Told<WriteEvidence>>();
  WriteOptions options;
  options.deadline = bound;
  asker->store().write(id, bytes, options, executor(), tell(told));
  const auto evidence = answered(told);
  ASSERT_TRUE(evidence) << "not answered while the worker was held";
  EXPECT_EQ(evidence->id, id);
  EXPECT_TRUE(evidence->lost);
  EXPECT_TRUE(evidence->settled);
  EXPECT_FALSE(evidence->met);
  drain();
  EXPECT_FALSE(asker->data().has(id));
  EXPECT_FALSE(silent->data().has(id));
  EXPECT_EQ(told->answers.load(), 1);
}

// A caller ends a call early by its options' flag: one still queued then is not begun when its turn
// comes, and lands nowhere.
TEST_F(StoreCallBound, AWriteCancelledWhileItWaitsForAWorkerNeverBegins) {
  const auto bytes = pattern(4096, 13);
  const auto id = object_id(bytes);
  auto told = std::make_shared<Told<WriteEvidence>>();
  WriteOptions options;
  options.deadline = held_for;
  options.cancelled = std::make_shared<std::atomic_bool>(false);
  asker->store().write(id, bytes, options, executor(), tell(told));
  options.cancelled->store(true);
  drain();
  ASSERT_EQ(told->answer.wait_for(patience), std::future_status::ready);
  const auto evidence = told->answer.get();
  EXPECT_EQ(evidence.id, id);
  EXPECT_TRUE(evidence.cancelled);
  EXPECT_TRUE(evidence.lost);
  EXPECT_TRUE(evidence.settled);
  EXPECT_TRUE(evidence.replicas.empty()) << "a node was tried: it began";
  EXPECT_FALSE(asker->data().has(id));
  EXPECT_FALSE(silent->data().has(id));
  EXPECT_EQ(told->answers.load(), 1);
}

// A durable write asks every member at once, before it first looks at its flag: begun, it is sent
// to a peer though its caller had ended it.
TEST_F(StoreCallBound, ADurableWriteCancelledWhileItWaitsForAWorkerIsSentToNobody) {
  std::vector<uint8_t> bytes;
  ObjectId id{};
  for (int seed = 14; seed < 200 && bytes.empty(); ++seed) {
    const auto tried = pattern(4096, seed);
    const auto set = asker->store().replication_set(object_id(tried));
    if (set.size() != 1 || set.front().id != silent->id()) continue;
    bytes = tried;
    id = object_id(tried);
  }
  ASSERT_FALSE(bytes.empty()) << "no object is the other node's to keep";
  auto told = std::make_shared<Told<WriteEvidence>>();
  WriteOptions options;
  options.ack_level = Durability::durable;
  options.deadline = held_for;
  options.cancelled = std::make_shared<std::atomic_bool>(false);
  asker->store().write(id, bytes, options, executor(), tell(told));
  options.cancelled->store(true);
  drain();
  ASSERT_EQ(told->answer.wait_for(patience), std::future_status::ready);
  const auto evidence = told->answer.get();
  EXPECT_TRUE(evidence.cancelled);
  EXPECT_TRUE(evidence.lost);
  EXPECT_TRUE(evidence.settled);
  EXPECT_TRUE(evidence.replicas.empty()) << "a node was tried: it began";
  EXPECT_EQ(silent->calls_of(message::put_object), 0u) << "sent after its caller ended it";
  EXPECT_FALSE(silent->data().has(id));
  EXPECT_EQ(told->answers.load(), 1);
}

TEST_F(StoreCallBound, AClaimWaitingForAWorkerEndsByItsDeadlineAndNeverBegins) {
  const auto bytes = pattern(4096, 8);
  const auto id = object_id(bytes);
  ASSERT_TRUE(asker->control().put(id, bytes));
  auto told = std::make_shared<Told<RetainOutcome>>();
  asker->store().retain(contract::RetentionClass::control, {id}, contract::RetentionDot{asker->id(), 7}, WriteScope{}, DistributedStore::ClaimScope::everywhere,
                        bound, executor(), tell(told));
  const auto outcome = answered(told);
  ASSERT_TRUE(outcome) << "not answered while the worker was held";
  EXPECT_FALSE(outcome->ran);
  EXPECT_FALSE(outcome->held_here);
  EXPECT_FALSE(outcome->why.empty());
  drain();
  EXPECT_EQ(silent->calls_of(message::put_control_object), 0u) << "the claim ran after it was answered";
  EXPECT_EQ(told->answers.load(), 1);
}

TEST_F(StoreCallBound, ADeleteWaitingForAWorkerEndsByItsDeadlineAndNeverBegins) {
  const auto bytes = pattern(4096, 9);
  const auto id = object_id(bytes);
  ASSERT_TRUE(asker->data().put(id, bytes));
  auto told = std::make_shared<Told<RemoveEvidence>>();
  asker->store().remove({id}, contract::RetentionClock{}, WriteScope{}, bound, executor(), tell(told));
  const auto evidence = answered(told);
  ASSERT_TRUE(evidence) << "not answered while the worker was held";
  EXPECT_EQ(evidence->sought, std::vector<ObjectId>{id});
  EXPECT_FALSE(evidence->finished);
  EXPECT_FALSE(evidence->why.empty());
  drain();
  EXPECT_TRUE(asker->data().has(id)) << "the delete ran after it was answered";
  EXPECT_EQ(told->answers.load(), 1);
}

TEST_F(StoreCallBound, AListingWaitingForAWorkerEndsByItsDeadline) {
  auto told = std::make_shared<Told<UnreferencedEvidence>>();
  asker->store().unreferenced(UnreferencedQuery{}, bound, executor(), tell(told));
  const auto evidence = answered(told);
  ASSERT_TRUE(evidence) << "not answered while the worker was held";
  EXPECT_FALSE(evidence->finished);
  EXPECT_FALSE(evidence->why.empty());
  drain();
  EXPECT_EQ(told->answers.load(), 1);
}

// A call still queued as the store stops is answered as one in flight is, long before its own
// deadline.
TEST_F(StoreCallBound, ACallQueuedAsTheStoreStopsIsAnswered) {
  const auto bytes = pattern(4096, 11);
  auto fetch = std::make_shared<Told<ControlLocal>>();
  auto write = std::make_shared<Told<WriteEvidence>>();
  const auto on = executor();
  asker->store().ensure_control_local(object_id(pattern(4096, 12)), held_for, on, tell(fetch));
  asker->store().write(object_id(bytes), bytes, WriteOptions{}, on, tell(write));
  asker->stop();
  ASSERT_EQ(fetch->answer.wait_for(patience), std::future_status::ready) << "dropped with the queue";
  ASSERT_EQ(write->answer.wait_for(patience), std::future_status::ready) << "dropped with the queue";
  EXPECT_FALSE(fetch->answer.get().why.empty());
  const auto evidence = write->answer.get();
  EXPECT_TRUE(evidence.lost);
  EXPECT_TRUE(evidence.settled);
  EXPECT_EQ(fetch->answers.load(), 1);
  EXPECT_EQ(write->answers.load(), 1);
}

// A call that a worker takes in time has what is left of its deadline, not the whole of it again.
// On a stepped clock: 600 ms of its 1000 pass in the queue, then its own peer keeps silent, and
// 500 more end it.
TEST(StoreCallBoundStepped, ACallBegunLateHasOnlyWhatIsLeft) {
  dannan::test::Gate first;
  dannan::test::Gate second;
  std::atomic<int> asks{0};
  dannan::test::SteppedTime time;
  Cluster cluster;
  auto stepped = one_worker();
  stepped.time = &time;
  auto& asker = cluster.add("asker", stepped);
  auto& silent = cluster.add("silent", stepped);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  dannan::test::GateOpener open_first(first);
  dannan::test::GateOpener open_second(second);
  silent.interpose([&](MessageType type, const dannan::membership::NodeRecord&, const Message&) -> std::optional<Handled> {
    if (type == message::get_control_object) (asks.fetch_add(1) == 0 ? first : second).enter_and_wait();
    return std::nullopt;
  });

  const auto executor = asker.context().time().executor();
  auto occupying = std::make_shared<Told<ControlLocal>>();
  asker.store().ensure_control_local(object_id(pattern(4096, 201)), held_for, executor, tell(occupying));
  ASSERT_TRUE(first.wait_for_entries(1, patience));
  auto told = std::make_shared<Told<ControlLocal>>();
  asker.store().ensure_control_local(object_id(pattern(4096, 10)), 1000ms, executor, tell(told));
  time.advance(600ms);
  EXPECT_EQ(told->answer.wait_for(100ms), std::future_status::timeout) << "answered before its deadline, unasked";
  first.open();
  ASSERT_TRUE(second.wait_for_entries(1, patience)) << "the queued call never began";
  time.advance(500ms);
  ASSERT_EQ(told->answer.wait_for(patience), std::future_status::ready) << "it began its whole deadline again";
  const auto local = told->answer.get();
  EXPECT_FALSE(local.held);
  EXPECT_EQ(local.given_up, std::vector<dannan::identity::NodeId>{silent.id()});
}

}  // namespace
}  // namespace dagda::store
