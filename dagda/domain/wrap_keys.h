//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <boost/asio/any_io_executor.hpp>
#include <chrono>
#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "dagda/domain/wrap.h"
#include "dagda/export.h"
#include "dannan/context.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/identity/certificate.h"
#include "dannan/membership/node_record.h"
#include "dannan/net/codec.h"

// The wrap key fetch (TODO/2026-12-06-wrap2.md, "The advert"): a node's advert names its wrap key
// by digest, and a peer asks the node itself for the key over Dannan's per-node request path,
// whose handshake authenticated the node. The key is checked against the advertised digest and
// kept by digest. The node's certificate is not fetched: it is the one Dannan's handshake proved
// and checked against the CA (Nodes::certificate), whose public key verifies what the node wraps.
namespace dagda::domain {

namespace message {

using dannan::net::MessageType;

// Dagda's own, beside the store's: a request with no payload, answered by the reply below. CONTROL
// lane, any class.
inline constexpr MessageType get_wrap_key = dannan::net::message_type("dagda/get_wrap_key");
// The KEM id (u16) and the public key as a blob.
inline constexpr MessageType wrap_key_reply = dannan::net::message_type("dagda/wrap_key_reply");

// Registers both types' wire rules (not the handler) on `routes`, by name. Before the node starts; throws
// as Routes::add does.
DAGDA_EXPORT void register_wrap_types(dannan::Routes& routes);

struct DAGDA_EXPORT WrapKeyReply {
  AlgorithmId kem = 0;
  Bytes public_key;
  bool operator==(const WrapKeyReply&) const = default;
};
DAGDA_EXPORT Bytes encode_wrap_key_reply(const WrapKeyReply& reply);
// Throws dannan::net::DecodeError for bytes that are not one, or a key past the bound.
DAGDA_EXPORT WrapKeyReply decode_wrap_key_reply(std::span<const uint8_t> bytes);

}  // namespace message

// A peer's wrap key, as fetched and checked.
struct DAGDA_EXPORT FetchedWrapKey {
  dannan::identity::NodeId node;
  WrapAdvert advert;
  Bytes public_key;
  // What Dannan's handshake proved for the node; nothing for a node met only by cluster key, so
  // what it wraps cannot be verified here.
  std::optional<dannan::identity::Certificate> certificate;
};

// The fetch's evidence: the key, or why there is none (no usable advert, no answer, a key that is
// not the advertised one).
struct DAGDA_EXPORT WrapKeyFetch {
  std::optional<FetchedWrapKey> key;
  // Whether the key came from the cache, with no call to the node.
  bool cached = false;
  std::string why;
};

struct DAGDA_EXPORT WrapKeysOptions {
  // The keys kept, by digest; past it the least recently used is forgotten. Non-zero.
  size_t max_keys = 4096;
  // The class a fetch is called in.
  dannan::sched::FrameType frame = dannan::sched::FrameType::control;
};

// Serves this node's wrap key to its peers and fetches theirs. Constructed once the node has its
// wrap key (Node::open); binds get_wrap_key and unbinds it when destroyed, waiting for the calls
// it is answering. Thread-safe.
class DAGDA_EXPORT WrapKeys {
 public:
  using Done = std::function<void(WrapKeyFetch)>;

  // `suite` and `own` outlive this. Throws std::invalid_argument for a zero bound.
  WrapKeys(dannan::Context& context, const WrapSuite& suite, const WrapKey& own, WrapKeysOptions options = {});
  ~WrapKeys();
  WrapKeys(const WrapKeys&) = delete;
  WrapKeys& operator=(const WrapKeys&) = delete;

  // `peer`'s wrap key, as its record advertises it: from the cache when its digest is kept,
  // otherwise asked of the node within `deadline`. `done` is posted to `executor` once, also when
  // the answer is known at once. Waits on nothing.
  void fetch(const dannan::membership::NodeRecord& peer, std::chrono::milliseconds deadline, const boost::asio::any_io_executor& executor, Done done);

  // The keys kept.
  size_t cached() const;

 private:
  // The cache, shared with the calls in flight, which may finish after this is gone.
  struct State {
    State(const WrapSuite& wrap, size_t bound) : suite(wrap), max_keys(bound) {}
    const WrapSuite& suite;
    const size_t max_keys;
    mutable dannan::contract::Mutex mutex;
    bool stopped DANNAN_GUARDED_BY(mutex) = false;
    // Digest to key, with the digests most recent first. Keyed by the digest's bytes as a string:
    // GCC 14 warns falsely (stringop-overread) on a map ordered by byte vectors.
    struct Entry {
      Bytes public_key;
      std::list<std::string>::iterator recent;
    };
    std::map<std::string, Entry> keys DANNAN_GUARDED_BY(mutex);
    std::list<std::string> recent DANNAN_GUARDED_BY(mutex);

    std::optional<Bytes> find(const Bytes& digest) DANNAN_EXCLUDES(mutex);
    void keep(const Bytes& digest, const Bytes& public_key) DANNAN_EXCLUDES(mutex);
  };

  dannan::net::Handled answer(const dannan::net::Message& request) const;

  dannan::Context& _context;
  const WrapKey& _own;
  const WrapKeysOptions _options;
  const std::shared_ptr<State> _state;
};

}  // namespace dagda::domain
