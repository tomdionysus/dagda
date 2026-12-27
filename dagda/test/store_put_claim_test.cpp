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
#include <future>
#include <optional>
#include <string>
#include <thread>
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
void close(contract::ClaimStore& claims, const ObjectId& id, const contract::PutClaim& claim) {
  contract::SpaceMark mark;
  mark.space = claim.space;
  mark.closed_puts[claim.author] = claim.number;
  ASSERT_EQ(claims.release_named(RetentionClass::data, {id}, mark), 1u);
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
                                                            dannan::sched::FrameType::control, 5s);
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

}  // namespace
}  // namespace dagda::store
