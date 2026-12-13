//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A domain's bytes from other nodes (domain/wrap.h, wrap/2): a wrapped domain key, decoded
// (net::DecodeError) and unwrapped (std::runtime_error), and a node record's wrap
// advert, read and matched, which answers and never throws. And a domain id as
// text, which parses to nothing on anything else.

#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "dagda/domain/domain_id.h"
#include "dagda/domain/wrap.h"
#include "dagda/domain/wrap_keys.h"
#include "dagda/fuzz/samples.h"
#include "dannan/crypto/algorithm.h"
#include "dannan/crypto/openssl/adapters.h"
#include "dannan/fuzz/fuzz.h"
#include "dannan/identity/secure_memory.h"
#include "dannan/membership/node_record.h"

namespace dagda::fuzz {
namespace {

using dannan::fuzz::Registration;
using dannan::net::Bytes;
using dannan::net::DecodeError;

constexpr uint8_t advertiser = 3;

// The fuzz target's root: the stack's algorithms, two nodes' wrap keys from fixed seeds, and the
// wrapper's identity key. Made once, since each is a key generation.
struct WrapFixture {
  dannan::crypto::openssl::SystemEntropy entropy;
  dannan::crypto::openssl::EvpKem kem{dannan::crypto::algorithm::x25519_ml_kem_768, entropy};
  dannan::crypto::openssl::EvpHkdf kdf{dannan::crypto::algorithm::sha384};
  dannan::crypto::openssl::EvpAead aead{dannan::crypto::algorithm::aes_256_gcm};
  dannan::crypto::openssl::EvpSigner signer{dannan::crypto::algorithm::ed25519, entropy};
  dannan::crypto::openssl::EvpVerifier verifier{dannan::crypto::algorithm::ed25519};
  dannan::crypto::openssl::EvpHash hash{dannan::crypto::algorithm::sha384};
  domain::WrapSuite suite{kem, kdf, aead, entropy, verifier, hash};
  domain::WrapKey wrapper = key_of(0x11);
  domain::WrapKey member = key_of(0x22);
  dannan::identity::Secret identity = signer.generate();
  Bytes identity_public = signer.public_key(identity);

  domain::WrapKey key_of(uint8_t fill) const { return domain::WrapKey::from_seed(kem, dannan::identity::Secret(Bytes(kem.seed_size(), fill))); }
};

const WrapFixture& wrap_fixture() {
  static const WrapFixture fixture;
  return fixture;
}

const Registration wrapped_key(
    "domain_wrapped_key",
    [](std::span<const uint8_t> data) {
      const auto& fixture = wrap_fixture();
      try {
        const auto wrapped = domain::decode_wrapped_key(data, fixture.kem.id());
        try {
          (void)domain::unwrap(fixture.suite, wrapped, fixture.member, fixture.identity_public);
        } catch (const std::runtime_error&) {
        }
      } catch (const DecodeError&) {
      }
    },
    [] {
      const auto& fixture = wrap_fixture();
      const domain::WrapSigner sign = [&](std::span<const uint8_t> message) { return fixture.signer.sign(fixture.identity, message); };
      const auto wrapped = domain::wrap(fixture.suite, sample_key(), domain::domain_v1, sample_node(1), sign, sample_node(2), fixture.member.public_key());
      return std::vector<Bytes>{domain::encode_wrapped_key(wrapped)};
    });

// The advert as a peer's record carries it, read under the root's suite and checked against a key.
const Registration wrap_advert_record(
    "domain_wrap_advert",
    [](std::span<const uint8_t> data) {
      const auto& fixture = wrap_fixture();
      dannan::membership::NodeRecord peer;
      peer.id = sample_node(advertiser);
      peer.adverts[domain::wrap_advert] = Bytes(data.begin(), data.end());
      const auto read = domain::read_wrap_advert(peer, fixture.suite);
      if (read.advert) (void)domain::wrap_key_matches(fixture.suite, *read.advert, fixture.wrapper.public_key());
    },
    [] {
      const auto& fixture = wrap_fixture();
      return std::vector<Bytes>{domain::encode_wrap_advert(domain::wrap_advert_of(fixture.suite, fixture.wrapper))};
    });

// A fetched wrap key's reply (domain/wrap_keys.h), decoded and checked against the advert it was
// asked under, as the fetch does.
const Registration wrap_key_reply(
    "domain_wrap_key_reply",
    [](std::span<const uint8_t> data) {
      const auto& fixture = wrap_fixture();
      try {
        const auto reply = domain::message::decode_wrap_key_reply(data);
        (void)domain::wrap_key_matches(fixture.suite, domain::wrap_advert_of(fixture.suite, fixture.wrapper), reply.public_key);
      } catch (const DecodeError&) {
      }
    },
    [] {
      const auto& fixture = wrap_fixture();
      const auto key = fixture.wrapper.public_key();
      return std::vector<Bytes>{domain::message::encode_wrap_key_reply({fixture.kem.id(), Bytes(key.begin(), key.end())})};
    });

const Registration domain_id(
    "domain_id",
    [](std::span<const uint8_t> data) {
      const std::string text(data.begin(), data.end());
      (void)domain::DomainId::parse(text);
    },
    [] {
      const auto text = domain::to_string(domain::domain_v1);
      return std::vector<Bytes>{Bytes(text.begin(), text.end())};
    });

}  // namespace
}  // namespace dagda::fuzz
