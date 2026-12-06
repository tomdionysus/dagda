//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/domain/wrap.h"

#include <stdexcept>
#include <utility>

#include "dannan/identity/crypto.h"
#include "dannan/net/codec.h"

namespace dagda::domain {
namespace {

using dannan::identity::NodeId;
using dannan::identity::Secret;
using dannan::net::Reader;
using dannan::net::Writer;

// The bounds a decoder holds a record to: past the largest of the stack's KEMs, AEADs and
// signatures (SLH-DSA-SHA2-256s signs in 29792 bytes).
constexpr size_t max_encapsulation = 4096;
constexpr size_t max_nonce = 64;
constexpr size_t max_tag = 64;
constexpr size_t max_ciphertext = 1024;
constexpr size_t max_signature = 32768;
constexpr size_t max_digest = 128;

std::span<const uint8_t> text(std::string_view value) { return {reinterpret_cast<const uint8_t*>(value.data()), value.size()}; }

Bytes sealing_info(const DomainId& domain, const NodeId& member, const NodeId& wrapper) {
  Writer out;
  out.raw(text(wrap_sealing_info));
  out.fixed(domain.bytes);
  out.fixed(member.bytes);
  out.fixed(wrapper.bytes);
  return out.take();
}

Secret sealing_key(const WrapSuite& suite, const Secret& shared, const WrappedKey& wrapped) {
  return suite.kdf.derive(shared.reveal(), {}, sealing_info(wrapped.domain, wrapped.member, wrapped.wrapper), suite.aead.key_size());
}

}  // namespace

std::optional<WrapKey> WrapKey::derive(const dannan::Identity& identity, const WrapSuite& suite) {
  if (!identity.has_custody()) return std::nullopt;
  const auto custody = identity.derive_local(wrap_label);
  return from_seed(suite.kem, suite.kdf.derive(custody.reveal(), {}, text(wrap_seed_info), suite.kem.seed_size()));
}

WrapKey WrapKey::from_seed(const dannan::crypto::Kem& kem, const Secret& seed) {
  if (seed.size() != kem.seed_size()) throw std::invalid_argument("a wrap key's seed is the KEM's seed size");
  return WrapKey(kem.id(), kem.derive(seed));
}

std::optional<Secret> WrapKey::decapsulate(const dannan::crypto::Kem& kem, std::span<const uint8_t> encapsulation) const {
  if (kem.id() != _kem) return std::nullopt;
  return kem.decapsulate(_pair.private_key, encapsulation);
}

Bytes wrap_associated_data(const DomainId& domain, const NodeId& member, const NodeId& wrapper, std::span<const uint8_t> encapsulation) {
  Writer out;
  out.raw(text(wrap_label));
  out.fixed(domain.bytes);
  out.fixed(member.bytes);
  out.fixed(wrapper.bytes);
  out.raw(encapsulation);
  return out.take();
}

Bytes wrap_signed_message(const WrappedKey& wrapped) {
  Writer out;
  out.raw(wrap_associated_data(wrapped.domain, wrapped.member, wrapped.wrapper, wrapped.encapsulation));
  out.raw(wrapped.nonce);
  out.raw(wrapped.tag);
  out.raw(wrapped.ciphertext);
  return out.take();
}

WrappedKey wrap(const WrapSuite& suite, const StorageKey& key, const DomainId& domain, const NodeId& wrapper, const WrapSigner& sign, const NodeId& member,
                std::span<const uint8_t> member_public) {
  auto encapsulated = suite.kem.encapsulate(member_public);
  if (!encapsulated) throw std::invalid_argument("the member's wrap key is not a key of this KEM");
  WrappedKey out;
  out.wrapper = wrapper;
  out.member = member;
  out.domain = domain;
  out.kem = suite.kem.id();
  out.encapsulation = std::move(encapsulated->ciphertext);
  out.nonce.resize(suite.aead.nonce_size());
  suite.entropy.fill(out.nonce);
  const auto sealing = sealing_key(suite, encapsulated->shared, out);
  auto sealed = suite.aead.seal(sealing.reveal(), out.nonce, key.bytes(), wrap_associated_data(domain, member, wrapper, out.encapsulation));
  const auto tag_at = sealed.size() - suite.aead.tag_size();
  out.tag.assign(sealed.begin() + static_cast<std::ptrdiff_t>(tag_at), sealed.end());
  sealed.resize(tag_at);
  out.ciphertext = std::move(sealed);
  out.signature = sign(wrap_signed_message(out));
  return out;
}

StorageKey unwrap(const WrapSuite& suite, const WrappedKey& wrapped, const WrapKey& member_key, std::span<const uint8_t> wrapper_identity_key) {
  if (wrapped.kem != suite.kem.id() || member_key.kem() != suite.kem.id()) throw std::runtime_error("a wrapped key under another KEM");
  // The signature first: a record nobody vouches for spends no decapsulation.
  if (!suite.verifier.verify(wrapper_identity_key, wrap_signed_message(wrapped), wrapped.signature))
    throw std::runtime_error("a wrapped key's signature does not verify under the wrapper's identity key");
  const auto shared = member_key.decapsulate(suite.kem, wrapped.encapsulation);
  if (!shared) throw std::runtime_error("a wrapped key's encapsulation is not one of this KEM");
  if (wrapped.tag.size() != suite.aead.tag_size()) throw std::runtime_error("a wrapped key's tag is not the AEAD's size");
  const auto sealing = sealing_key(suite, *shared, wrapped);
  Bytes sealed = wrapped.ciphertext;
  sealed.insert(sealed.end(), wrapped.tag.begin(), wrapped.tag.end());
  auto plain =
      suite.aead.open(sealing.reveal(), wrapped.nonce, sealed, wrap_associated_data(wrapped.domain, wrapped.member, wrapped.wrapper, wrapped.encapsulation));
  if (!plain) throw std::runtime_error("a wrapped key does not open");
  if (plain->size() != 32) throw std::runtime_error("a wrapped domain key is 32 bytes");
  return StorageKey(std::move(*plain));
}

Bytes encode_wrapped_key(const WrappedKey& wrapped) {
  Writer out;
  out.fixed(wrapped.wrapper.bytes);
  out.fixed(wrapped.member.bytes);
  out.fixed(wrapped.domain.bytes);
  out.u16(wrapped.kem);
  out.bytes(wrapped.encapsulation);
  out.bytes(wrapped.nonce);
  out.bytes(wrapped.tag);
  out.bytes(wrapped.ciphertext);
  out.bytes(wrapped.signature);
  return out.take();
}

WrappedKey decode_wrapped_key(std::span<const uint8_t> bytes, AlgorithmId kem) {
  Reader reader(bytes);
  WrappedKey out;
  out.wrapper.bytes = reader.fixed<16>();
  out.member.bytes = reader.fixed<16>();
  out.domain.bytes = reader.fixed<16>();
  out.kem = reader.u16();
  if (out.kem != kem) throw dannan::net::DecodeError("a wrapped key under another KEM");
  out.encapsulation = reader.bytes(max_encapsulation);
  out.nonce = reader.bytes(max_nonce);
  out.tag = reader.bytes(max_tag);
  out.ciphertext = reader.bytes(max_ciphertext);
  out.signature = reader.bytes(max_signature);
  reader.finish();
  return out;
}

WrapAdvert wrap_advert_of(const WrapSuite& suite, const WrapKey& key) { return WrapAdvert{key.kem(), suite.hash.id(), suite.hash.digest(key.public_key())}; }

Bytes encode_wrap_advert(const WrapAdvert& advert) {
  Writer out;
  out.u16(advert.kem);
  out.u16(advert.hash);
  out.bytes(advert.digest);
  return out.take();
}

std::optional<WrapAdvert> decode_wrap_advert(std::span<const uint8_t> bytes) {
  try {
    Reader reader(bytes);
    WrapAdvert out;
    out.kem = reader.u16();
    out.hash = reader.u16();
    out.digest = reader.bytes(max_digest);
    reader.finish();
    return out;
  } catch (const dannan::net::DecodeError&) {
    return std::nullopt;
  }
}

void advertise_wrap_key(dannan::Context& context, const WrapSuite& suite, const WrapKey& key) {
  context.nodes().advertise(wrap_advert, encode_wrap_advert(wrap_advert_of(suite, key)));
}

WrapAdvertCheck read_wrap_advert(const dannan::membership::NodeRecord& peer, const WrapSuite& suite) {
  WrapAdvertCheck out;
  const auto bytes = peer.advert(wrap_advert);
  if (!bytes) {
    out.why = "no wrap advert";
    return out;
  }
  auto advert = decode_wrap_advert(*bytes);
  if (!advert) {
    out.why = "wrap advert unreadable";
    return out;
  }
  if (advert->kem != suite.kem.id()) {
    out.why = "wrap advert names another KEM";
    return out;
  }
  if (advert->hash != suite.hash.id() || advert->digest.size() != suite.hash.size()) {
    out.why = "wrap advert names its key under another hash";
    return out;
  }
  out.advert = std::move(advert);
  return out;
}

bool wrap_key_matches(const WrapSuite& suite, const WrapAdvert& advert, std::span<const uint8_t> public_key) {
  if (advert.kem != suite.kem.id() || advert.hash != suite.hash.id()) return false;
  return dannan::identity::constant_time_equal(suite.hash.digest(public_key), advert.digest);
}

}  // namespace dagda::domain
