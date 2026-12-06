//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include "dagda/domain/wrap.h"
#include "dannan/crypto/algorithm.h"
#include "dannan/crypto/openssl/adapters.h"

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

}  // namespace dagda::test
