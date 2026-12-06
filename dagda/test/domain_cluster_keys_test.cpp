//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Domain keys on a cluster (step 6, wrap/2): each node's wrap advert travels with
// its record and names its key, a peer wraps a domain key to it, and the member
// opens it; each node's node-local domain is its own.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <boost/asio/thread_pool.hpp>
#include <chrono>
#include <future>
#include <optional>
#include <string>

#include "dagda/domain/domain_id.h"
#include "dagda/domain/storage_key.h"
#include "dagda/domain/wrap.h"
#include "dagda/domain/wrap_keys.h"
#include "dagda/store/local_store.h"
#include "dagda/store/sealing.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/crypto/algorithm.h"
#include "dannan/crypto/openssl/adapters.h"
#include "dannan/encoding/base.h"
#include "dannan/identity/crypto.h"

namespace dagda::domain {
namespace {

using namespace std::chrono_literals;
using dannan::encoding::hex;
using test::Cluster;
using test::ClusterNode;
using test::pattern;
using test::wait_until;

std::optional<dannan::membership::NodeRecord> record_of(ClusterNode& observer, const dannan::identity::NodeId& node) {
  for (const auto& record : observer.context().nodes().active())
    if (record.id == node) return record;
  return std::nullopt;
}

TEST(DomainClusterKeys, AWrapAdvertReachesAPeerAndADomainKeyIsWrappedToIt) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto& suite = cluster.crypto().suite;
  // B's advert reaches A with B's record, and names B's key.
  ASSERT_TRUE(wait_until([&] {
    const auto record = record_of(a, b.id());
    return record && record->advert(wrap_advert).has_value();
  }));
  const auto read = read_wrap_advert(record_of(a, b.id()).value(), suite);
  ASSERT_TRUE(read.advert.has_value()) << read.why;
  EXPECT_TRUE(wrap_key_matches(suite, *read.advert, b.wrap_key().public_key()));
  EXPECT_FALSE(wrap_key_matches(suite, *read.advert, a.wrap_key().public_key()));

  // A wraps a domain key to B; B opens it under A's identity key. The identity signer stands in
  // for the node's until Dannan's identity is on the Suite (its step 2).
  dannan::crypto::openssl::EvpSigner signer(dannan::crypto::algorithm::ed25519, cluster.crypto().entropy);
  const auto a_identity = signer.generate();
  const auto a_public = signer.public_key(a_identity);
  const WrapSigner sign = [&](std::span<const uint8_t> message) { return signer.sign(a_identity, message); };
  const StorageKey key(dannan::identity::Secret::random(32));
  const auto domain = DomainId::parse("00112233445566778899aabbccddeeff").value();
  const auto wrapped = wrap(suite, key, domain, a.id(), sign, b.id(), b.wrap_key().public_key());
  const auto bytes = encode_wrapped_key(wrapped);
  const auto opened = unwrap(suite, decode_wrapped_key(bytes, suite.kem.id()), b.wrap_key(), a_public);
  EXPECT_EQ(hex(opened.bytes()), hex(key.bytes()));
  // Not for a third node's wrap key.
  auto& c = cluster.add("c");
  c.start();
  EXPECT_THROW((void)unwrap(suite, wrapped, c.wrap_key(), a_public), std::runtime_error);
  // The keys survive a restart: the same custody, the same key and advert.
  const auto before = hex(b.wrap_key().public_key());
  b.restart();
  EXPECT_EQ(hex(b.wrap_key().public_key()), before);
  EXPECT_EQ(hex(unwrap(suite, wrapped, b.wrap_key(), a_public).bytes()), hex(key.bytes()));
}

// The fetch (TODO/2026-12-06-wrap2.md, "The advert"): A asks B for the key B's advert names, over
// the session Dannan's handshake authenticated, and checks it against the digest. The certificate
// is the handshake's. A second fetch is answered from the cache, and every answer is posted to the
// caller's executor, the cached one too.
TEST(DomainClusterKeys, APeersWrapKeyIsFetchedFromItCheckedAndKeptByDigest) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  ASSERT_TRUE(wait_until([&] {
    const auto record = record_of(a, b.id());
    return record && record->advert(wrap_advert).has_value();
  }));
  const auto peer = record_of(a, b.id()).value();
  auto& keys = a.dagda_node().wrap_keys();
  EXPECT_EQ(keys.cached(), 0u);

  boost::asio::thread_pool pool(1);
  const auto fetch = [&](const dannan::membership::NodeRecord& record) {
    std::promise<WrapKeyFetch> promise;
    auto future = promise.get_future();
    keys.fetch(record, 5s, pool.get_executor(), [&promise](WrapKeyFetch fetched) { promise.set_value(std::move(fetched)); });
    EXPECT_EQ(future.wait_for(10s), std::future_status::ready);
    return future.get();
  };
  const auto first = fetch(peer);
  ASSERT_TRUE(first.key.has_value()) << first.why;
  EXPECT_FALSE(first.cached);
  EXPECT_EQ(first.key->node, b.id());
  EXPECT_EQ(hex(first.key->public_key), hex(b.wrap_key().public_key()));
  EXPECT_TRUE(wrap_key_matches(cluster.crypto().suite, first.key->advert, first.key->public_key));
  ASSERT_TRUE(first.key->certificate.has_value());
  EXPECT_EQ(first.key->certificate->node_id(), b.id());
  EXPECT_EQ(keys.cached(), 1u);

  // From the cache, and still posted: nothing runs until the executor does.
  boost::asio::io_context held;
  std::optional<WrapKeyFetch> second;
  keys.fetch(peer, 5s, held.get_executor(), [&](WrapKeyFetch fetched) { second = std::move(fetched); });
  EXPECT_FALSE(second.has_value());
  held.run();
  ASSERT_TRUE(second.has_value());
  ASSERT_TRUE(second->key.has_value()) << second->why;
  EXPECT_TRUE(second->cached);
  EXPECT_EQ(hex(second->key->public_key), hex(b.wrap_key().public_key()));
  EXPECT_EQ(keys.cached(), 1u);

  // A record with no advert, or one naming another key: nothing is fetched or kept.
  auto bare = peer;
  bare.adverts.erase(wrap_advert);
  const auto none = fetch(bare);
  EXPECT_FALSE(none.key.has_value());
  EXPECT_EQ(none.why, "no wrap advert");
  auto forged = peer;
  forged.adverts[wrap_advert] = encode_wrap_advert(wrap_advert_of(cluster.crypto().suite, a.wrap_key()));
  const auto refused = fetch(forged);
  EXPECT_FALSE(refused.key.has_value());
  EXPECT_NE(refused.why.find("not the one its advert names"), std::string::npos) << refused.why;
  EXPECT_EQ(keys.cached(), 1u);
  pool.join();
}

// The request carries nothing, and a node refuses one that carries anything; the answer is the
// node's own key in the reply's form.
TEST(DomainClusterKeys, AWrapKeyRequestCarryingBytesIsRefused) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto peer = record_of(a, b.id()).value();
  const auto outcome = a.context().routes().call_and_wait(peer, message::get_wrap_key, Bytes{1}, dannan::sched::FrameType::control, 5s);
  ASSERT_TRUE(outcome.reply.has_value()) << outcome.failure;
  const auto refusal = dannan::net::refusal_of(*outcome.reply);
  ASSERT_TRUE(refusal.has_value());
  EXPECT_EQ(refusal->status, 400);
  const auto answered = a.context().routes().call_and_wait(peer, message::get_wrap_key, Bytes{}, dannan::sched::FrameType::control, 5s);
  ASSERT_TRUE(answered.reply.has_value()) << answered.failure;
  ASSERT_EQ(answered.reply->type, message::wrap_key_reply);
  EXPECT_EQ(hex(message::decode_wrap_key_reply(answered.reply->payload).public_key), hex(b.wrap_key().public_key()));
}

// A node's node-local domain: its key from its custody, the same each
// start and never another node's; a store under it is layout v19 with the
// node's own domain id, so its records open on that node alone.
TEST(DomainClusterKeys, ANodeLocalDomainIsTheNodesAlone) {
  Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  const auto a_key = a.node_local_key();
  const auto b_key = b.node_local_key();
  EXPECT_NE(hex(a_key.bytes()), hex(b_key.bytes()));
  EXPECT_EQ(hex(a.node_local_key().bytes()), hex(a_key.bytes()));
  EXPECT_NE(node_local_domain(a.id()), node_local_domain(b.id()));

  test::StoreBed bed;
  auto options = store::LocalStoreOptions::loose_only(64ULL * 1024 * 1024);
  options.sealing = store::SealingScheme::v19(node_local_domain(a.id()));
  const auto data = pattern(2048, 7);
  const auto id = store::object_id(data);
  {
    store::LocalStore mine(bed.dir.path() / "a-local", options, std::make_shared<const StorageKey>(dannan::identity::Secret(a_key.bytes())), bed.services());
    ASSERT_TRUE(mine.put(id, data));
    EXPECT_EQ(mine.get(id), std::optional<store::Bytes>(data));
  }
  // B's key, or B's domain, opens nothing of A's.
  {
    store::LocalStore theirs(bed.dir.path() / "a-local", options, std::make_shared<const StorageKey>(dannan::identity::Secret(b_key.bytes())), bed.services());
    EXPECT_FALSE(theirs.valid(id));
  }
  auto as_b = options;
  as_b.sealing = store::SealingScheme::v19(node_local_domain(b.id()));
  store::LocalStore moved(bed.dir.path() / "a-local", as_b, std::make_shared<const StorageKey>(dannan::identity::Secret(a_key.bytes())), bed.services());
  EXPECT_FALSE(moved.valid(id));
  const auto restarted_key = a.node_local_key();
  a.restart();
  EXPECT_EQ(hex(a.node_local_key().bytes()), hex(restarted_key.bytes()));
}

}  // namespace
}  // namespace dagda::domain
