//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Contract version 10, write level and evidence (cluster design 3.4; the six rules): a write
// answers at `one_node` when this node holds the object, at `spread` when the copies sought
// hold or at its deadline with what was reached; a shortfall is a report and never a
// refusal; the copies sought are bounded by the members that may hold the class, so a node
// alone is never short; a write is refused, by name, only where it could not happen at all.
// And the object read's four answers (design 5, the table under R1): found; not found, final
// only when every member said it holds neither the object nor a claim on it;
// `copies_unreachable`, naming the members not heard; `named_and_gone`.
// On in-process clusters of real nodes; a peer that must not answer is one whose requests
// the test holds at a gate.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "dagda/classed_objects.h"
#include "dagda/contract/claim_store.h"
#include "dagda/domain/domain_id.h"
#include "dagda/ledger/held_ledger.h"
#include "dagda/store/messages.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/test/fixtures/gate.h"

namespace dagda::v10 {
namespace {

using namespace std::chrono_literals;
using dannan::net::Handled;
using dannan::net::MessageType;
using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;
using test::pattern;
using test::wait_until;

using Strand = boost::asio::strand<boost::asio::io_context::executor_type>;

// A node keeping `replication` copies: what a class's copies become until classes are served.
ClusterNodeOptions keeping(size_t replication) {
  ClusterNodeOptions out;
  out.store.replication = replication;
  out.store.write_copies = 1;
  return out;
}

ObjectClass a_class(std::string name, uint32_t copies, uint32_t spread) {
  ObjectClass out;
  out.name = std::move(name);
  out.copies = copies;
  out.spread = spread;
  return out;
}

// The members that may hold any class, in reach or not.
ContextClassedObjects::Members members(std::vector<NodeId> ids) {
  return [ids = std::move(ids)](const ObjectClass&) { return ids; };
}

std::vector<NodeId> ids_of(ClusterNode& first, const std::vector<ClusterNode*>& others) {
  std::vector<NodeId> out{first.id()};
  for (auto* other : others) out.push_back(other->id());
  return out;
}

// Holds every request of `type` at `gate` until it opens.
test::Interpose hold(MessageType type, dannan::test::Gate& gate) {
  return [type, &gate](MessageType seen, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<Handled> {
    if (seen == type) gate.enter_and_wait();
    return std::nullopt;
  };
}

// Lets the first request of `type` that any node sees through and holds every later one.
test::Interpose hold_all_but_the_first(MessageType type, std::shared_ptr<std::atomic_size_t> seen_so_far, dannan::test::Gate& gate) {
  return [type, seen_so_far, &gate](MessageType seen, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<Handled> {
    if (seen == type && seen_so_far->fetch_add(1) > 0) gate.enter_and_wait();
    return std::nullopt;
  };
}

// Calls `call` from inside `strand`, handing it a completion that records whether it ran on
// that strand after the call had returned (context_test.cpp's): a completion called inline
// would see the call still in progress.
template <class T, class Call>
T on_strand(Strand& strand, Call call) {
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

ClassedWrite at(WriteLevel level, std::chrono::milliseconds deadline, std::string object_class = {}) {
  ClassedWrite how;
  how.object_class = std::move(object_class);
  how.level = level;
  how.options.deadline = deadline;
  return how;
}

ReadOptions within(std::chrono::milliseconds deadline) {
  ReadOptions out;
  out.deadline = deadline;
  return out;
}

// Not named write and read: Asio's own are found by the strand's namespace.
SpreadEvidence classed_write(Strand& strand, ClassedObjects& objects, const domain::DomainId& domain, const store::Bytes& data, ClassedWrite how) {
  return on_strand<SpreadEvidence>(strand, [&](boost::asio::any_io_executor executor, std::function<void(SpreadEvidence)> done) {
    objects.write(domain, data, how, executor, std::move(done));
  });
}

ObjectRead classed_read(Strand& strand, ClassedObjects& objects, const domain::DomainId& domain, const ObjectId& id, std::chrono::milliseconds deadline) {
  return on_strand<ObjectRead>(strand, [&](boost::asio::any_io_executor executor, std::function<void(ObjectRead)> done) {
    objects.read(domain, id, within(deadline), executor, std::move(done));
  });
}

ObjectLocal ensure_local(Strand& strand, ClassedObjects& objects, const domain::DomainId& domain, const ObjectId& id, std::chrono::milliseconds deadline) {
  return on_strand<ObjectLocal>(strand, [&](boost::asio::any_io_executor executor, std::function<void(ObjectLocal)> done) {
    objects.ensure_local(domain, id, within(deadline), executor, std::move(done));
  });
}

bool holds(const SpreadEvidence& evidence, const NodeId& node) {
  return std::find(evidence.holders.begin(), evidence.holders.end(), node) != evidence.holders.end();
}

// Rule 1: a node that is its cluster's only member seeks one copy, whatever its class's
// spread, and is not short.
TEST(ContextClassedObjects, ANodeAloneSeeksOneCopyAndIsNotShort) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(3));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto strand = boost::asio::make_strand(cluster.io().context);
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 3, 2)}, members({a.id()}));

  const auto data = pattern(8 * 1024, 1);
  const auto evidence = classed_write(strand, objects, domain::domain_v1, data, at(WriteLevel::spread, 10s));
  EXPECT_FALSE(evidence.refused.refused()) << evidence.refused.reason;
  EXPECT_EQ(evidence.write.id, store::object_id(data));
  EXPECT_EQ(evidence.object_class, "media");
  EXPECT_EQ(evidence.members, 1u);
  EXPECT_EQ(evidence.spread_sought, 1u);
  EXPECT_EQ(evidence.spread_reached, 1u);
  EXPECT_TRUE(evidence.here);
  EXPECT_FALSE(evidence.short_of_spread);
  ASSERT_EQ(evidence.holders.size(), 1u);
  EXPECT_EQ(evidence.holders[0], a.id());
  EXPECT_TRUE(a.data().has(store::object_id(data)));
}

// A member that is down is still a member: its copy is sought, and reported short, at once
// and not at the deadline, since no further copy can be had.
TEST(ContextClassedObjects, AMemberThatIsDownCountsAndItsCopyIsShort) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(2));
  auto& b = cluster.add("b", keeping(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto b_id = b.id();
  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b_id));
  auto strand = boost::asio::make_strand(cluster.io().context);
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 2, 2)}, members({a.id(), b_id}));

  const auto data = pattern(8 * 1024, 2);
  const auto started = std::chrono::steady_clock::now();
  const auto evidence = classed_write(strand, objects, domain::domain_v1, data, at(WriteLevel::spread, 20s));
  EXPECT_LT(std::chrono::steady_clock::now() - started, 10s);
  EXPECT_FALSE(evidence.refused.refused()) << evidence.refused.reason;
  EXPECT_EQ(evidence.members, 2u);
  EXPECT_EQ(evidence.spread_sought, 2u);
  EXPECT_EQ(evidence.spread_reached, 1u);
  EXPECT_TRUE(evidence.here);
  EXPECT_TRUE(evidence.short_of_spread);
  ASSERT_EQ(evidence.holders.size(), 1u);
  EXPECT_EQ(evidence.holders[0], a.id());
  EXPECT_TRUE(a.data().has(store::object_id(data)));
}

// Rule 4: a write at `spread` answers when the copies sought hold, not when a majority of
// the copies kept does, and waits on no member beyond them.
TEST(ContextClassedObjects, ASpreadWriteAnswersWhenTheCopiesSoughtHold) {
  dannan::test::Gate held;
  Cluster cluster;
  auto& a = cluster.add("a", keeping(5));
  std::vector<ClusterNode*> peers;
  for (const char* name : {"b", "c", "d", "e"}) peers.push_back(&cluster.add(name, keeping(5)));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  dannan::test::GateOpener opener(held);
  auto seen = std::make_shared<std::atomic_size_t>(0);
  for (auto* peer : peers) peer->interpose(hold_all_but_the_first(store::message::put_object, seen, held));
  auto strand = boost::asio::make_strand(cluster.io().context);
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 5, 2)}, members(ids_of(a, peers)));

  const auto data = pattern(8 * 1024, 3);
  const auto started = std::chrono::steady_clock::now();
  const auto evidence = classed_write(strand, objects, domain::domain_v1, data, at(WriteLevel::spread, 20s));
  EXPECT_LT(std::chrono::steady_clock::now() - started, 10s);
  EXPECT_FALSE(evidence.refused.refused()) << evidence.refused.reason;
  EXPECT_EQ(evidence.members, 5u);
  EXPECT_EQ(evidence.spread_sought, 2u);
  EXPECT_EQ(evidence.spread_reached, 2u);
  EXPECT_TRUE(evidence.here);
  EXPECT_FALSE(evidence.short_of_spread);
  EXPECT_EQ(evidence.holders.size(), 2u);
  EXPECT_TRUE(holds(evidence, a.id()));
}

// `one_node` answers when this node holds the object, with a peer that has not answered:
// the class's other copy is owed, reported short, and lands after.
TEST(ContextClassedObjects, AOneNodeWriteAnswersWhenThisNodeHoldsItAndOwesTheRest) {
  dannan::test::Gate held;
  Cluster cluster;
  auto& a = cluster.add("a", keeping(2));
  auto& b = cluster.add("b", keeping(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  dannan::test::GateOpener opener(held);
  b.interpose(hold(store::message::put_object, held));
  auto strand = boost::asio::make_strand(cluster.io().context);
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 2, 2)}, members({a.id(), b.id()}));

  const auto data = pattern(8 * 1024, 4);
  const auto id = store::object_id(data);
  const auto started = std::chrono::steady_clock::now();
  const auto evidence = classed_write(strand, objects, domain::domain_v1, data, at(WriteLevel::one_node, 20s));
  EXPECT_LT(std::chrono::steady_clock::now() - started, 10s);
  EXPECT_FALSE(evidence.refused.refused()) << evidence.refused.reason;
  EXPECT_EQ(evidence.members, 2u);
  EXPECT_EQ(evidence.spread_sought, 2u);
  EXPECT_EQ(evidence.spread_reached, 1u);
  EXPECT_TRUE(evidence.here);
  EXPECT_TRUE(evidence.short_of_spread);
  EXPECT_TRUE(holds(evidence, a.id()));
  EXPECT_FALSE(holds(evidence, b.id()));
  EXPECT_TRUE(a.data().has(id));
  EXPECT_FALSE(b.data().has(id));

  held.open();
  EXPECT_TRUE(wait_until([&] { return b.data().has(id); }));
}

// Rules 2 and 5: a `spread` write that cannot reach its copies answers at its deadline with
// what it reached. Short is a report; the write is not refused and the object is held.
TEST(ContextClassedObjects, ASpreadWriteShortAtItsDeadlineIsAReportAndNotARefusal) {
  dannan::test::Gate held;
  Cluster cluster;
  auto& a = cluster.add("a", keeping(2));
  auto& b = cluster.add("b", keeping(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  dannan::test::GateOpener opener(held);
  b.interpose(hold(store::message::put_object, held));
  auto strand = boost::asio::make_strand(cluster.io().context);
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 2, 2)}, members({a.id(), b.id()}));

  const auto data = pattern(8 * 1024, 5);
  const auto started = std::chrono::steady_clock::now();
  const auto evidence = classed_write(strand, objects, domain::domain_v1, data, at(WriteLevel::spread, 400ms));
  const auto elapsed = std::chrono::steady_clock::now() - started;
  EXPECT_GE(elapsed, 400ms);
  EXPECT_LT(elapsed, 5s);
  EXPECT_FALSE(evidence.refused.refused()) << evidence.refused.reason;
  EXPECT_EQ(evidence.spread_sought, 2u);
  EXPECT_EQ(evidence.spread_reached, 1u);
  EXPECT_TRUE(evidence.here);
  EXPECT_TRUE(evidence.short_of_spread);
  EXPECT_TRUE(a.data().has(store::object_id(data)));
}

// A write to a domain this node does not hold could not happen at all: refused `no_entry`,
// naming the domain, on the caller's executor, and nothing is written.
TEST(ContextClassedObjects, AWriteToADomainNotHeldIsRefusedNoEntry) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto strand = boost::asio::make_strand(cluster.io().context);
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 1, 1)}, members({a.id()}));

  const auto other = domain::node_local_domain(a.id());
  const auto data = pattern(8 * 1024, 6);
  const auto evidence = classed_write(strand, objects, other, data, at(WriteLevel::spread, 10s));
  EXPECT_TRUE(evidence.refused.refused());
  EXPECT_EQ(evidence.refused.reason, "no_entry");
  EXPECT_EQ(evidence.refused.names, domain::to_string(other));
  EXPECT_EQ(evidence.spread_reached, 0u);
  EXPECT_FALSE(evidence.here);
  EXPECT_TRUE(evidence.holders.empty());
  EXPECT_FALSE(a.data().has(store::object_id(data)));
}

// A class the domain has not is refused `no_such_class`, naming the class; so is every
// write to a domain that has no class.
TEST(ContextClassedObjects, AWriteOfAClassTheDomainHasNotIsRefusedNoSuchClass) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto strand = boost::asio::make_strand(cluster.io().context);
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 1, 1)}, members({a.id()}));

  const auto data = pattern(8 * 1024, 7);
  const auto evidence = classed_write(strand, objects, domain::domain_v1, data, at(WriteLevel::spread, 10s, "archive"));
  EXPECT_EQ(evidence.refused.reason, "no_such_class");
  EXPECT_EQ(evidence.refused.names, "archive");
  EXPECT_EQ(evidence.spread_reached, 0u);
  EXPECT_FALSE(a.data().has(store::object_id(data)));

  ContextClassedObjects none(a.api().objects(), a.id(), domain::domain_v1, {}, members({a.id()}));
  const auto unclassed = classed_write(strand, none, domain::domain_v1, data, at(WriteLevel::spread, 10s));
  EXPECT_EQ(unclassed.refused.reason, "no_such_class");
  EXPECT_FALSE(a.data().has(store::object_id(data)));
}

// An empty class name is the domain's first class; a named class brings its own spread; a
// write may name the count it seeks, never above the class's copies.
TEST(ContextClassedObjects, TheClassNamedDecidesTheCopiesSought) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(3));
  auto& b = cluster.add("b", keeping(3));
  auto& c = cluster.add("c", keeping(3));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto strand = boost::asio::make_strand(cluster.io().context);
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 3, 1), a_class("index", 3, 3)},
                                members({a.id(), b.id(), c.id()}));

  const auto first = classed_write(strand, objects, domain::domain_v1, pattern(8 * 1024, 8), at(WriteLevel::spread, 20s));
  EXPECT_FALSE(first.refused.refused()) << first.refused.reason;
  EXPECT_EQ(first.object_class, "media");
  EXPECT_EQ(first.spread_sought, 1u);
  EXPECT_GE(first.spread_reached, 1u);
  EXPECT_FALSE(first.short_of_spread);

  const auto named = classed_write(strand, objects, domain::domain_v1, pattern(8 * 1024, 9), at(WriteLevel::spread, 20s, "index"));
  EXPECT_FALSE(named.refused.refused()) << named.refused.reason;
  EXPECT_EQ(named.object_class, "index");
  EXPECT_EQ(named.spread_sought, 3u);
  EXPECT_EQ(named.spread_reached, 3u);
  EXPECT_FALSE(named.short_of_spread);
  EXPECT_EQ(named.holders.size(), 3u);

  auto two = at(WriteLevel::spread, 20s, "media");
  two.spread = 2;
  const auto asked = classed_write(strand, objects, domain::domain_v1, pattern(8 * 1024, 10), two);
  EXPECT_EQ(asked.spread_sought, 2u);
  EXPECT_GE(asked.spread_reached, 2u);
  EXPECT_FALSE(asked.short_of_spread);

  auto many = at(WriteLevel::spread, 20s, "media");
  many.spread = 9;
  const auto capped = classed_write(strand, objects, domain::domain_v1, pattern(8 * 1024, 11), many);
  EXPECT_EQ(capped.spread_sought, 3u);
  EXPECT_EQ(capped.spread_reached, 3u);
  EXPECT_FALSE(capped.short_of_spread);
}

// No call waits without a deadline: one that is not positive is the caller's error.
TEST(ContextClassedObjects, ACallWithoutADeadlineThrows) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto strand = boost::asio::make_strand(cluster.io().context);
  const boost::asio::any_io_executor executor(strand);
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 1, 1)}, members({a.id()}));
  const auto data = pattern(1024, 12);
  const auto id = store::object_id(data);

  EXPECT_THROW(objects.write(domain::domain_v1, data, at(WriteLevel::spread, 0ms), executor, [](SpreadEvidence) {}), std::invalid_argument);
  EXPECT_THROW(objects.write(domain::domain_v1, data, at(WriteLevel::one_node, -1ms), executor, [](SpreadEvidence) {}), std::invalid_argument);
  EXPECT_THROW(objects.read(domain::domain_v1, id, within(0ms), executor, [](ObjectRead) {}), std::invalid_argument);
  EXPECT_THROW(objects.ensure_local(domain::domain_v1, id, within(0ms), executor, [](ObjectLocal) {}), std::invalid_argument);
  EXPECT_FALSE(a.data().has(id));
}

// One deadline a call, in its options, as a write's is (contract version 10): a form with a
// second beside it would leave a caller to guess which of the two ends the call.
template <class Objects>
constexpr bool reads_take_one_deadline =
    requires(Objects& objects, const domain::DomainId& domain, const ObjectId& id, ReadOptions options, boost::asio::any_io_executor executor) {
      objects.read(domain, id, options, executor, [](ObjectRead) {});
      objects.ensure_local(domain, id, options, executor, [](ObjectLocal) {});
    };

template <class Objects>
constexpr bool reads_take_two_deadlines =
    requires(Objects& objects, const domain::DomainId& domain, const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline,
             boost::asio::any_io_executor executor) { objects.read(domain, id, options, deadline, executor, [](ObjectRead) {}); } ||
    requires(Objects& objects, const domain::DomainId& domain, const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline,
             boost::asio::any_io_executor executor) { objects.ensure_local(domain, id, options, deadline, executor, [](ObjectLocal) {}); };

TEST(ContextClassedObjects, ACallTakesOneDeadlineInItsOptions) {
  EXPECT_TRUE(reads_take_one_deadline<ClassedObjects>);
  EXPECT_TRUE(reads_take_one_deadline<ContextClassedObjects>);
  EXPECT_FALSE(reads_take_two_deadlines<ClassedObjects>);
  EXPECT_FALSE(reads_take_two_deadlines<ContextClassedObjects>);
}

// A class is checked where the domain's classes are given: at least one copy, a spread from
// one to its copies, a name no other class has. No class at all is a domain of no objects.
TEST(ContextClassedObjects, AClassThatCannotBeIsRejectedWhenGiven) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(1));
  cluster.start_all();
  auto make = [&](std::vector<ObjectClass> classes) {
    ContextClassedObjects made(a.api().objects(), a.id(), domain::domain_v1, std::move(classes), members({a.id()}));
  };
  EXPECT_THROW(make({a_class("media", 0, 0)}), std::invalid_argument);
  EXPECT_THROW(make({a_class("media", 3, 0)}), std::invalid_argument);
  EXPECT_THROW(make({a_class("media", 3, 4)}), std::invalid_argument);
  EXPECT_THROW(make({a_class("media", 3, 2), a_class("media", 2, 1)}), std::invalid_argument);
  EXPECT_NO_THROW(make({a_class("media", 3, 3), a_class("index", 1, 1)}));
  EXPECT_NO_THROW(make({}));
}

// The read: found on a node that did not write it; refused by name for a domain not held.
TEST(ContextClassedObjects, AReadFindsWhatAWriteWroteAndRefusesADomainNotHeld) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(2));
  auto& b = cluster.add("b", keeping(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto strand = boost::asio::make_strand(cluster.io().context);
  const std::vector<ObjectClass> classes{a_class("media", 2, 2)};
  ContextClassedObjects on_a(a.api().objects(), a.id(), domain::domain_v1, classes, members({a.id(), b.id()}));
  ContextClassedObjects on_b(b.api().objects(), b.id(), domain::domain_v1, classes, members({a.id(), b.id()}));

  const auto data = pattern(8 * 1024, 13);
  const auto id = store::object_id(data);
  const auto evidence = classed_write(strand, on_a, domain::domain_v1, data, at(WriteLevel::spread, 20s));
  ASSERT_EQ(evidence.spread_reached, 2u);

  const auto found = classed_read(strand, on_b, domain::domain_v1, id, 10s);
  EXPECT_FALSE(found.refused.refused()) << found.refused.reason;
  ASSERT_TRUE(found.found);
  EXPECT_EQ(found.absence, Absence::none);
  ASSERT_TRUE(found.result.object);
  EXPECT_EQ(found.result.object->bytes, data);

  const auto other = domain::node_local_domain(b.id());
  const auto refused = classed_read(strand, on_b, other, id, 10s);
  EXPECT_EQ(refused.refused.reason, "no_entry");
  EXPECT_EQ(refused.refused.names, domain::to_string(other));
  EXPECT_FALSE(refused.found);
}

// A read that finds nothing while a member is out of reach is never "not found": the value
// may exist on the member not heard.
TEST(ContextClassedObjects, AReadWithAMemberOutOfReachIsNeverNotFound) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(2));
  auto& b = cluster.add("b", keeping(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto b_id = b.id();
  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b_id));
  auto strand = boost::asio::make_strand(cluster.io().context);
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 2, 2)}, members({a.id(), b_id}));

  const auto answer = classed_read(strand, objects, domain::domain_v1, store::object_id(pattern(8 * 1024, 14)), 2s);
  EXPECT_FALSE(answer.refused.refused()) << answer.refused.reason;
  EXPECT_FALSE(answer.found);
  EXPECT_EQ(answer.absence, Absence::copies_unreachable);
}

// Making an object local fetches it to a node that does not hold it; a domain not held is
// refused by name.
TEST(ContextClassedObjects, EnsureLocalBringsACopyHereAndRefusesADomainNotHeld) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(1));
  auto& b = cluster.add("b", keeping(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto strand = boost::asio::make_strand(cluster.io().context);
  const std::vector<ObjectClass> classes{a_class("media", 1, 1)};
  ContextClassedObjects on_a(a.api().objects(), a.id(), domain::domain_v1, classes, members({a.id(), b.id()}));
  ContextClassedObjects on_b(b.api().objects(), b.id(), domain::domain_v1, classes, members({a.id(), b.id()}));

  const auto data = pattern(8 * 1024, 15);
  const auto id = store::object_id(data);
  const auto evidence = classed_write(strand, on_a, domain::domain_v1, data, at(WriteLevel::spread, 20s));
  ASSERT_EQ(evidence.spread_reached, 1u);
  ASSERT_NE(a.data().has(id), b.data().has(id)) << "one copy is kept, on one node";
  auto& lacking = a.data().has(id) ? b : a;
  auto& objects = a.data().has(id) ? on_b : on_a;

  const auto local = ensure_local(strand, objects, domain::domain_v1, id, 10s);
  EXPECT_FALSE(local.refused.refused()) << local.refused.reason;
  EXPECT_TRUE(local.here);
  EXPECT_EQ(local.absence, Absence::none);
  EXPECT_TRUE(local.local.held);
  EXPECT_TRUE(lacking.data().has(id));

  const auto other = domain::node_local_domain(lacking.id());
  const auto refused = ensure_local(strand, objects, other, id, 10s);
  EXPECT_EQ(refused.refused.reason, "no_entry");
  EXPECT_EQ(refused.refused.names, domain::to_string(other));
  EXPECT_FALSE(refused.here);
}

// Every member answered, and none holds the object or a claim on it: not found, and final.
TEST(ContextClassedObjects, AReadEveryMemberAnswersAbsentIsFinallyNotFound) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(1));
  auto& b = cluster.add("b", keeping(1));
  auto& c = cluster.add("c", keeping(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto strand = boost::asio::make_strand(cluster.io().context);
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 1, 1)}, members({a.id(), b.id(), c.id()}));

  const auto id = store::object_id(pattern(8 * 1024, 20));
  const auto answer = classed_read(strand, objects, domain::domain_v1, id, 10s);
  EXPECT_FALSE(answer.refused.refused()) << answer.refused.reason;
  EXPECT_FALSE(answer.found);
  EXPECT_EQ(answer.absence, Absence::none);
  EXPECT_TRUE(answer.unheard.empty());
  EXPECT_FALSE(answer.handover);

  const auto local = ensure_local(strand, objects, domain::domain_v1, id, 10s);
  EXPECT_FALSE(local.here);
  EXPECT_EQ(local.absence, Absence::none);
  EXPECT_TRUE(local.unheard.empty());
}

// Rule 1: a node that is its cluster's only member has heard every member.
TEST(ContextClassedObjects, ANodeAloneAnswersNotFoundFinally) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(3));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto strand = boost::asio::make_strand(cluster.io().context);
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 3, 2)}, members({a.id()}));

  const auto id = store::object_id(pattern(8 * 1024, 21));
  const auto answer = classed_read(strand, objects, domain::domain_v1, id, 10s);
  EXPECT_FALSE(answer.found);
  EXPECT_EQ(answer.absence, Absence::none);
  EXPECT_TRUE(answer.unheard.empty());
  EXPECT_EQ(ensure_local(strand, objects, domain::domain_v1, id, 10s).absence, Absence::none);
}

// A member down, and long enough that it is no longer asked, is named: the one that answered
// absent is not. Retired, it leaves the list, and the same read is final.
TEST(ContextClassedObjects, AMemberDownIsNamedUnheardUntilItIsRetired) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(1));
  auto& b = cluster.add("b", keeping(1));
  auto& c = cluster.add("c", keeping(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto b_id = b.id();
  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b_id));
  auto strand = boost::asio::make_strand(cluster.io().context);
  const std::vector<ObjectClass> classes{a_class("media", 1, 1)};
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, classes, members({a.id(), b_id, c.id()}));

  const auto id = store::object_id(pattern(8 * 1024, 22));
  const auto answer = classed_read(strand, objects, domain::domain_v1, id, 10s);
  EXPECT_FALSE(answer.found);
  EXPECT_EQ(answer.absence, Absence::copies_unreachable);
  EXPECT_EQ(answer.unheard, std::vector<NodeId>{b_id});
  const auto local = ensure_local(strand, objects, domain::domain_v1, id, 10s);
  EXPECT_FALSE(local.here);
  EXPECT_EQ(local.absence, Absence::copies_unreachable);
  EXPECT_EQ(local.unheard, std::vector<NodeId>{b_id});

  ContextClassedObjects without(a.api().objects(), a.id(), domain::domain_v1, classes, members({a.id(), c.id()}));
  const auto retired = classed_read(strand, without, domain::domain_v1, id, 10s);
  EXPECT_EQ(retired.absence, Absence::none);
  EXPECT_TRUE(retired.unheard.empty());
}

// A member asked that has not answered by the deadline is not heard.
TEST(ContextClassedObjects, AMemberSilentPastTheDeadlineIsNamedUnheard) {
  dannan::test::Gate held;
  Cluster cluster;
  auto& a = cluster.add("a", keeping(1));
  auto& b = cluster.add("b", keeping(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  dannan::test::GateOpener opener(held);
  b.interpose(hold(store::message::get_object, held));
  auto strand = boost::asio::make_strand(cluster.io().context);
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 1, 1)}, members({a.id(), b.id()}));

  const auto answer = classed_read(strand, objects, domain::domain_v1, store::object_id(pattern(8 * 1024, 23)), 400ms);
  EXPECT_FALSE(answer.found);
  EXPECT_EQ(answer.absence, Absence::copies_unreachable);
  EXPECT_EQ(answer.unheard, std::vector<NodeId>{b.id()});
}

// No member holds the object and one holds a claim on it, this node or another: named, and
// gone. With a member not heard, the copy may be there, so it is not gone.
TEST(ContextClassedObjects, AnObjectClaimedThatNoMemberHoldsIsNamedAndGone) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(1));
  auto& b = cluster.add("b", keeping(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  auto strand = boost::asio::make_strand(cluster.io().context);
  const std::vector<ObjectClass> classes{a_class("media", 1, 1)};
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, classes, members({a.id(), b.id()}));
  const auto here = store::object_id(pattern(8 * 1024, 24));
  const auto there = store::object_id(pattern(8 * 1024, 25));
  a.claims().retain(contract::RetentionClass::data, here, {a.id(), 1});
  b.claims().retain(contract::RetentionClass::data, there, {b.id(), 1});

  for (const auto& id : {here, there}) {
    const auto answer = classed_read(strand, objects, domain::domain_v1, id, 10s);
    EXPECT_FALSE(answer.found);
    EXPECT_EQ(answer.absence, Absence::named_and_gone);
    EXPECT_TRUE(answer.unheard.empty());
    const auto local = ensure_local(strand, objects, domain::domain_v1, id, 10s);
    EXPECT_FALSE(local.here);
    EXPECT_EQ(local.absence, Absence::named_and_gone);
  }

  const auto b_id = b.id();
  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b_id));
  const auto answer = classed_read(strand, objects, domain::domain_v1, here, 10s);
  EXPECT_EQ(answer.absence, Absence::copies_unreachable);
  EXPECT_EQ(answer.unheard, std::vector<NodeId>{b_id});
}

// A node with a disk offline cannot say it does not hold the object: neither the reader of
// itself nor a peer it asks.
TEST(ContextClassedObjects, ANodeWithADiskOfflineIsUnheard) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(1));
  const auto offline = cluster.dir() / "b-offline";
  std::filesystem::create_directories(offline);
  std::ofstream(offline / store::backend_marker_name) << "not a marker\n";
  auto with_offline = keeping(1);
  with_offline.more_backends = {offline};
  auto& b = cluster.add("b", with_offline);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  ASSERT_FALSE(b.data().every_backend_online());
  auto strand = boost::asio::make_strand(cluster.io().context);
  const std::vector<ObjectClass> classes{a_class("media", 1, 1)};
  const auto both = members({a.id(), b.id()});
  ContextClassedObjects on_a(a.api().objects(), a.id(), domain::domain_v1, classes, both);
  ContextClassedObjects on_b(b.api().objects(), b.id(), domain::domain_v1, classes, both);

  const auto id = store::object_id(pattern(8 * 1024, 26));
  for (auto* objects : {&on_a, &on_b}) {
    const auto answer = classed_read(strand, *objects, domain::domain_v1, id, 10s);
    EXPECT_FALSE(answer.found);
    EXPECT_EQ(answer.absence, Absence::copies_unreachable);
    EXPECT_EQ(answer.unheard, std::vector<NodeId>{b.id()});
    const auto local = ensure_local(strand, *objects, domain::domain_v1, id, 10s);
    EXPECT_EQ(local.absence, Absence::copies_unreachable);
    EXPECT_EQ(local.unheard, std::vector<NodeId>{b.id()});
  }
}

// A copy that moves, during the read, from the member asked second to the one that has
// already answered absent is missed by both. It is there all the while: the read finds it.
TEST(ContextClassedObjects, ACopyThatMovesBetweenMembersDuringTheReadIsFound) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(1));
  auto& b = cluster.add("b", keeping(1));
  auto& c = cluster.add("c", keeping(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto data = pattern(8 * 1024, 27);
  const auto id = store::object_id(data);
  auto asked = std::make_shared<std::atomic_size_t>(0);
  // The first asked puts the copy on the other, as though it had always been there; the
  // second gives it to the first and drops its own before it answers.
  const auto moving = [&](ClusterNode& self, ClusterNode& other) -> test::Interpose {
    return [&, asked](MessageType seen, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<Handled> {
      if (seen != store::message::get_object) return std::nullopt;
      const auto turn = asked->fetch_add(1);
      if (turn <= 1) {
        EXPECT_TRUE(other.data().put(id, data));
      }
      if (turn == 1) {
        EXPECT_TRUE(self.data().remove(id));
      }
      return std::nullopt;
    };
  };
  b.interpose(moving(b, c));
  c.interpose(moving(c, b));
  auto strand = boost::asio::make_strand(cluster.io().context);
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 1, 1)}, members({a.id(), b.id(), c.id()}));

  const auto answer = classed_read(strand, objects, domain::domain_v1, id, 20s);
  EXPECT_GE(asked->load(), 3u) << "the move was not between two members asked in turn";
  ASSERT_TRUE(answer.found);
  EXPECT_EQ(answer.result.object->bytes, data);
  EXPECT_EQ(answer.absence, Absence::none);
  EXPECT_TRUE(answer.unheard.empty());
  b.interpose({});
  c.interpose({});
}

// Found is final whoever is away: nobody is named.
TEST(ContextClassedObjects, AFoundReadNamesNobodyUnheard) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(1));
  auto& b = cluster.add("b", keeping(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto b_id = b.id();
  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b_id));
  const auto data = pattern(8 * 1024, 28);
  const auto id = store::object_id(data);
  ASSERT_TRUE(a.data().put(id, data));
  auto strand = boost::asio::make_strand(cluster.io().context);
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 1, 1)}, members({a.id(), b_id}));

  const auto answer = classed_read(strand, objects, domain::domain_v1, id, 10s);
  ASSERT_TRUE(answer.found);
  EXPECT_EQ(answer.absence, Absence::none);
  EXPECT_TRUE(answer.unheard.empty());
  const auto local = ensure_local(strand, objects, domain::domain_v1, id, 10s);
  EXPECT_TRUE(local.here);
  EXPECT_TRUE(local.unheard.empty());
}

// A copy's classes as `node`'s record has them: the stored kind's, and those named.
ledger::HeldClasses classes_on(ClusterNode& node, const ObjectId& id) { return node.data().copy_classes(id).classes; }

ledger::HeldClasses named(std::string name) { return {.unknown = false, .stored_kind = false, .names = {std::move(name)}}; }

// The held record of every node is whole, so what it says of an object's classes is known.
bool records_whole(const std::vector<ClusterNode*>& nodes) {
  return wait_until([&] { return std::all_of(nodes.begin(), nodes.end(), [](auto* node) { return node->data().held_view().identity.complete; }); });
}

// A write records the class it resolved to, by name, at every copy: the one it names, and the
// domain's first when it names none, so a later change of which is first moves no object.
TEST(ContextClassedObjects, AWriteRecordsItsClassAtEveryCopy) {
  Cluster cluster;
  auto& a = cluster.add("a", keeping(2));
  auto& b = cluster.add("b", keeping(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  ASSERT_TRUE(records_whole({&a, &b}));
  auto strand = boost::asio::make_strand(cluster.io().context);
  ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 2, 2), a_class("small", 2, 2)}, members({a.id(), b.id()}));

  uint8_t seed = 61;
  for (const std::string object_class : {"small", ""}) {
    for (const auto level : {WriteLevel::spread, WriteLevel::one_node}) {
      SCOPED_TRACE(object_class + (level == WriteLevel::spread ? " spread" : " one_node"));
      const auto data = pattern(8 * 1024, seed++);
      const auto id = store::object_id(data);
      const auto evidence = classed_write(strand, objects, domain::domain_v1, data, at(level, 10s, object_class));
      ASSERT_FALSE(evidence.refused.refused()) << evidence.refused.reason;
      ASSERT_TRUE(wait_until([&] { return a.data().has(id) && b.data().has(id); }));
      const auto wanted = named(object_class.empty() ? "media" : object_class);
      EXPECT_EQ(classes_on(a, id), wanted);
      EXPECT_EQ(classes_on(b, id), wanted);
    }
  }
}

// A member away when an object was written is brought its copy with the class it was written
// under: by the write's own ticket, and, the writer restarted meanwhile, by the owed record.
TEST(ContextClassedObjects, ACopyBroughtToAMemberThatWasAwayKeepsItsClass) {
  for (const bool restarted : {false, true}) {
    SCOPED_TRACE(restarted ? "the writer restarted" : "the writer up throughout");
    Cluster cluster;
    auto quick = keeping(2);
    quick.store.control_call = 1s;
    quick.store.owed_retry = 200ms;
    auto& a = cluster.add("a", quick);
    auto& b = cluster.add("b", quick);
    cluster.start_all();
    ASSERT_TRUE(cluster.converged());
    ASSERT_TRUE(records_whole({&a, &b}));
    const auto b_id = b.id();
    b.stop();
    ASSERT_TRUE(cluster.dead_to(a, b_id));
    const auto data = pattern(8 * 1024, 71);
    const auto id = store::object_id(data);
    {
      auto strand = boost::asio::make_strand(cluster.io().context);
      ContextClassedObjects objects(a.api().objects(), a.id(), domain::domain_v1, {a_class("media", 2, 2)}, members({a.id(), b_id}));
      const auto evidence = classed_write(strand, objects, domain::domain_v1, data, at(WriteLevel::spread, 10s));
      ASSERT_FALSE(evidence.refused.refused()) << evidence.refused.reason;
      ASSERT_TRUE(evidence.short_of_spread);
    }
    if (restarted) a.restart();
    b.start();
    ASSERT_TRUE(wait_until([&] { return b.data().has(id); }));
    ASSERT_TRUE(records_whole({&a, &b}));
    EXPECT_EQ(classes_on(a, id), named("media"));
    EXPECT_EQ(classes_on(b, id), named("media"));
  }
}

}  // namespace
}  // namespace dagda::v10
