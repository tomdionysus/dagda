//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Key wrap 2 (TODO/2026-12-06-wrap2.md): a KEM wrap key from a node's custody, a domain key
// encapsulated, sealed and signed to a member, and the advert naming the key by its digest. The
// test's root picks the algorithms the stack's root picks: X25519MLKEM768, HKDF-SHA384,
// AES-256-GCM, SHA-384. The identity signer is Ed25519 here, deterministic, so a record replays
// byte for byte; the node's identity algorithm is the root's, and wrap names none.

#include <gtest/gtest.h>

#include <boost/asio/io_context.hpp>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>

#include "dagda/domain/storage_key.h"
#include "dagda/domain/wrap.h"
#include "dagda/domain/wrap_keys.h"
#include "dagda/test/fixtures/crypto.h"
#include "dannan/crypto/openssl/adapters.h"
#include "dannan/encoding/base.h"
#include "dannan/identity/argon2.h"
#include "dannan/identity/key_custody.h"
#include "dannan/identity/node_identity.h"
#include "dannan/net/codec.h"
#include "dannan/node.h"
#include "dannan/test/fixtures/root_ports.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::domain {
namespace {

namespace algorithm = dannan::crypto::algorithm;
namespace openssl = dannan::crypto::openssl;
using dannan::encoding::hex;
using dannan::identity::NodeId;
using dannan::identity::Secret;

NodeId node_filled(uint8_t byte) {
  NodeId out;
  out.bytes.fill(byte);
  return out;
}

// Entropy that counts: each draw is the next bytes of 0, 1, 2, ..., so two roots built alike
// draw alike.
class CountingEntropy final : public dannan::crypto::Entropy {
 public:
  void fill(std::span<uint8_t> out) override {
    for (auto& byte : out) byte = _next++;
  }

 private:
  uint8_t _next = 0;
};

// A KEM that counts its decapsulations, around the real one.
class CountingKem final : public dannan::crypto::Kem {
 public:
  explicit CountingKem(const dannan::crypto::Kem& inner) : _inner(inner) {}
  AlgorithmId id() const noexcept override { return _inner.id(); }
  size_t seed_size() const noexcept override { return _inner.seed_size(); }
  dannan::crypto::KemKeyPair generate() const override { return _inner.generate(); }
  dannan::crypto::KemKeyPair derive(const Secret& seed) const override { return _inner.derive(seed); }
  std::optional<dannan::crypto::Encapsulated> encapsulate(std::span<const uint8_t> key) const override { return _inner.encapsulate(key); }
  std::optional<Secret> decapsulate(const Secret& key, std::span<const uint8_t> ciphertext) const override {
    ++decapsulations;
    return _inner.decapsulate(key, ciphertext);
  }
  mutable int decapsulations = 0;

 private:
  const dannan::crypto::Kem& _inner;
};

// The test's composition root.
struct Root {
  explicit Root(dannan::crypto::Entropy& source) : entropy(source) {}
  dannan::crypto::Entropy& entropy;
  openssl::EvpKem real_kem{algorithm::x25519_ml_kem_768, entropy};
  CountingKem kem{real_kem};
  openssl::EvpHkdf kdf{algorithm::sha384};
  openssl::EvpAead aead{algorithm::aes_256_gcm};
  openssl::EvpSigner signer{algorithm::ed25519, entropy};
  openssl::EvpVerifier verifier{algorithm::ed25519};
  openssl::EvpHash hash{algorithm::sha384};
  WrapSuite suite{kem, kdf, aead, entropy, verifier, hash};
};

// A wrap key's seed, drawn from the root's entropy so a replay draws it alike.
Secret drawn(Root& root) {
  Bytes seed(root.kem.seed_size());
  root.entropy.fill(seed);
  return Secret(std::move(seed));
}

// A node of the test: its wrap key from a seed, its identity key, and its signer.
struct Party {
  Party(Root& root, NodeId node) : id(node), wrap(WrapKey::from_seed(root.kem, drawn(root))), identity(root.signer.generate()) {
    identity_public = root.signer.public_key(identity);
    sign = [&root, this](std::span<const uint8_t> message) { return root.signer.sign(identity, message); };
  }
  NodeId id;
  WrapKey wrap;
  Secret identity;
  Bytes identity_public;
  WrapSigner sign;
};

DomainId domain_of(uint8_t byte) {
  DomainId out;
  out.bytes.fill(byte);
  return out;
}

class DomainWrap : public ::testing::Test {
 protected:
  openssl::SystemEntropy system;
  Root root{system};
  Party wrapper{root, node_filled(0xaa)};
  Party member{root, node_filled(0xbb)};
  StorageKey key{Secret::random(32)};
  DomainId domain = domain_of(0x5d);

  WrappedKey wrapped() { return wrap(root.suite, key, domain, wrapper.id, wrapper.sign, member.id, member.wrap.public_key()); }
  std::string opened(const WrappedKey& record) { return hex(unwrap(root.suite, record, member.wrap, wrapper.identity_public).bytes()); }
};

// The key pair is the KEM's from the seed: the same seed, the same key; another size refused.
TEST_F(DomainWrap, AWrapKeyIsTheKemPairOfItsSeed) {
  const auto seed = Secret::random(root.kem.seed_size());
  const auto a = WrapKey::from_seed(root.kem, seed);
  const auto b = WrapKey::from_seed(root.kem, seed);
  EXPECT_EQ(a.kem(), algorithm::x25519_ml_kem_768);
  EXPECT_EQ(hex(a.public_key()), hex(b.public_key()));
  EXPECT_EQ(hex(a.public_key()), hex(root.real_kem.derive(seed).public_key));
  EXPECT_EQ(a.public_key().size(), 1216u);
  EXPECT_NE(hex(a.public_key()), hex(member.wrap.public_key()));
  EXPECT_THROW((void)WrapKey::from_seed(root.kem, Secret::random(root.kem.seed_size() - 1)), std::invalid_argument);
}

// The record: an encapsulation to the member, the key sealed under the KDF of its secret with
// the binding in the associated data, signed by the wrapper; the member opens it.
TEST_F(DomainWrap, WrapsAKeyToAMemberAndTheMemberOpensIt) {
  const auto record = wrapped();
  EXPECT_EQ(record.wrapper, wrapper.id);
  EXPECT_EQ(record.member, member.id);
  EXPECT_EQ(record.domain, domain);
  EXPECT_EQ(record.kem, algorithm::x25519_ml_kem_768);
  EXPECT_EQ(record.nonce.size(), root.aead.nonce_size());
  EXPECT_EQ(record.tag.size(), root.aead.tag_size());
  EXPECT_EQ(record.ciphertext.size(), 32u);
  EXPECT_NE(hex(record.ciphertext), hex(key.bytes()));
  EXPECT_TRUE(root.verifier.verify(wrapper.identity_public, wrap_signed_message(record), record.signature));
  EXPECT_EQ(opened(record), hex(key.bytes()));

  // Built by hand from the design: the secret the member decapsulates, the KDF's key over the
  // stated info, the AEAD over the stated associated data.
  const auto shared = member.wrap.decapsulate(root.kem, record.encapsulation);
  ASSERT_TRUE(shared.has_value());
  Bytes info(wrap_sealing_info.begin(), wrap_sealing_info.end());
  info.insert(info.end(), domain.bytes.begin(), domain.bytes.end());
  info.insert(info.end(), member.id.bytes.begin(), member.id.bytes.end());
  info.insert(info.end(), wrapper.id.bytes.begin(), wrapper.id.bytes.end());
  const auto sealing = root.kdf.derive(shared->reveal(), {}, info, 32);
  Bytes aad(wrap_label.begin(), wrap_label.end());
  aad.insert(aad.end(), domain.bytes.begin(), domain.bytes.end());
  aad.insert(aad.end(), member.id.bytes.begin(), member.id.bytes.end());
  aad.insert(aad.end(), wrapper.id.bytes.begin(), wrapper.id.bytes.end());
  aad.insert(aad.end(), record.encapsulation.begin(), record.encapsulation.end());
  EXPECT_EQ(hex(wrap_associated_data(domain, member.id, wrapper.id, record.encapsulation)), hex(aad));
  Bytes sealed = record.ciphertext;
  sealed.insert(sealed.end(), record.tag.begin(), record.tag.end());
  const auto plain = root.aead.open(sealing.reveal(), record.nonce, sealed, aad);
  ASSERT_TRUE(plain.has_value());
  EXPECT_EQ(hex(plain->reveal()), hex(key.bytes()));
  Bytes message = aad;
  message.insert(message.end(), record.nonce.begin(), record.nonce.end());
  message.insert(message.end(), record.tag.begin(), record.tag.end());
  message.insert(message.end(), record.ciphertext.begin(), record.ciphertext.end());
  EXPECT_EQ(hex(wrap_signed_message(record)), hex(message));
}

// Every random input comes through the Entropy port: two roots drawing alike make the same
// record, byte for byte; another draw makes another.
TEST(DomainWrapReplay, ARecordReplaysFromItsEntropy) {
  const auto make = [](dannan::crypto::Entropy& entropy) {
    Root root(entropy);
    Party wrapper(root, node_filled(0xaa));
    Party member(root, node_filled(0xbb));
    StorageKey key{Secret(Bytes(32, 0x42))};
    return encode_wrapped_key(wrap(root.suite, key, domain_of(1), wrapper.id, wrapper.sign, member.id, member.wrap.public_key()));
  };
  CountingEntropy first;
  CountingEntropy second;
  openssl::SystemEntropy system;
  const auto a = make(first);
  EXPECT_EQ(hex(a), hex(make(second)));
  EXPECT_NE(hex(a), hex(make(system)));
}

TEST_F(DomainWrap, AFreshEncapsulationAndNonceEachWrap) {
  const auto first = wrapped();
  const auto second = wrapped();
  EXPECT_NE(first.nonce, second.nonce);
  EXPECT_NE(first.encapsulation, second.encapsulation);
  EXPECT_EQ(opened(first), hex(key.bytes()));
  EXPECT_EQ(opened(second), hex(key.bytes()));
}

// The binding: a change to any field of the record, another member key or another wrapper's
// identity key opens nothing.
TEST_F(DomainWrap, AWrapOpensOnlyForWhomAndWhatItNames) {
  const auto record = wrapped();
  const auto refused = [&](const WrappedKey& changed) { EXPECT_THROW((void)opened(changed), std::runtime_error); };
  auto changed = record;
  changed.domain.bytes[0] ^= 1;
  refused(changed);
  changed = record;
  changed.member = node_filled(0xcc);
  refused(changed);
  changed = record;
  changed.wrapper = node_filled(0xcc);
  refused(changed);
  changed = record;
  changed.kem = algorithm::ml_kem_768;
  refused(changed);
  for (auto field : {&WrappedKey::encapsulation, &WrappedKey::nonce, &WrappedKey::tag, &WrappedKey::ciphertext, &WrappedKey::signature}) {
    changed = record;
    (changed.*field)[3] ^= 1;
    refused(changed);
  }
  Party stranger(root, node_filled(0xbb));
  EXPECT_THROW((void)unwrap(root.suite, record, stranger.wrap, wrapper.identity_public), std::runtime_error);
  EXPECT_THROW((void)unwrap(root.suite, record, member.wrap, stranger.identity_public), std::runtime_error);
  EXPECT_EQ(opened(record), hex(key.bytes()));
}

// A record whose signature fails is refused before the member spends a decapsulation.
TEST_F(DomainWrap, ARecordNobodyVouchesForSpendsNoDecapsulation) {
  auto record = wrapped();
  record.signature[0] ^= 1;
  const auto before = root.kem.decapsulations;
  EXPECT_THROW((void)opened(record), std::runtime_error);
  EXPECT_EQ(root.kem.decapsulations, before);
  record.signature[0] ^= 1;
  EXPECT_EQ(opened(record), hex(key.bytes()));
  EXPECT_EQ(root.kem.decapsulations, before + 1);
}

TEST_F(DomainWrap, AWrapToAKeyThatIsNotTheKemsIsRefused) {
  EXPECT_THROW((void)wrap(root.suite, key, domain, wrapper.id, wrapper.sign, member.id, Bytes(32, 9)), std::invalid_argument);
}

// Dagda's own bytes: the three ids, the KEM id, then the blobs; decoding refuses a truncated
// record and one under another KEM.
TEST_F(DomainWrap, AWrappedKeyRoundTripsThroughItsBytes) {
  const auto record = wrapped();
  const auto bytes = encode_wrapped_key(record);
  EXPECT_EQ(hex(std::span(bytes).first(50)), std::string(32, 'a') + std::string(32, 'b') + hex(domain.bytes) + "11ec");
  EXPECT_EQ(decode_wrapped_key(bytes, algorithm::x25519_ml_kem_768), record);
  EXPECT_EQ(opened(decode_wrapped_key(bytes, algorithm::x25519_ml_kem_768)), hex(key.bytes()));
  auto truncated = bytes;
  truncated.pop_back();
  EXPECT_THROW(decode_wrapped_key(truncated, algorithm::x25519_ml_kem_768), dannan::net::DecodeError);
  auto longer = bytes;
  longer.push_back(0);
  EXPECT_THROW(decode_wrapped_key(longer, algorithm::x25519_ml_kem_768), dannan::net::DecodeError);
  EXPECT_THROW(decode_wrapped_key(bytes, algorithm::ml_kem_768), dannan::net::DecodeError);
}

// The advert names the key by the KEM's id, the hash's id and the digest; it fits a node record,
// and a key fetched from the node is checked against it.
TEST_F(DomainWrap, TheAdvertNamesTheKeyByItsDigest) {
  const auto advert = wrap_advert_of(root.suite, member.wrap);
  EXPECT_EQ(advert.kem, algorithm::x25519_ml_kem_768);
  EXPECT_EQ(advert.hash, algorithm::sha384);
  EXPECT_EQ(hex(advert.digest), hex(root.hash.digest(member.wrap.public_key())));
  const auto bytes = encode_wrap_advert(advert);
  EXPECT_EQ(bytes.size(), 2u + 2u + 4u + 48u);
  EXPECT_LE(bytes.size(), dannan::membership::max_advert_value);
  EXPECT_EQ(decode_wrap_advert(bytes), advert);
  EXPECT_FALSE(decode_wrap_advert(std::span(bytes).first(bytes.size() - 1)).has_value());

  EXPECT_TRUE(wrap_key_matches(root.suite, advert, member.wrap.public_key()));
  EXPECT_FALSE(wrap_key_matches(root.suite, advert, wrapper.wrap.public_key()));
  auto other_kem = advert;
  other_kem.kem = algorithm::ml_kem_768;
  EXPECT_FALSE(wrap_key_matches(root.suite, other_kem, member.wrap.public_key()));

  dannan::membership::NodeRecord peer;
  peer.id = member.id;
  EXPECT_EQ(read_wrap_advert(peer, root.suite).why, "no wrap advert");
  peer.adverts[wrap_advert] = Bytes{1, 2, 3};
  EXPECT_EQ(read_wrap_advert(peer, root.suite).why, "wrap advert unreadable");
  peer.adverts[wrap_advert] = encode_wrap_advert(other_kem);
  EXPECT_EQ(read_wrap_advert(peer, root.suite).why, "wrap advert names another KEM");
  auto other_hash = advert;
  other_hash.hash = algorithm::sha256;
  peer.adverts[wrap_advert] = encode_wrap_advert(other_hash);
  EXPECT_EQ(read_wrap_advert(peer, root.suite).why, "wrap advert names its key under another hash");
  peer.adverts[wrap_advert] = bytes;
  const auto read = read_wrap_advert(peer, root.suite);
  ASSERT_TRUE(read.advert.has_value()) << read.why;
  EXPECT_EQ(*read.advert, advert);
}

// A node's keys come from its custody through the Context: the node-local domain key and the
// wrap key, each the same every time and never the other; without custody both are absent,
// never made up. The advert is published on the node's record.
TEST_F(DomainWrap, TheNodesKeysComeFromItsCustodyOrAreAbsent) {
  boost::asio::io_context io;
  test::CryptoRoot crypto;
  dannan::test::TempDir dir;
  std::ofstream(dir.path() / "cluster.key") << "wrap test";
  const auto cluster = test::load_cluster_key(dir.path() / "cluster.key");
  const auto source = dannan::identity::KeySource::typed_passphrase(
      [] {
        const std::string p = "node";
        return Secret(std::span(reinterpret_cast<const uint8_t*>(p.data()), p.size()));
      },
      dannan::identity::Argon2Costs{1024, 1, 1});
  const auto config_of = [&](const std::filesystem::path& state) {
    dannan::NodeConfig config;
    config.state_path = state;
    config.key = cluster;
    config.listen_host = "127.0.0.1";
    config.advertise_host = "127.0.0.1";
    config.port = 0;
    config.version = "dagda-test";
    return config;
  };
  (void)dannan::identity::KeyCustody::create(dannan::storage::posix_file_system(), dir.path() / "a", source, crypto.dannan());
  auto with = config_of(dir.path() / "a");
  with.custody = source;
  dannan::test::RootPorts ports(crypto.dannan());
  dannan::Node a(io, ports.ports(), with);
  dannan::Node b(io, ports.ports(), config_of(dir.path() / "b"));

  const auto local = StorageKey::derive_node_local(a.context().identity());
  ASSERT_TRUE(local.has_value());
  // The node-local bridge (TODO/ACTIVE.md, Decisions): the ledgers stay under 0.14's
  // derivation until the v20 cut; the wrap key, which nothing persisted depends on, is the new one.
  EXPECT_EQ(hex(local->bytes()), hex(a.context().identity().derive_local_v1(node_local_label).reveal()));
  EXPECT_NE(hex(local->bytes()), hex(a.context().identity().derive_local(node_local_label).reveal()));
  const auto wrap_key = WrapKey::derive(a.context().identity(), root.suite);
  ASSERT_TRUE(wrap_key.has_value());
  EXPECT_EQ(hex(wrap_key->public_key()), hex(WrapKey::derive(a.context().identity(), root.suite)->public_key()));
  // The seed is the custody secret expanded by the suite's KDF under its own info.
  const auto seed = root.kdf.derive(a.context().identity().derive_local(wrap_label).reveal(), {},
                                    std::span(reinterpret_cast<const uint8_t*>(wrap_seed_info.data()), wrap_seed_info.size()), root.kem.seed_size());
  EXPECT_EQ(hex(wrap_key->public_key()), hex(WrapKey::from_seed(root.kem, seed).public_key()));
  EXPECT_NE(hex(local->bytes()), hex(a.context().identity().derive_local(wrap_label).reveal()));
  EXPECT_FALSE(StorageKey::derive_node_local(b.context().identity()).has_value());
  EXPECT_FALSE(WrapKey::derive(b.context().identity(), root.suite).has_value());

  advertise_wrap_key(a.context(), root.suite, *wrap_key);
  const auto read = read_wrap_advert(a.context().nodes().self(), root.suite);
  ASSERT_TRUE(read.advert.has_value()) << read.why;
  EXPECT_TRUE(wrap_key_matches(root.suite, *read.advert, wrap_key->public_key()));
}

// The fetch's reply (wrap_keys.h): the KEM id as a u16, then the public key as a blob. Built by
// hand from the design, so a change of either is seen here.
TEST(DomainWrapKeys, AWrapKeyReplyIsTheKemIdThenTheKey) {
  const message::WrapKeyReply reply{0x11ec, Bytes{1, 2, 3}};
  const auto bytes = message::encode_wrap_key_reply(reply);
  EXPECT_EQ(hex(bytes),
            "11ec"
            "00000003"
            "010203");
  EXPECT_EQ(message::decode_wrap_key_reply(bytes), reply);
  // Truncated, longer, or a key past the bound: refused.
  EXPECT_THROW((void)message::decode_wrap_key_reply(std::span(bytes).first(bytes.size() - 1)), dannan::net::DecodeError);
  auto longer = bytes;
  longer.push_back(0);
  EXPECT_THROW((void)message::decode_wrap_key_reply(longer), dannan::net::DecodeError);
  const message::WrapKeyReply huge{0x11ec, Bytes(4097, 7)};
  EXPECT_THROW((void)message::decode_wrap_key_reply(message::encode_wrap_key_reply(huge)), dannan::net::DecodeError);
  EXPECT_THROW((void)message::decode_wrap_key_reply(Bytes{}), dannan::net::DecodeError);
}

}  // namespace
}  // namespace dagda::domain
