//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/domain/wrap_keys.h"

#include <boost/asio/post.hpp>
#include <stdexcept>
#include <utility>

namespace dagda::domain {
namespace message {

using dannan::net::Reader;
using dannan::net::Writer;

// Past the largest of the stack's KEM public keys (X25519MLKEM1024's 1600 bytes).
constexpr size_t max_wrap_public_key = 4096;

void register_wrap_types(dannan::Routes& routes) {
  using dannan::net::Frames;
  using dannan::net::Lanes;
  routes.add(get_wrap_key, {"dagda.get_wrap_key", Lanes::control, Frames::any});
  routes.add(wrap_key_reply, {"dagda.wrap_key_reply", Lanes::control, Frames::any});
}

Bytes encode_wrap_key_reply(const WrapKeyReply& reply) {
  Writer out;
  out.u16(reply.kem);
  out.bytes(reply.public_key);
  return out.take();
}

WrapKeyReply decode_wrap_key_reply(std::span<const uint8_t> bytes) {
  Reader reader(bytes);
  WrapKeyReply out;
  out.kem = reader.u16();
  out.public_key = reader.bytes(max_wrap_public_key);
  reader.finish();
  return out;
}

}  // namespace message

namespace {

using dannan::net::CallOutcome;
using dannan::net::Handled;
using dannan::net::Message;

// Why a call came to nothing: the peer's refusal, or why no reply came.
std::string outcome_text(const CallOutcome& outcome) {
  if (!outcome.reply) return outcome.failure.empty() ? "no reply" : outcome.failure;
  if (const auto refusal = dannan::net::refusal_of(*outcome.reply))
    return std::to_string(refusal->status) + " " + refusal->code + (refusal->message.empty() ? "" : ": " + refusal->message);
  return "reply type " + std::to_string(static_cast<uint16_t>(outcome.reply->type));
}

}  // namespace

std::optional<Bytes> WrapKeys::State::find(const Bytes& digest) {
  const std::string key(digest.begin(), digest.end());
  dannan::contract::Lock held(mutex);
  const auto found = keys.find(key);
  if (found == keys.end()) return std::nullopt;
  recent.splice(recent.begin(), recent, found->second.recent);
  return found->second.public_key;
}

void WrapKeys::State::keep(const Bytes& digest, const Bytes& public_key) {
  const std::string key(digest.begin(), digest.end());
  dannan::contract::Lock held(mutex);
  if (const auto found = keys.find(key); found != keys.end()) {
    recent.splice(recent.begin(), recent, found->second.recent);
    return;
  }
  recent.push_front(key);
  keys.emplace(key, Entry{public_key, recent.begin()});
  while (keys.size() > max_keys) {
    keys.erase(recent.back());
    recent.pop_back();
  }
}

WrapKeys::WrapKeys(dannan::Context& context, const WrapSuite& suite, const WrapKey& own, WrapKeysOptions options)
    : _context(context), _own(own), _options(options), _state(std::make_shared<State>(suite, options.max_keys)) {
  if (options.max_keys == 0) throw std::invalid_argument("WrapKeys keeps at least one key");
  _context.routes().bind(message::get_wrap_key,
                         [this](const dannan::membership::NodeRecord&, dannan::sched::FrameType, const Message& request) { return answer(request); });
}

// The route first, so no request is answered while the rest goes; then the calls in flight are told
// the cache has gone.
WrapKeys::~WrapKeys() {
  _context.routes().unbind(message::get_wrap_key);
  dannan::contract::Lock held(_state->mutex);
  _state->stopped = true;
}

Handled WrapKeys::answer(const Message& request) const {
  if (!request.payload.empty()) return Handled::failed(400, "invalid_request", "get_wrap_key carries nothing");
  const auto key = _own.public_key();
  return Handled::processed({message::wrap_key_reply, message::encode_wrap_key_reply({_own.kem(), Bytes(key.begin(), key.end())}), {}});
}

void WrapKeys::fetch(const dannan::membership::NodeRecord& peer, std::chrono::milliseconds deadline, const boost::asio::any_io_executor& executor, Done done) {
  const auto read = read_wrap_advert(peer, _state->suite);
  const auto give = [&](WrapKeyFetch fetched) { boost::asio::post(executor, [done = std::move(done), fetched = std::move(fetched)] { done(fetched); }); };
  if (!read.advert) return give({std::nullopt, false, read.why});
  const auto advert = *read.advert;
  if (auto kept = _state->find(advert.digest))
    return give({FetchedWrapKey{peer.id, advert, std::move(*kept), _context.nodes().certificate(peer.id)}, true, {}});

  // The answer is checked against the advert the call was made under: a key that changed
  // meanwhile is fetched again under its new advert.
  auto& nodes = _context.nodes();
  _context.routes().call(peer, message::get_wrap_key, {}, _options.frame, deadline, executor,
                         [state = _state, &nodes, node = peer.id, advert, done = std::move(done)](CallOutcome outcome) {
                           WrapKeyFetch out;
                           if (!outcome.reply || outcome.reply->type != message::wrap_key_reply) {
                             out.why = "the node did not give its wrap key: " + outcome_text(outcome);
                             return done(std::move(out));
                           }
                           message::WrapKeyReply reply;
                           try {
                             reply = message::decode_wrap_key_reply(outcome.reply->payload);
                           } catch (const std::exception& error) {
                             out.why = std::string("the node's wrap key is unreadable: ") + error.what();
                             return done(std::move(out));
                           }
                           {
                             // Under the lock, so the suite is not reached once the owner has gone.
                             dannan::contract::Lock held(state->mutex);
                             if (state->stopped) {
                               out.why = "stopping";
                               return done(std::move(out));
                             }
                             if (reply.kem != advert.kem || !wrap_key_matches(state->suite, advert, reply.public_key)) {
                               out.why = "the node's wrap key is not the one its advert names";
                               return done(std::move(out));
                             }
                           }
                           state->keep(advert.digest, reply.public_key);
                           out.key = FetchedWrapKey{node, advert, std::move(reply.public_key), nodes.certificate(node)};
                           done(std::move(out));
                         });
}

size_t WrapKeys::cached() const {
  dannan::contract::Lock held(_state->mutex);
  return _state->keys.size();
}

}  // namespace dagda::domain
