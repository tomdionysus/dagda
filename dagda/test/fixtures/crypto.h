//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <filesystem>
#include <memory>

#include "dagda/domain/storage_key.h"
#include "dagda/domain/wrap.h"
#include "dannan/crypto/algorithm.h"
#include "dannan/crypto/openssl/adapters.h"
#include "dannan/crypto/openssl/standard.h"
#include "dannan/identity/cluster_key.h"
#include "dannan/storage/file_system.h"

namespace dagda::test {

// The tests' composition root for the crypto ports, as a binary's root makes it: Dannan's
// StandardSuite (X25519MLKEM768, HKDF-SHA384, AES-256-GCM, SHA-384), with ES256 identities
// until Dannan's handshake v3 (then ML-DSA-65), given to Dannan's node, and the wrap suite
// lent from the same adapters. Not copyable: both suites refer into it. Thread-safe as the
// adapters are.
struct CryptoRoot {
  dannan::crypto::openssl::StandardSuite standard{dannan::crypto::algorithm::es256};
  dannan::crypto::Entropy& entropy = standard.suite().entropy;
  const dannan::crypto::Kem& kem = standard.suite().exchange;
  const dannan::crypto::Kdf& kdf = standard.suite().kdf;
  const dannan::crypto::Aead& aead = standard.suite().frames;
  const dannan::crypto::Verifier& verifier = standard.suite().verifier;
  const dannan::crypto::Hash& hash = standard.suite().hash;
  domain::WrapSuite suite{kem, kdf, aead, entropy, verifier, hash};

  CryptoRoot() = default;
  CryptoRoot(const CryptoRoot&) = delete;
  CryptoRoot& operator=(const CryptoRoot&) = delete;

  // What Dannan's node and custody take.
  const dannan::crypto::Suite& dannan() const noexcept { return standard.suite(); }
};

// The cluster key file at `path`, read through `files`, as a root loads it for Dannan: version 2
// (SHA-384, HKDF-SHA384).
inline dannan::identity::ClusterKey load_cluster_key(dannan::storage::FileSystem& files, const std::filesystem::path& path) {
  const dannan::crypto::openssl::EvpHash hash(dannan::crypto::algorithm::sha384);
  return dannan::identity::load_cluster_key(files, path, hash, std::make_shared<const dannan::crypto::openssl::EvpHkdf>(dannan::crypto::algorithm::sha384),
                                            dannan::identity::cluster_key_v2);
}

// The same file loaded as version 1 (SHA-256, HKDF-SHA256), 0.14's and Macha's.
inline dannan::identity::ClusterKey load_cluster_key_v1(dannan::storage::FileSystem& files, const std::filesystem::path& path) {
  const dannan::crypto::openssl::EvpHash hash(dannan::crypto::algorithm::sha256);
  return dannan::identity::load_cluster_key(files, path, hash, std::make_shared<const dannan::crypto::openssl::EvpHkdf>(dannan::crypto::algorithm::sha256),
                                            dannan::identity::cluster_key_v1);
}

// Domain v1's storage key from the file, as a root makes it: loaded as version 1, then derived
// under storage_key_label_v1.
inline domain::StorageKey storage_key_v1(dannan::storage::FileSystem& files, const std::filesystem::path& path) {
  return domain::StorageKey(load_cluster_key_v1(files, path).derive(domain::storage_key_label_v1, 32));
}

inline std::shared_ptr<const domain::StorageKey> shared_storage_key_v1(dannan::storage::FileSystem& files, const std::filesystem::path& path) {
  return std::make_shared<const domain::StorageKey>(storage_key_v1(files, path));
}

}  // namespace dagda::test
