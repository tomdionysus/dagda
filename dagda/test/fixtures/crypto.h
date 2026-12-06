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
#include "dannan/identity/cluster_key.h"
#include "dannan/storage/file_system.h"

namespace dagda::test {

// The tests' composition root for the crypto ports: the algorithms the stack's root picks
// (X25519MLKEM768, HKDF-SHA384, AES-256-GCM, SHA-384), on the system's entropy. The identity
// verifier is Ed25519 until Dannan's identity moves onto the Suite (its step 2). Not copyable:
// the suite refers into it. Thread-safe as the adapters are.
struct CryptoRoot {
  dannan::crypto::openssl::SystemEntropy entropy;
  dannan::crypto::openssl::EvpKem kem{dannan::crypto::algorithm::x25519_ml_kem_768, entropy};
  dannan::crypto::openssl::EvpHkdf kdf{dannan::crypto::algorithm::sha384};
  dannan::crypto::openssl::EvpAead aead{dannan::crypto::algorithm::aes_256_gcm};
  dannan::crypto::openssl::EvpVerifier verifier{dannan::crypto::algorithm::ed25519};
  dannan::crypto::openssl::EvpHash hash{dannan::crypto::algorithm::sha384};
  domain::WrapSuite suite{kem, kdf, aead, entropy, verifier, hash};

  CryptoRoot() = default;
  CryptoRoot(const CryptoRoot&) = delete;
  CryptoRoot& operator=(const CryptoRoot&) = delete;
};

// The cluster key file at `path` as a root loads it for Dannan: version 2 (SHA-384, HKDF-SHA384).
inline dannan::identity::ClusterKey load_cluster_key(const std::filesystem::path& path) {
  const dannan::crypto::openssl::EvpHash hash(dannan::crypto::algorithm::sha384);
  return dannan::identity::load_cluster_key(dannan::storage::posix_file_system(), path, hash,
                                            std::make_shared<const dannan::crypto::openssl::EvpHkdf>(dannan::crypto::algorithm::sha384),
                                            dannan::identity::cluster_key_v2);
}

// The same file loaded as version 1 (SHA-256, HKDF-SHA256), 0.14's and Macha's.
inline dannan::identity::ClusterKey load_cluster_key_v1(const std::filesystem::path& path) {
  const dannan::crypto::openssl::EvpHash hash(dannan::crypto::algorithm::sha256);
  return dannan::identity::load_cluster_key(dannan::storage::posix_file_system(), path, hash,
                                            std::make_shared<const dannan::crypto::openssl::EvpHkdf>(dannan::crypto::algorithm::sha256),
                                            dannan::identity::cluster_key_v1);
}

// Domain v1's storage key from the file, as a root makes it: loaded as version 1, then derived
// under storage_key_label_v1.
inline domain::StorageKey storage_key_v1(const std::filesystem::path& path) {
  return domain::StorageKey(load_cluster_key_v1(path).derive(domain::storage_key_label_v1, 32));
}

inline std::shared_ptr<const domain::StorageKey> shared_storage_key_v1(const std::filesystem::path& path) {
  return std::make_shared<const domain::StorageKey>(storage_key_v1(path));
}

}  // namespace dagda::test
