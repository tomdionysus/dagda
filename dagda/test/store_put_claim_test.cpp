//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A put's claim on its holders (the collection rule, stage 2): every holder a write counts has claimed
// the object for the put before it stored the bytes, so no delete takes them while the number is open.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <functional>
#include <future>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "dagda/store/distributed_store.h"
#include "dagda/store/messages.h"
#include "dagda/store/put_claim.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace dagda::store {
namespace {

using namespace std::chrono_literals;
using contract::ClaimKind;
using contract::RetentionClass;
using test::Cluster;
using test::ClusterNodeOptions;
using test::pattern;

ClusterNodeOptions copies(size_t count) {
  ClusterNodeOptions out;
  out.store.replication = count;
  out.store.write_copies = count;
  return out;
}

// As copies(), with what is owed tried again soon.
ClusterNodeOptions owing(size_t count) {
  auto out = copies(count);
  out.store.owed_retry = 200ms;
  return out;
}

contract::PutClaim claim_of(uint64_t number) {
  contract::PutClaim out;
  out.space.bytes.fill(0x51);
  out.author.bytes.fill(0xa1);
  out.number = number;
  return out;
}

WriteOptions under(const contract::PutClaim& claim) {
  WriteOptions out;
  out.ack_level = Durability::durable;
  out.claim = claim;
  return out;
}

std::vector<contract::NamedClaimState> standing(const contract::PutClaim& claim) { return {{claim.space, ClaimKind::put, claim.author, claim.number, 0}}; }

// The put's number is closed and its claim released there, as a head that covers it does.
void close(contract::ClaimStore& claims, const ObjectId& id, const contract::PutClaim& claim, RetentionClass object_class = RetentionClass::data) {
  contract::SpaceMark mark;
  mark.space = claim.space;
  mark.closed_puts[claim.author] = claim.number;
  ASSERT_EQ(claims.release_named(object_class, {id}, mark), 1u);
}

// Whether an open number holds the object there.
bool claimed(contract::ClaimStore& claims, RetentionClass object_class, const ObjectId& id) {
  const auto states = claims.named_claims(object_class, id);
  return std::any_of(states.begin(), states.end(), [](const contract::NamedClaimState& state) { return state.claimed > state.released; });
}

TEST(StorePutClaim, StandsOnEveryHolderTheWriteCounts) {
  Cluster cluster;
  auto& a = cluster.add("a", copies(2));
  auto& b = cluster.add("b", copies(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  const auto claim = claim_of(7);
  for (const bool deferred : {false, true}) {
    SCOPED_TRACE(deferred ? "deferred" : "at once");
    const auto data = pattern(4096, deferred ? 2 : 1);
    auto options = under(claim);
    options.deferred = deferred;
    const auto wrote = a.store().write(object_id(data), data, options);
    ASSERT_EQ(wrote.holders(), 2u);
    for (auto* node : {&a, &b}) EXPECT_EQ(node->claims().named_claims(RetentionClass::data, object_id(data)), standing(claim)) << node->name();
  }
}

TEST(StorePutClaim, AWriteThatNamesNoneMakesNone) {
  Cluster cluster;
  auto& a = cluster.add("a", copies(2));
  auto& b = cluster.add("b", copies(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto data = pattern(4096, 3);
  WriteOptions options;
  options.ack_level = Durability::durable;
  ASSERT_TRUE(a.store().write(object_id(data), data, options).met);
  for (auto* node : {&a, &b}) EXPECT_TRUE(node->claims().named_claims(RetentionClass::data, object_id(data)).empty()) << node->name();
}

// The writer thinks its hold open, and every holder has seen it closed and let the object go: storing the
// bytes again would keep them for nobody.
TEST(StorePutClaim, AClosedNumberIsRefusedByNameAndStoresNothing) {
  Cluster cluster;
  auto& a = cluster.add("a", copies(2));
  auto& b = cluster.add("b", copies(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto data = pattern(4096, 4);
  const auto id = object_id(data);
  const auto claim = claim_of(7);
  for (auto* node : {&a, &b}) {
    ASSERT_TRUE(node->claims().retain_named(RetentionClass::data, {{claim.claim(), {id}}}).empty());
    close(node->claims(), id, claim);
  }

  const auto refused = a.store().write(id, data, under(claim));
  EXPECT_FALSE(refused.met);
  EXPECT_TRUE(refused.lost);
  ASSERT_EQ(refused.replicas.size(), 2u);
  for (const auto& replica : refused.replicas) {
    EXPECT_EQ(replica.state, ReplicaState::refused);
    EXPECT_NE(replica.why.find("409 put_closed"), std::string::npos) << replica.why;
  }
  for (auto* node : {&a, &b}) EXPECT_FALSE(node->data().has(id)) << node->name();

  EXPECT_TRUE(a.store().write(id, data, under(claim_of(8))).met);
}

// The delete passed its check before the put came. The put waits it out, claims, and its bytes stay.
TEST(StorePutClaim, APutThatMeetsADeleteWaitsAndKeepsItsBytes) {
  Cluster cluster;
  auto& a = cluster.add("a", copies(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto data = pattern(4096, 5);
  const auto id = object_id(data);
  WriteOptions plain;
  plain.ack_level = Durability::durable;
  ASSERT_TRUE(a.store().write(id, data, plain).met);

  auto& locks = a.data().claim_locks();
  const auto claim = claim_of(7);
  std::future<WriteEvidence> put;
  {
    const auto deletion = locks.deletion(id, [] { return false; });
    ASSERT_FALSE(deletion.claimed());
    put = std::async(std::launch::async, [&] { return a.store().write(id, data, under(claim)); });
    while (locks.waiting() == 0 && put.wait_for(1ms) != std::future_status::ready) {
    }
    EXPECT_EQ(locks.waiting(), 1u) << "the put did not wait for the delete";
    EXPECT_TRUE(a.data().remove(id));
  }
  EXPECT_TRUE(put.get().met);
  EXPECT_TRUE(a.data().has(id));
  EXPECT_EQ(a.claims().named_claims(RetentionClass::data, id), standing(claim));
}

// Past its end it says a delete has the object, never that the claim stands.
TEST(StorePutClaim, PastItsEndADeleteIsSaidAndNoClaimMade) {
  Cluster cluster;
  auto& a = cluster.add("a", copies(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto id = object_id(pattern(4096, 6));
  auto& locks = a.data().claim_locks();
  dannan::test::SteppedTime time;
  const auto claim = claim_of(7);
  {
    const auto deletion = locks.deletion(id, [] { return false; });
    EXPECT_EQ(claim_put(locks, a.claims(), RetentionClass::data, id, claim, time, time.now()), PutClaimed::deleting);
    EXPECT_TRUE(a.claims().named_claims(RetentionClass::data, id).empty());
  }
  EXPECT_EQ(locks.waiting(), 0u);
  EXPECT_EQ(claim_put(locks, a.claims(), RetentionClass::data, id, claim, time, time.now()), PutClaimed::stands);
  EXPECT_EQ(a.claims().named_claims(RetentionClass::data, id), standing(claim));
}

// An offer of CONTROL objects sends a peer only what it lacks; the claim goes on what it held as well.
TEST(StorePutClaim, AControlOfferClaimsWhatThePeerHeldAndWhatItIsSent) {
  Cluster cluster;
  auto& a = cluster.add("a", copies(1));
  auto& b = cluster.add("b", copies(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto held = pattern(2048, 11);
  const auto lacking = pattern(2048, 12);
  const std::vector<ObjectId> ids{object_id(held), object_id(lacking)};
  ASSERT_TRUE(a.control().put(ids[0], held));
  ASSERT_TRUE(a.control().put(ids[1], lacking));
  ASSERT_TRUE(b.control().put(ids[0], held));

  const auto claim = claim_of(7);
  const auto offered = a.store().offer_control(ids, 10s, claim);
  EXPECT_EQ(offered.held_by, 2u);
  EXPECT_EQ(offered.objects_sent, 1u);
  EXPECT_FALSE(offered.put_closed);
  for (auto* node : {&a, &b})
    for (const auto& id : ids) EXPECT_EQ(node->claims().named_claims(RetentionClass::control, id), standing(claim)) << node->name();
}

TEST(StorePutClaim, AnOfferUnderAClosedNumberSendsNothingAndSaysSo) {
  Cluster cluster;
  auto& a = cluster.add("a", copies(1));
  auto& b = cluster.add("b", copies(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto data = pattern(2048, 13);
  const auto id = object_id(data);
  ASSERT_TRUE(a.control().put(id, data));
  const auto claim = claim_of(7);
  ASSERT_TRUE(b.claims().retain_named(RetentionClass::control, {{claim.claim(), {id}}}).empty());
  contract::SpaceMark mark;
  mark.space = claim.space;
  mark.closed_puts[claim.author] = claim.number;
  ASSERT_EQ(b.claims().release_named(RetentionClass::control, {id}, mark), 1u);

  const auto offered = a.store().offer_control({id}, 10s, claim);
  EXPECT_TRUE(offered.put_closed);
  EXPECT_EQ(offered.held_by, 1u);
  EXPECT_EQ(offered.objects_sent, 0u);
  EXPECT_FALSE(b.control().has(id));
}

// Bytes sent to a peer that never said it claimed them would stand there unclaimed.
TEST(StorePutClaim, AnOfferUnderAClaimSendsNothingToAPeerThatDoesNotAnswer) {
  Cluster cluster;
  auto& a = cluster.add("a", copies(1));
  auto& b = cluster.add("b", copies(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto data = pattern(2048, 14);
  const auto id = object_id(data);
  ASSERT_TRUE(a.control().put(id, data));
  std::optional<ControlOffer> offered;
  {
    const auto deletion = b.data().claim_locks().deletion(id, [] { return false; });
    offered = a.store().offer_control({id}, 10s, claim_of(7));
  }
  EXPECT_EQ(offered->held_by, 1u);
  EXPECT_EQ(offered->given_up, std::vector<dannan::identity::NodeId>{b.id()});
  EXPECT_EQ(offered->objects_sent, 0u);
  EXPECT_FALSE(offered->put_closed);
  EXPECT_FALSE(b.control().has(id));
}

// The bytes are here and durable already, so the barrier has nothing to wait for but the claim.
TEST(StorePutClaim, ADeferredPutsBarrierMakesItsClaimDurable) {
  Cluster cluster;
  auto& a = cluster.add("a", copies(2));
  auto& b = cluster.add("b", copies(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto data = pattern(4096, 21);
  WriteOptions plain;
  plain.ack_level = Durability::durable;
  ASSERT_TRUE(a.store().write(object_id(data), data, plain).met);
  auto options = under(claim_of(7));
  options.deferred = true;
  const auto wrote = a.store().write(object_id(data), data, options);
  ASSERT_EQ(wrote.holders(), 2u);
  for (auto* node : {&a, &b}) EXPECT_FALSE(node->claims().claims_synced()) << node->name();
  const auto evidence = a.store().wait(wrote.ticket, 10s);
  ASSERT_TRUE(evidence);
  EXPECT_TRUE(evidence->met);
  for (auto* node : {&a, &b}) EXPECT_TRUE(node->claims().claims_synced()) << node->name();
}

// Every fixture node checks what its store sends against the type's own wire rules, so a path that sends
// a type in a class it refuses fails whichever case reaches it. This case sees that the check bites.
TEST(StoreFrameClasses, ACallInAClassItsTypeRefusesIsSeen) {
  Cluster cluster;
  auto& a = cluster.add("a", copies(2));
  auto& b = cluster.add("b", copies(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto peers = a.context().nodes().active();
  const auto peer = std::find_if(peers.begin(), peers.end(), [&](const auto& record) { return record.id == b.id(); });
  ASSERT_NE(peer, peers.end());
  auto& routes = a.checked_context().routes();
  const std::vector<ObjectId> ids{object_id(pattern(64, 1))};
  const auto ask = [&](dannan::sched::FrameType frame) {
    return routes.call_and_wait(*peer, message::have_valid_objects, message::encode_ids(ids), frame, 5s);
  };
  EXPECT_TRUE(ask(dannan::sched::FrameType::speculative).reply);
  EXPECT_TRUE(routes.take_refused().empty());
  EXPECT_FALSE(ask(dannan::sched::FrameType::control).reply);
  EXPECT_EQ(routes.take_refused().size(), 1u);
}

// A ticket is covered only when the claim made with it is durable too.
TEST(StorePutClaim, ATicketIsNotCoveredWhileAClaimIsUnsynced) {
  Cluster cluster;
  auto& a = cluster.add("a", copies(2));
  auto& b = cluster.add("b", copies(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto data = pattern(4096, 23);
  WriteOptions plain;
  plain.ack_level = Durability::durable;
  ASSERT_TRUE(a.store().write(object_id(data), data, plain).met);
  auto options = under(claim_of(7));
  options.deferred = true;
  const auto wrote = a.store().write(object_id(data), data, options);
  ASSERT_NE(wrote.on(b.id()), nullptr);
  ASSERT_TRUE(wrote.on(b.id())->durability);
  const auto peers = a.context().nodes().active();
  const auto peer = std::find_if(peers.begin(), peers.end(), [&](const auto& record) { return record.id == b.id(); });
  ASSERT_NE(peer, peers.end());
  const auto covered = [&]() -> std::optional<bool> {
    const auto outcome = a.context().routes().call_and_wait(*peer, message::durability_covered, message::encode_ticket(*wrote.on(b.id())->durability),
                                                            dannan::sched::FrameType::loader, 5s);
    if (!outcome.reply || outcome.reply->type != message::bool_reply) return std::nullopt;
    return message::decode_bool(outcome.reply->payload);
  };
  EXPECT_EQ(covered(), std::optional<bool>(false));
  b.claims().sync_claims();
  EXPECT_EQ(covered(), std::optional<bool>(true));
}

// Its state device fails: neither the writer's own copy nor the peer's counts, each is asked again, and
// no DATA disk is taken offline for it.
TEST(StorePutClaim, AClaimThatCannotBeMadeDurableLeavesTheCopyPending) {
  std::atomic<bool> failing{false};
  auto failable = copies(2);
  failable.claims_sync = [&failing](int fd) {
    if (!failing) return ledger::sync_journal_file(fd);
    errno = EIO;
    return -1;
  };
  Cluster cluster;
  auto& a = cluster.add("a", failable);
  auto& b = cluster.add("b", failable);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto data = pattern(4096, 22);
  auto options = under(claim_of(7));
  options.deferred = true;
  const auto wrote = a.store().write(object_id(data), data, options);
  ASSERT_EQ(wrote.holders(), 2u);
  failing = true;
  const auto unmet = a.store().wait(wrote.ticket, 10s);
  failing = false;
  ASSERT_TRUE(unmet);
  EXPECT_FALSE(unmet->met);
  for (auto* node : {&a, &b}) {
    ASSERT_NE(unmet->on(node->id()), nullptr);
    EXPECT_EQ(unmet->on(node->id())->state, ReplicaState::pending) << node->name();
    EXPECT_NE(unmet->on(node->id())->why.find("the claims cannot be made durable"), std::string::npos) << unmet->on(node->id())->why;
    EXPECT_EQ(node->data().online_backends(), 1u) << node->name();
  }
  const auto met = a.store().wait(wrote.ticket, 10s);
  ASSERT_TRUE(met);
  EXPECT_TRUE(met->met);
}

// A holder that restarted can have the bytes and not the claim: asked again, it makes the claim before it
// says it holds the object, and one it can no longer claim is not held.
TEST(StorePutClaim, AProbeMakesTheClaimAgainBeforeTheObjectCounts) {
  Cluster cluster;
  auto& a = cluster.add("a", copies(2));
  auto& b = cluster.add("b", copies(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  WriteOptions plain;
  plain.ack_level = Durability::durable;
  const auto unclaimed = pattern(4096, 24);
  const auto closed = pattern(4096, 25);
  const auto claim = claim_of(7);
  for (const auto& data : {unclaimed, closed}) ASSERT_TRUE(a.store().write(object_id(data), data, plain).met);
  ASSERT_TRUE(b.claims().retain_named(RetentionClass::data, {{claim.claim(), {object_id(closed)}}}).empty());
  close(b.claims(), object_id(closed), claim);

  const auto peers = a.context().nodes().active();
  const auto peer = std::find_if(peers.begin(), peers.end(), [&](const auto& record) { return record.id == b.id(); });
  ASSERT_NE(peer, peers.end());
  // The ticket of a process that is gone.
  message::BarrierRequest probe;
  probe.ticket.epoch.bytes.fill(0xee);
  probe.probe = {object_id(unclaimed), object_id(closed)};
  probe.claim = claim;
  probe.time_left = 10s;
  const auto outcome =
      a.context().routes().call_and_wait(*peer, message::object_durability_barrier, message::encode_barrier(probe), dannan::sched::FrameType::loader, 10s);
  ASSERT_TRUE(outcome.reply) << outcome.failure;
  ASSERT_EQ(outcome.reply->type, dannan::net::message::ok);
  const auto answer = message::decode_probe_answer(outcome.reply->payload);
  ASSERT_EQ(answer.present.size(), 1u);
  EXPECT_EQ(answer.present[0].first, object_id(unclaimed));
  EXPECT_EQ(b.claims().named_claims(RetentionClass::data, object_id(unclaimed)), standing(claim));
  EXPECT_TRUE(b.claims().claims_synced());
  EXPECT_TRUE(b.data().has(object_id(closed)));
}

// The writer asks under the claim each object was put under, several in one wait: the number closed there
// since is refused and the other counts.
TEST(StorePutClaim, ABarrierAcrossAPeersRestartAsksUnderEachClaim) {
  Cluster cluster;
  auto& a = cluster.add("a", copies(2));
  auto& b = cluster.add("b", copies(2));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto kept = pattern(4096, 26);
  const auto ended = pattern(4096, 27);
  auto options = under(claim_of(8));
  options.deferred = true;
  const auto first = a.store().write(object_id(kept), kept, options);
  options.claim = claim_of(7);
  const auto second = a.store().write(object_id(ended), ended, options);
  ASSERT_EQ(first.holders(), 2u);
  ASSERT_EQ(second.holders(), 2u);
  b.restart();
  ASSERT_TRUE(cluster.converged());
  close(b.claims(), object_id(ended), claim_of(7));

  std::vector<WriteEvidence> settled;
  ASSERT_TRUE(test::wait_until(
      [&] {
        settled = a.store().wait(std::vector{first.ticket, second.ticket}, 2s);
        return settled.size() == 2 && settled[0].settled && settled[1].settled;
      },
      30s));
  EXPECT_EQ(settled[0].on(b.id())->state, ReplicaState::acknowledged) << settled[0].on(b.id())->why;
  EXPECT_EQ(b.claims().named_claims(RetentionClass::data, object_id(kept)), standing(claim_of(8)));
  EXPECT_EQ(settled[1].on(b.id())->state, ReplicaState::refused) << settled[1].on(b.id())->why;
}

// A member dead when the object was put is brought it on its return under the same claim; a copy that
// reached it by another way, with no claim, does not count for the put.
TEST(StorePutClaim, AMemberCaughtUpHoldsTheClaimBeforeItCounts) {
  Cluster cluster;
  auto& a = cluster.add("a", copies(3));
  cluster.add("b", copies(3));
  auto& dead = cluster.add("c", copies(3));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto dead_id = dead.id();
  dead.stop();
  ASSERT_TRUE(cluster.dead_to(a, dead_id));
  const auto data = pattern(4096, 28);
  const auto claim = claim_of(7);
  const auto wrote = a.store().write(object_id(data), data, under(claim));
  ASSERT_NE(wrote.on(dead_id), nullptr);
  ASSERT_EQ(wrote.on(dead_id)->state, ReplicaState::pending);

  dead.start();
  std::optional<WriteEvidence> back;
  ASSERT_TRUE(test::wait_until(
      [&] {
        back = a.store().status(wrote.ticket);
        return back && back->on(dead_id)->state == ReplicaState::acknowledged;
      },
      30s));
  EXPECT_EQ(dead.claims().named_claims(RetentionClass::data, object_id(data)), standing(claim));
}

// The writer restarted, so no ticket is left and only the record of what it owes brings a member the put.
TEST(StorePutClaim, AnOwedCopyMakesTheClaimOnTheMembersReturn) {
  Cluster cluster;
  auto& a = cluster.add("a", owing(3));
  cluster.add("b", owing(3));
  auto& away = cluster.add("c", owing(3));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto away_id = away.id();
  away.stop();
  ASSERT_TRUE(cluster.dead_to(a, away_id));
  const auto data = pattern(4096, 31);
  const auto id = object_id(data);
  const auto claim = claim_of(7);
  ASSERT_EQ(a.store().write(id, data, under(claim)).holders(), 2u);
  ASSERT_EQ(a.store().owed_count(), 1u);
  a.restart();
  EXPECT_EQ(a.store().owed_count(), 1u);

  away.start();
  ASSERT_TRUE(cluster.converged());
  ASSERT_TRUE(test::wait_until([&] { return a.store().owed_count() == 0; }, 30s));
  EXPECT_TRUE(away.data().has(id));
  EXPECT_EQ(away.claims().named_claims(RetentionClass::data, id), standing(claim));
}

// It holds the bytes from another put: what it is owed is the claim alone.
TEST(StorePutClaim, AMemberWithTheBytesIsOwedTheClaimAndSentNoBytes) {
  Cluster cluster;
  auto& a = cluster.add("a", owing(3));
  cluster.add("b", owing(3));
  auto& away = cluster.add("c", owing(3));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto data = pattern(4096, 32);
  const auto id = object_id(data);
  WriteOptions plain;
  plain.ack_level = Durability::durable;
  ASSERT_EQ(a.store().write(id, data, plain).holders(), 3u);
  const auto away_id = away.id();
  away.stop();
  ASSERT_TRUE(cluster.dead_to(a, away_id));
  const auto claim = claim_of(7);
  ASSERT_EQ(a.store().write(id, data, under(claim)).holders(), 2u);
  ASSERT_EQ(a.store().owed_count(), 1u);
  a.restart();
  const auto puts = [&] { return away.calls_of(message::put_object) + away.calls_of(message::put_object_deferred); };
  const auto before = puts();

  away.start();
  ASSERT_TRUE(cluster.converged());
  ASSERT_TRUE(test::wait_until([&] { return a.store().owed_count() == 0; }, 30s));
  EXPECT_EQ(away.claims().named_claims(RetentionClass::data, id), standing(claim));
  EXPECT_EQ(puts(), before);
}

// The ticket's own catch-up is made once, on the member's return. When it fails, the copy paid later is
// one under the same claim, so the ticket hears of it.
TEST(StorePutClaim, ACopyPaidUnderTheClaimSettlesATicketWhoseCatchUpFailed) {
  Cluster cluster;
  auto& a = cluster.add("a", owing(3));
  cluster.add("b", owing(3));
  auto& away = cluster.add("c", owing(3));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto away_id = away.id();
  away.stop();
  ASSERT_TRUE(cluster.dead_to(a, away_id));
  const auto data = pattern(4096, 33);
  const auto id = object_id(data);
  const auto claim = claim_of(7);
  const auto wrote = a.store().write(id, data, under(claim));
  ASSERT_EQ(wrote.on(away_id)->state, ReplicaState::pending);
  std::atomic<int> refused{0};
  away.interpose([&](dannan::net::MessageType type, const auto&, const dannan::net::Message& request) -> std::optional<dannan::net::Handled> {
    if (type != message::put_object || !message::decode_object_view(request.payload).claim || refused.fetch_add(1) >= 2) return std::nullopt;
    return dannan::net::Handled::failed(500, "put_failed", "refused by the test");
  });

  away.start();
  std::optional<WriteEvidence> back;
  EXPECT_TRUE(test::wait_until(
      [&] {
        back = a.store().status(wrote.ticket);
        return back && back->on(away_id)->state == ReplicaState::acknowledged;
      },
      30s));
  EXPECT_GT(refused.load(), 0);
  EXPECT_EQ(away.claims().named_claims(RetentionClass::data, id), standing(claim));
  away.interpose({});
}

// The member saw the number closed: the put can never count there, and its ticket says why. The object may
// be in a head all the same, so the copy is still owed, with no claim.
TEST(StorePutClaim, ANumberClosedAtTheMemberRefusesTheTicketAndTheCopyStillGoes) {
  Cluster cluster;
  auto& a = cluster.add("a", owing(3));
  cluster.add("b", owing(3));
  auto& away = cluster.add("c", owing(3));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto data = pattern(4096, 34);
  const auto id = object_id(data);
  const auto claim = claim_of(7);
  ASSERT_TRUE(away.claims().retain_named(RetentionClass::data, {{claim.claim(), {id}}}).empty());
  close(away.claims(), id, claim);
  const auto away_id = away.id();
  away.stop();
  ASSERT_TRUE(cluster.dead_to(a, away_id));
  const auto wrote = a.store().write(id, data, under(claim));
  ASSERT_EQ(wrote.on(away_id)->state, ReplicaState::pending);

  away.start();
  std::optional<WriteEvidence> back;
  EXPECT_TRUE(test::wait_until(
      [&] {
        back = a.store().status(wrote.ticket);
        return back && back->on(away_id)->state == ReplicaState::refused;
      },
      30s));
  EXPECT_NE(back->on(away_id)->why.find("put_closed"), std::string::npos) << back->on(away_id)->why;
  EXPECT_TRUE(test::wait_until([&] { return a.store().owed_count() == 0; }, 30s));
  EXPECT_TRUE(away.data().has(id));
  EXPECT_FALSE(claimed(away.claims(), RetentionClass::data, id));
}

// A head closed the put while the member was away: a claim made there now would outlive every release, the
// head that covers it having passed.
TEST(StorePutClaim, ANumberReleasedHereMakesNoClaimOnTheMembersReturn) {
  Cluster cluster;
  auto& a = cluster.add("a", owing(3));
  cluster.add("b", owing(3));
  auto& away = cluster.add("c", owing(3));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto away_id = away.id();
  away.stop();
  ASSERT_TRUE(cluster.dead_to(a, away_id));
  const auto data = pattern(4096, 35);
  const auto id = object_id(data);
  const auto claim = claim_of(7);
  const auto wrote = a.store().write(id, data, under(claim));
  ASSERT_EQ(wrote.on(away_id)->state, ReplicaState::pending);
  close(a.claims(), id, claim);

  away.start();
  EXPECT_TRUE(test::wait_until([&] { return a.store().owed_count() == 0 && away.data().has(id); }, 30s));
  EXPECT_FALSE(claimed(away.claims(), RetentionClass::data, id));
  const auto back = a.store().status(wrote.ticket);
  ASSERT_TRUE(back);
  EXPECT_EQ(back->on(away_id)->state, ReplicaState::refused) << back->on(away_id)->why;
}

TEST(StorePutClaim, AnOffersDebtMakesTheClaimOnTheMembersReturn) {
  Cluster cluster;
  auto& a = cluster.add("a", owing(1));
  auto& away = cluster.add("b", owing(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto held = pattern(2048, 36);
  const auto lacking = pattern(2048, 37);
  const std::vector<ObjectId> ids{object_id(held), object_id(lacking)};
  ASSERT_TRUE(a.control().put(ids[0], held));
  ASSERT_TRUE(a.control().put(ids[1], lacking));
  ASSERT_TRUE(away.control().put(ids[0], held));
  const auto away_id = away.id();
  away.stop();
  ASSERT_TRUE(cluster.dead_to(a, away_id));
  const auto claim = claim_of(7);
  ASSERT_EQ(a.store().offer_control(ids, 10s, claim).held_by, 1u);
  ASSERT_EQ(a.store().control_owed_count(), 2u);

  away.start();
  ASSERT_TRUE(test::wait_until([&] { return a.store().control_owed_count() == 0; }, 30s));
  for (const auto& id : ids) {
    EXPECT_TRUE(away.control().has(id));
    EXPECT_EQ(away.claims().named_claims(RetentionClass::control, id), standing(claim));
  }
}

// As for DATA: the put is over there, and the object may be one a head names.
TEST(StorePutClaim, AnOffersDebtWhoseNumberClosedAtTheMemberIsStillPaid) {
  Cluster cluster;
  auto& a = cluster.add("a", owing(1));
  auto& away = cluster.add("b", owing(1));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto data = pattern(2048, 38);
  const auto id = object_id(data);
  ASSERT_TRUE(a.control().put(id, data));
  const auto claim = claim_of(7);
  ASSERT_TRUE(away.claims().retain_named(RetentionClass::control, {{claim.claim(), {id}}}).empty());
  close(away.claims(), id, claim, RetentionClass::control);
  const auto away_id = away.id();
  away.stop();
  ASSERT_TRUE(cluster.dead_to(a, away_id));
  ASSERT_EQ(a.store().offer_control({id}, 10s, claim).held_by, 1u);
  ASSERT_EQ(a.store().control_owed_count(), 1u);

  away.start();
  EXPECT_TRUE(test::wait_until([&] { return a.store().control_owed_count() == 0; }, 30s));
  EXPECT_TRUE(away.control().has(id));
  EXPECT_FALSE(claimed(away.claims(), RetentionClass::control, id));
}

// Work that reaches a member and waits there past the end its sender gave it. The design: "Every
// claim-bearing message carries its deadline, and a receiver refuses one past it", so that a sender
// that has waited out its deadline knows nothing of its own can still land. The end travels as time
// left, and the member counts it from the frame's arrival. Every slot of the member's devices is held
// until the sender has given up, then one is freed: the late request is served first (the wait is in
// order), then a second one, whose answer says the first is over.
struct LateWork {
  LateWork() : a(cluster.add("a", copies(1))), b(cluster.add("b", copies(1))) {
    cluster.start_all();
    if (!cluster.converged()) throw std::runtime_error("the two nodes did not meet");
  }

  void hold_every_slot() {
    while (auto slot = b.io()->try_control()) slots.push_back(std::move(*slot));
    if (slots.empty()) throw std::runtime_error("no slot to hold");
  }
  uint64_t waits() { return b.io()->stats().control_waits + b.io()->stats().data_waits; }

  dannan::net::CallOutcome ask(dannan::net::MessageType type, Bytes payload, std::chrono::milliseconds end) {
    // As the store sends each: a question about CONTROL objects is control work, and no other frame may carry it.
    const auto frame = type == message::have_control_objects ? dannan::sched::FrameType::control : dannan::sched::FrameType::loader;
    for (const auto& record : a.context().nodes().active())
      if (record.id == b.id()) return a.context().routes().call_and_wait(record, type, std::move(payload), frame, end);
    throw std::runtime_error("a does not see b");
  }
  static bool taken(const dannan::net::CallOutcome& outcome) { return outcome.reply && outcome.reply->type == dannan::net::message::ok; }

  // Sends `late`, which gives up while b has no slot for it, and then `next`, which b answers.
  void run(dannan::net::MessageType type, Bytes late, Bytes next) {
    hold_every_slot();
    const auto calls = b.calls_of(type);
    const auto waited = waits();
    EXPECT_FALSE(taken(ask(type, std::move(late), 300ms)));
    ASSERT_EQ(b.calls_of(type), calls + 1) << "the late request never reached b";
    ASSERT_GT(waits(), waited) << "the late request did not wait for a slot";
    // b counts the time left from when it took the request up, a little after its sender began to wait.
    std::this_thread::sleep_for(1s);
    slots.pop_back();
    EXPECT_TRUE(taken(ask(type, std::move(next), 10s)));
    slots.clear();
  }

  // Sends a request whose sender's end passes while another holds the guard of the object it is about, and
  // gives b's refusal: its status and its name. The call itself waits on, so that the answer is seen.
  std::optional<std::pair<uint16_t, std::string>> outlast(dannan::net::MessageType type, const std::function<Bytes(std::chrono::milliseconds)>& request,
                                                          const ObjectId& id) {
    std::optional<ClaimLocks::Guard> guard(b.data().claim_locks().lock(std::span<const ObjectId>(&id, 1)));
    const auto calls = b.calls_of(type);
    auto asked = std::async(std::launch::async, [&] { return ask(type, request(100ms), 20s); });
    EXPECT_TRUE(test::wait_until([&] { return b.calls_of(type) == calls + 1; }, 10s)) << "the request never reached b";
    // The end is the real clock's, and it is counted from when b took the request up.
    std::this_thread::sleep_for(1s);
    guard.reset();
    const auto outcome = asked.get();
    if (!outcome.reply) throw std::runtime_error("no answer: " + outcome.failure);
    const auto refusal = dannan::net::refusal_of(*outcome.reply);
    if (!refusal) return std::nullopt;
    return std::pair<uint16_t, std::string>{refusal->status, refusal->code};
  }

  Cluster cluster;
  test::ClusterNode& a;
  test::ClusterNode& b;
  std::vector<IoReserve::Slot> slots;
};

TEST(StoreLateWork, AClaimIsNotMadeOnceItsSenderHasGivenUp) {
  LateWork late;
  const auto bytes = pattern(4096, 71);
  const auto other = pattern(4096, 72);
  const auto id = object_id(bytes);
  const auto next = object_id(other);
  ASSERT_TRUE(late.b.control().put(id, bytes));
  ASSERT_TRUE(late.b.control().put(next, other));
  const auto claim = [&](const ObjectId& named, std::chrono::milliseconds left) {
    return message::encode_retain({RetentionClass::control, {late.a.id(), 9}, {named}, std::nullopt, left});
  };
  late.run(message::retain_objects, claim(id, 300ms), claim(next, 10s));
  EXPECT_TRUE(late.b.claims().retained(RetentionClass::control, next));
  EXPECT_FALSE(late.b.claims().retained(RetentionClass::control, id)) << "a claim was made after its sender's deadline";
}

TEST(StoreLateWork, AClaimedPutIsNotStoredOnceItsSenderHasGivenUp) {
  LateWork late;
  const auto bytes = pattern(4096, 73);
  const auto other = pattern(4096, 74);
  const auto id = object_id(bytes);
  const auto next = object_id(other);
  const auto put = [](const ObjectId& named, const Bytes& data, uint64_t number, std::chrono::milliseconds left) {
    return message::encode_object(named, data, std::nullopt, {}, {}, claim_of(number), left);
  };
  late.run(message::put_object, put(id, bytes, 1, 300ms), put(next, other, 2, 10s));
  EXPECT_TRUE(claimed(late.b.claims(), RetentionClass::data, next));
  EXPECT_TRUE(late.b.data().has(next));
  EXPECT_TRUE(late.b.claims().named_claims(RetentionClass::data, id).empty()) << "a put's claim was made after its sender's deadline";
  EXPECT_FALSE(late.b.data().has(id)) << "a put was stored after its sender's deadline";
}

// The end is looked at again under the object's claim guard, where a request can wait once it has its slot.
const std::pair<uint16_t, std::string> given_up{408, "too_late"};

TEST(StoreLateWork, AClaimThatWaitedForTheObjectsGuardPastItsEndIsNotMade) {
  LateWork late;
  const auto bytes = pattern(4096, 75);
  const auto id = object_id(bytes);
  ASSERT_TRUE(late.b.control().put(id, bytes));
  const auto claim = [&](std::chrono::milliseconds left) {
    return message::encode_retain({RetentionClass::control, {late.a.id(), 9}, {id}, std::nullopt, left});
  };
  EXPECT_EQ(late.outlast(message::retain_objects, claim, id), given_up);
  EXPECT_FALSE(late.b.claims().retained(RetentionClass::control, id));
  EXPECT_TRUE(LateWork::taken(late.ask(message::retain_objects, claim(10s), 10s)));
  EXPECT_TRUE(late.b.claims().retained(RetentionClass::control, id));
}

TEST(StoreLateWork, AClaimedPutThatWaitedForTheObjectsGuardPastItsEndIsNotStored) {
  LateWork late;
  const auto bytes = pattern(4096, 76);
  const auto id = object_id(bytes);
  for (const auto type : {message::put_object, message::put_object_deferred}) {
    const auto put = [&](std::chrono::milliseconds left) { return message::encode_object(id, bytes, std::nullopt, {}, {}, claim_of(1), left); };
    EXPECT_EQ(late.outlast(type, put, id), given_up);
    EXPECT_TRUE(late.b.claims().named_claims(RetentionClass::data, id).empty());
    EXPECT_FALSE(late.b.data().has(id));
  }
  EXPECT_TRUE(LateWork::taken(late.ask(message::put_object, message::encode_object(id, bytes, std::nullopt, {}, {}, claim_of(1), 10s), 10s)));
  EXPECT_TRUE(claimed(late.b.claims(), RetentionClass::data, id));
}

// A sender that offered its CONTROL objects and gave up may close the put's number: no claim is to come after.
TEST(StoreLateWork, AnOfferClaimsNothingOnceItsSenderHasGivenUp) {
  LateWork late;
  const auto bytes = pattern(4096, 77);
  const auto id = object_id(bytes);
  ASSERT_TRUE(late.b.control().put(id, bytes));
  const std::vector<ObjectId> sought{id};
  const auto offer = [&](std::chrono::milliseconds left) { return message::encode_control_question(sought, claim_of(2), left); };
  EXPECT_EQ(late.outlast(message::have_control_objects, offer, id), given_up);
  EXPECT_TRUE(late.b.claims().named_claims(RetentionClass::control, id).empty()) << "an offer's claim was made after its sender's deadline";
  const auto answered = late.ask(message::have_control_objects, offer(10s), 10s);
  ASSERT_TRUE(answered.reply);
  EXPECT_EQ(answered.reply->type, message::have_control_objects_reply);
  EXPECT_TRUE(claimed(late.b.claims(), RetentionClass::control, id));
}

// The barrier of a process that is gone makes the put's claim again before it answers for the bytes.
TEST(StoreLateWork, ABarrierClaimsNothingOnceItsSenderHasGivenUp) {
  LateWork late;
  const auto bytes = pattern(4096, 78);
  const auto id = object_id(bytes);
  ASSERT_TRUE(late.b.data().put(id, bytes));
  const auto probe = [&](std::chrono::milliseconds left) {
    message::BarrierRequest out;
    out.ticket.epoch.bytes.fill(0xee);
    out.probe = {id};
    out.claim = claim_of(3);
    out.time_left = left;
    return message::encode_barrier(out);
  };
  EXPECT_EQ(late.outlast(message::object_durability_barrier, probe, id), given_up);
  EXPECT_TRUE(late.b.claims().named_claims(RetentionClass::data, id).empty()) << "a barrier's claim was made after its sender's deadline";
  EXPECT_TRUE(LateWork::taken(late.ask(message::object_durability_barrier, probe(10s), 10s)));
  EXPECT_TRUE(claimed(late.b.claims(), RetentionClass::data, id));
}

// A delete that outlived its caller's wait: the caller may have put the object again since, and its
// clock would end the claim that keeps it.
TEST(StoreLateWork, ADeleteReleasesNothingOnceItsSenderHasGivenUp) {
  LateWork late;
  const auto bytes = pattern(4096, 79);
  const auto id = object_id(bytes);
  ASSERT_TRUE(late.b.data().put(id, bytes));
  late.b.claims().retain(RetentionClass::data, id, {late.a.id(), 4});
  const message::WritePrincipal writer{{dannan::contract::Principal::Kind::node, dannan::identity::to_string(late.a.id())}, "test"};
  const auto remove = [&](std::chrono::milliseconds left) { return message::encode_remove({{{late.a.id(), 4}}, {id}, writer, left}); };
  EXPECT_EQ(late.outlast(message::remove_objects, remove, id), given_up);
  EXPECT_TRUE(late.b.claims().retained(RetentionClass::data, id)) << "a delete released a claim after its sender's deadline";
  EXPECT_TRUE(late.b.data().has(id));
  const auto answered = late.ask(message::remove_objects, remove(10s), 10s);
  ASSERT_TRUE(answered.reply);
  EXPECT_EQ(answered.reply->type, message::remove_objects_reply);
  EXPECT_FALSE(late.b.claims().retained(RetentionClass::data, id));
}

// No end bounds how late a claim can come: what makes one harmless is the check where it is made. One that
// lands after the object was freed is refused by name, so no commit counts a copy that is gone.
TEST(StoreLateWork, AClaimThatLandsAfterTheObjectWasFreedIsRefusedByName) {
  LateWork late;
  const auto bytes = pattern(4096, 81);
  const auto id = object_id(bytes);
  const std::pair<uint16_t, std::string> gone{409, "not_present"};
  ASSERT_TRUE(late.b.data().put(id, bytes));
  ASSERT_TRUE(late.b.control().put(id, bytes));
  (void)late.b.data().remove(id);
  (void)late.b.control().remove(id);
  ASSERT_FALSE(late.b.data().has(id));
  ASSERT_FALSE(late.b.control().has(id));
  for (const auto object_class : {RetentionClass::data, RetentionClass::control}) {
    const auto outcome = late.ask(message::retain_objects, message::encode_retain({object_class, {late.a.id(), 9}, {id}, std::nullopt, 10s}), 10s);
    ASSERT_TRUE(outcome.reply) << outcome.failure;
    const auto refusal = dannan::net::refusal_of(*outcome.reply);
    ASSERT_TRUE(refusal.has_value()) << "a claim was made on nothing";
    EXPECT_EQ((std::pair<uint16_t, std::string>{refusal->status, refusal->code}), gone);
    EXPECT_FALSE(late.b.claims().retained(object_class, id));
  }
}

// No sender puts a CONTROL object under a claim this way: it offers them. One that did would be told
// "stored" with no claim made.
TEST(StorePutClaim, AControlPutThatNamesAClaimIsRefused) {
  LateWork nodes;
  const auto bytes = pattern(4096, 80);
  const auto id = object_id(bytes);
  const auto outcome = nodes.ask(message::put_control_object, message::encode_object(id, bytes, std::nullopt, {}, {}, claim_of(4), 10s), 10s);
  ASSERT_TRUE(outcome.reply) << outcome.failure;
  const auto refusal = dannan::net::refusal_of(*outcome.reply);
  ASSERT_TRUE(refusal.has_value());
  EXPECT_EQ(refusal->status, 400);
  EXPECT_FALSE(nodes.b.control().has(id));
  EXPECT_TRUE(LateWork::taken(nodes.ask(message::put_control_object, message::encode_object(id, bytes), 10s)));
  EXPECT_TRUE(nodes.b.control().has(id));
}

}  // namespace
}  // namespace dagda::store
