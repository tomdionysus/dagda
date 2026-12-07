//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "dagda/domain/domain_id.h"
#include "dagda/domain/storage_key.h"
#include "dagda/export.h"
#include "dannan/context.h"
#include "dannan/crypto/ports.h"
#include "dannan/identity/node_id.h"
#include "dannan/identity/secure_memory.h"
#include "dannan/membership/node_record.h"

// Key wrap 2 (TODO/2026-12-06-wrap2.md; the maintainer's P0, 2026-12-06): each node derives a KEM
// key pair from its custody; a wrapper encapsulates to a member's public key, seals the domain key
// under a key derived from the shared secret, binds the domain, both nodes and the encapsulation in
// the associated data, and signs the record with its identity key. Every algorithm comes in
// through the ports, chosen by the root; nothing here names one.
namespace dagda::domain {

using Bytes = std::vector<uint8_t>;
using dannan::crypto::AlgorithmId;

// The custody label the wrap key is derived under; also the label the record's associated data
// starts with.
inline constexpr std::string_view wrap_label = "dagda/wrap/2";
// The KDF info a custody secret is expanded under into the KEM's seed.
inline constexpr std::string_view wrap_seed_info = "dagda/wrap/2/seed";
// The KDF info the sealing key is derived under, before the domain and both node ids.
inline constexpr std::string_view wrap_sealing_info = "dagda/domain-wrap/2";
// The advert on the node record naming the wrap key by its digest.
inline constexpr const char* wrap_advert = "dagda.wrap";

// The ports a wrap uses, held by the caller (Node, from Dannan's Suite). The verifier checks the
// wrapper's identity signature; the hash names a public key in the advert.
struct DAGDA_EXPORT WrapSuite {
  const dannan::crypto::Kem& kem;
  const dannan::crypto::Kdf& kdf;
  const dannan::crypto::Aead& aead;
  dannan::crypto::Entropy& entropy;
  const dannan::crypto::Verifier& verifier;
  const dannan::crypto::Hash& hash;
};

// Signs a message with the wrapper's identity key.
using WrapSigner = std::function<Bytes(std::span<const uint8_t>)>;

// This node's wrap key: a KEM key pair, the private half in secure memory. Move-only; read-only
// once made, so any thread may read it.
class DAGDA_EXPORT WrapKey {
 public:
  // From the node's custody under wrap_label, expanded by the suite's KDF to the KEM's seed;
  // nothing without custody. Waits on nothing.
  static std::optional<WrapKey> derive(const dannan::Identity& identity, const WrapSuite& suite);
  // From a seed of the KEM's seed size. Throws std::invalid_argument for another size.
  static WrapKey from_seed(const dannan::crypto::Kem& kem, const dannan::identity::Secret& seed);

  AlgorithmId kem() const noexcept { return _kem; }
  std::span<const uint8_t> public_key() const noexcept { return _pair.public_key; }
  // The shared secret of an encapsulation to this key; nothing for one that is not the KEM's.
  std::optional<dannan::identity::Secret> decapsulate(const dannan::crypto::Kem& kem, std::span<const uint8_t> encapsulation) const;

 private:
  WrapKey(AlgorithmId kem, dannan::crypto::KemKeyPair pair) : _kem(kem), _pair(std::move(pair)) {}

  AlgorithmId _kem;
  dannan::crypto::KemKeyPair _pair;
};

// A domain key sealed to one member by one wrapper. The sealing key is the KDF of the KEM's shared
// secret, no salt, info wrap_sealing_info || domain || member || wrapper; the associated data is
// wrap_label || domain || member || wrapper || encapsulation; the signature is the wrapper's
// identity key over the associated data || nonce || tag || ciphertext.
struct DAGDA_EXPORT WrappedKey {
  dannan::identity::NodeId wrapper;
  dannan::identity::NodeId member;
  DomainId domain{};
  AlgorithmId kem = 0;
  Bytes encapsulation;
  Bytes nonce;
  Bytes tag;
  Bytes ciphertext;
  Bytes signature;
  bool operator==(const WrappedKey&) const = default;
};

// The associated data of a wrap.
DAGDA_EXPORT Bytes wrap_associated_data(const DomainId& domain, const dannan::identity::NodeId& member, const dannan::identity::NodeId& wrapper,
                                        std::span<const uint8_t> encapsulation);
// What the wrapper signs.
DAGDA_EXPORT Bytes wrap_signed_message(const WrappedKey& wrapped);
// Seals `key` to `member`, encapsulating to `member_public` under a fresh nonce from the suite's
// entropy, and signs it with `sign`. Throws std::invalid_argument when `member_public` is not a
// key of the suite's KEM. Waits on nothing; thread-safe as the ports are.
DAGDA_EXPORT WrappedKey wrap(const WrapSuite& suite, const StorageKey& key, const DomainId& domain, const dannan::identity::NodeId& wrapper,
                             const WrapSigner& sign, const dannan::identity::NodeId& member, std::span<const uint8_t> member_public);
// Opens what wrap sealed, on the member: the signature is checked under `wrapper_identity_key`
// (the wrapper's identity public key, from its certificate) before anything is decapsulated. The
// key lands in secure memory. Throws std::runtime_error, saying why, for another KEM, a signature
// that does not verify, or a record that does not open. Waits on nothing; thread-safe.
DAGDA_EXPORT StorageKey unwrap(const WrapSuite& suite, const WrappedKey& wrapped, const WrapKey& member_key, std::span<const uint8_t> wrapper_identity_key);

// Dagda's own bytes: wrapper, member, domain, the KEM id (u16), then the encapsulation, nonce, tag,
// ciphertext and signature as blobs. Decoding throws dannan::net::DecodeError, also for a KEM id
// other than `kem`.
DAGDA_EXPORT Bytes encode_wrapped_key(const WrappedKey& wrapped);
DAGDA_EXPORT WrappedKey decode_wrapped_key(std::span<const uint8_t> bytes, AlgorithmId kem);

// The advert names the wrap key, which is too large for a node record (TODO/2026-12-06-wrap2.md,
// "The advert"): the KEM id, the hash's id and the digest of the public key. A peer fetches the key
// from the node itself, over a session that authenticates it, and checks it against the digest.
struct DAGDA_EXPORT WrapAdvert {
  AlgorithmId kem = 0;
  AlgorithmId hash = 0;
  Bytes digest;
  bool operator==(const WrapAdvert&) const = default;
};
DAGDA_EXPORT WrapAdvert wrap_advert_of(const WrapSuite& suite, const WrapKey& key);
DAGDA_EXPORT Bytes encode_wrap_advert(const WrapAdvert& advert);
// Nothing for bytes that are not an advert.
DAGDA_EXPORT std::optional<WrapAdvert> decode_wrap_advert(std::span<const uint8_t> bytes);
// Publishes this node's advert (Nodes::advertise). Waits on nothing.
DAGDA_EXPORT void advertise_wrap_key(dannan::Context& context, const WrapSuite& suite, const WrapKey& key);
// A peer's advert, or why there is none usable: missing, unreadable, or another KEM or hash than
// the suite's.
struct DAGDA_EXPORT WrapAdvertCheck {
  std::optional<WrapAdvert> advert;
  std::string why;
};
DAGDA_EXPORT WrapAdvertCheck read_wrap_advert(const dannan::membership::NodeRecord& peer, const WrapSuite& suite);
// Whether a public key fetched from the node is the one its advert names, in constant time.
DAGDA_EXPORT bool wrap_key_matches(const WrapSuite& suite, const WrapAdvert& advert, std::span<const uint8_t> public_key);

}  // namespace dagda::domain
