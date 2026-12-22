//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Domain v1's storage key is Macha's, byte for byte (requirement D1). The
// expected values were computed outside both codebases from Macha's
// derivation (crypto.cpp:103-119 at develop 5a06d3c): SHA-256 and HMAC from
// a reference library, HKDF by RFC 5869 by hand and cross-checked with
// `openssl kdf HKDF`.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dagda/domain/storage_key.h"
#include "dagda/heads/sealed_file.h"
#include "dagda/store/object_id.h"
#include "dagda/store/sealing.h"
#include "dagda/test/fixtures/crypto.h"
#include "dagda/test/fixtures/root.h"
#include "dannan/crypto/openssl/standard.h"
#include "dannan/encoding/base.h"
#include "dannan/identity/cluster_key.h"
#include "dannan/identity/crypto.h"
#include "dannan/identity/key_custody.h"
#include "dannan/test/fixtures/custody_v1.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::domain {
namespace {

using dannan::encoding::hex;

// A key file as an operator writes one: the line end is not part of it.
constexpr char key_file[] = "dagda known-answer cluster key\r\n";

std::filesystem::path written(const dannan::test::TempDir& dir, const std::string& contents) {
  const auto path = dir.path() / "cluster.key";
  std::ofstream(path, std::ios::binary) << contents;
  return path;
}

// The root's file system every key file is read through.
class DomainStorageKey : public ::testing::Test {
 protected:
  test::TestPorts ports;
};

// The root loads the file as version 1 (SHA-256, HKDF-SHA256) and derives the storage key
// from that, as Macha did.
TEST_F(DomainStorageKey, DerivesMachasStorageKeyFromTheClusterKeyFile) {
  dannan::test::TempDir dir;
  const auto cluster = test::load_cluster_key_v1(ports.files(), written(dir, key_file));
  // Macha's master: the SHA-256 of the file less its trailing CR and LF.
  EXPECT_EQ(hex(cluster.master().reveal()), "fc8b31b8d26898b022c16586fde3c06bfe6e46e3b1dfbf31211ba5485ebc1dbb");
  // Macha's ClusterKeys::storage: HKDF-SHA256(master, no salt, "macha/storage/v1").
  const StorageKey key(cluster.derive(storage_key_label_v1, 32));
  EXPECT_EQ(hex(key.bytes()), "879277d5274170fabe955dd8b14c14edbd54533790e24617b7cff11a9679bbd8");
  EXPECT_EQ(hex(test::storage_key_v1(ports.files(), dir.path() / "cluster.key").bytes()), hex(key.bytes()));
}

// Pinned with Dannan (crypto-ports 2a): the same file and label give the same 32 bytes on
// both sides of the stack.
TEST_F(DomainStorageKey, MatchesDannansVersionOneKnownAnswer) {
  dannan::test::TempDir dir;
  EXPECT_EQ(hex(test::storage_key_v1(ports.files(), written(dir, "known answer secret\n")).bytes()),
            "57632772427dd7afc4b4523f54d127611d6f3bc1d1611897957ef88d23c1cb21");
}

// The file loaded as version 2 (SHA-384) gives another key, under which the store could not
// open its data: why the root, never Dannan's v2 key, makes it.
TEST_F(DomainStorageKey, AVersionTwoKeyGivesAnotherKey) {
  dannan::test::TempDir dir;
  const auto path = written(dir, key_file);
  const auto v2 = test::load_cluster_key(ports.files(), path);
  EXPECT_NE(hex(v2.derive(storage_key_label_v1, 32).reveal()), hex(test::storage_key_v1(ports.files(), path).bytes()));
}

// Layout v20's storage key (TODO/2026-12-06-layout-v20.md, "The store key"): HKDF-SHA384 over
// the v2 master (the SHA-384 of the file), no salt, storage_key_label_v2, 32 bytes. Computed
// outside the code from the design and pinned with Dannan (ClusterKeyTest.StoreKeysMoveToTheseV2Keys).
TEST_F(DomainStorageKey, MatchesDannansVersionTwoKnownAnswer) {
  dannan::test::TempDir dir;
  const auto v2 = test::load_cluster_key(ports.files(), written(dir, "known answer secret\n"));
  const StorageKey key(v2.derive(storage_key_label_v2, 32));
  EXPECT_EQ(hex(key.bytes()), "eec8742b28a0085f318af3a72c787ab9e6b076d336e2cdb30ccde7a0e7304abc");
  EXPECT_NE(hex(key.bytes()), hex(test::storage_key_v1(ports.files(), dir.path() / "cluster.key").bytes()));
}

// The labels Dannan derives its own keys under are not Macha's: its auth key
// and cluster id differ from Macha's, so neither may stand in for anything
// Macha wrote. The storage key is the only one the store's bytes depend on.
TEST_F(DomainStorageKey, DannansOwnLabelsAreNotMachas) {
  dannan::test::TempDir dir;
  const auto cluster = test::load_cluster_key_v1(ports.files(), written(dir, key_file));
  // Macha's cluster id: the first 16 bytes of HKDF(master, "macha/cluster-id/v1").
  EXPECT_NE(hex(cluster.cluster_id()), "f8119b5593004911566ebfdcb5951b0d");
  EXPECT_EQ(hex(cluster.cluster_id()), "8adff876bbc85ad6d8e7abc4db1d6dc7");
  // Macha's auth key: HKDF(master, "macha/auth/v1").
  EXPECT_NE(hex(cluster.auth().reveal()), "363d7ce7101df259c698ffb6ec64c03d01c0c1cf43b0db982c0bc31163ffece3");
  EXPECT_EQ(hex(cluster.derive("macha/auth/v1", 32).reveal()), "363d7ce7101df259c698ffb6ec64c03d01c0c1cf43b0db982c0bc31163ffece3");
}

TEST_F(DomainStorageKey, TrailingLineEndsAreNotPartOfTheKey) {
  dannan::test::TempDir bare_dir;
  dannan::test::TempDir crlf_dir;
  const auto bare = test::storage_key_v1(ports.files(), written(bare_dir, "dagda known-answer cluster key"));
  const auto crlf = test::storage_key_v1(ports.files(), written(crlf_dir, "dagda known-answer cluster key\n\r\n"));
  EXPECT_EQ(hex(bare.bytes()), hex(crlf.bytes()));
}

// The node-local bridge (TODO/ACTIVE.md, Decisions): 0.14 derived a node's node-local key as
// HKDF-SHA256(seal root, no salt, node_local_label, 32), and the ledgers on its disks are
// sealed under that. Dannan 0.15.0's custody upgrade keeps the seal root, so the key Dagda
// derives from the upgraded custody through the root's v1 Kdf is the same 32 bytes, computed
// here from the seal root directly; the custody's own (HKDF-SHA384) derivation is another key.
TEST_F(DomainStorageKey, TheNodeLocalKeyOutlivesTheCustodyUpgradeOnTheBridge) {
  dannan::test::TempDir dir;
  const dannan::crypto::openssl::StandardSuite crypto(dannan::crypto::algorithm::es256);
  const auto seal_root = dannan::identity::Secret::random(32);
  const std::string phrase = "node";
  const dannan::identity::Secret passphrase(std::span(reinterpret_cast<const uint8_t*>(phrase.data()), phrase.size()));
  dannan::test::write_v1(dir.path(), seal_root, nullptr, &passphrase);
  const auto source =
      dannan::identity::KeySource::typed_passphrase([&] { return dannan::identity::Secret(passphrase.reveal()); }, dannan::identity::Argon2Costs{1024, 1, 1});
  const dannan::crypto::openssl::EvpAead aead(dannan::crypto::algorithm::aes_256_gcm);
  const auto custody = dannan::identity::KeyCustody::upgrade(ports.files(), dir.path(), source, crypto.suite(), {crypto.suite().kdf_v1, aead});

  const auto label = std::span(reinterpret_cast<const uint8_t*>(node_local_label.data()), node_local_label.size());
  const auto expected = dannan::identity::hkdf_sha256_secret(seal_root.reveal(), {}, label);
  const auto bridge = StorageKey::derive_node_local(custody, crypto.suite().kdf_v1);
  EXPECT_EQ(hex(bridge.bytes()), hex(expected.reveal()));
  EXPECT_NE(hex(bridge.bytes()), hex(custody.derive(node_local_label).reveal()));
}

// A key takes about 2^32 seals under fresh random nonces (the coordinator, 2026-12-13, the
// nonce finding): every seal under a root key is counted on that key, so the live rate is
// measured, not inferred. Opening draws no nonce and counts nothing.
TEST_F(DomainStorageKey, CountsEverySealMadeUnderItAndNoOpen) {
  StorageKey key(dannan::identity::Secret::random(32));
  EXPECT_EQ(key.seals(), 0u);
  const auto scheme = store::SealingScheme::v19(domain_v1);
  std::vector<uint8_t> plain{1, 2, 3, 4};
  const auto id = store::object_id(plain);
  const auto sealed = store::seal_object(key, scheme, id, plain);
  EXPECT_EQ(key.seals(), 1u);
  (void)store::open_object(key, scheme, id, sealed.nonce, sealed.tag, sealed.ciphertext, plain.size());
  EXPECT_EQ(key.seals(), 1u);
  std::vector<uint8_t> out(plain.size());
  (void)store::seal_object_into(key, scheme, id, plain, out);
  (void)store::seal_object_in_place(key, scheme, id, plain);
  EXPECT_EQ(key.seals(), 3u);
  const heads::Magic magic{'D', 'A', 'G', 'D', 'A', 'T', 'S', 'T'};
  const std::vector<uint8_t> aad{9};
  const auto file = heads::seal_file(key, magic, aad, std::vector<uint8_t>{5});
  (void)heads::open_file(key, magic, aad, file);
  (void)heads::seal_frame(key, aad, std::vector<uint8_t>{6});
  EXPECT_EQ(key.seals(), 5u);
  // A key moved keeps its count.
  StorageKey moved(std::move(key));
  EXPECT_EQ(moved.seals(), 5u);
}

TEST_F(DomainStorageKey, IsThirtyTwoBytesOrRefused) {
  EXPECT_THROW(StorageKey(dannan::identity::Secret::random(16)), std::invalid_argument);
  const auto random = dannan::identity::Secret::random(32);
  const std::string expected = hex(random.reveal());
  const StorageKey key(dannan::identity::Secret(random.reveal()));
  EXPECT_EQ(hex(key.bytes()), expected);
}

}  // namespace
}  // namespace dagda::domain
