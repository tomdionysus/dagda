//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/heads/messages.h"

#include <algorithm>

#include "dannan/net/codec.h"

namespace dagda::heads::message {

using dannan::net::Frames;
using dannan::net::Lanes;
using dannan::net::Reader;
using dannan::net::Registration;
using dannan::net::Writer;

void register_types(dannan::Routes& routes, const Types& types) {
  const auto add = [&](const Named& type, bool ordered = false, bool notification = false) {
    Registration registration;
    registration.name = type.name();
    registration.lanes = Lanes::control;
    registration.frames = Frames::any;
    registration.ordered = ordered;
    registration.notification = notification;
    routes.add(std::move(registration));
  };
  add(types.put_history_entry, true);
  add(types.put_commit, true);
  add(types.accept_commit, true);
  add(types.get_history_entry);
  add(types.has_history_entry);
  add(types.get_heads);
  add(types.get_history_record);
  add(types.get_committed);
  add(types.get_current);
  add(types.get_identity);
  add(types.get_authors);
  add(types.notice, false, true);
  add(types.record_reply);
  add(types.identity_reply);
  add(types.history_entry_reply);
  add(types.heads_reply);
  add(types.authors_reply);
}

Bytes encode_hash(const Hash256& hash) {
  Writer writer;
  writer.fixed(hash.bytes);
  return writer.take();
}

Hash256 decode_hash(std::span<const uint8_t> payload) {
  Reader reader(payload);
  Hash256 hash;
  hash.bytes = reader.fixed<32>();
  reader.finish();
  return hash;
}

Bytes encode_notice(uint64_t generation) {
  Writer writer;
  writer.u64(generation);
  return writer.take();
}

uint64_t decode_notice(std::span<const uint8_t> payload) {
  Reader reader(payload);
  const auto generation = reader.u64();
  reader.finish();
  return generation;
}

Bytes encode_identity(const HeadIdentity& identity) {
  Writer writer;
  writer.u64(identity.generation);
  writer.fixed(identity.hash.bytes);
  return writer.take();
}

HeadIdentity decode_identity(std::span<const uint8_t> payload) {
  Reader reader(payload);
  HeadIdentity identity;
  identity.generation = reader.u64();
  identity.hash.bytes = reader.fixed<32>();
  reader.finish();
  return identity;
}

Bytes encode_accept(const AcceptedCommit& accepted) {
  const auto certificate = encode_acceptance(accepted.acceptance);
  Writer writer;
  writer.u32(static_cast<uint32_t>(certificate.size()));
  writer.raw(certificate);
  encode_clock(writer, accepted.closed_puts);
  return writer.take();
}

AcceptedCommit decode_accept(std::span<const uint8_t> payload) {
  Reader reader(payload);
  AcceptedCommit accepted;
  const auto length = reader.u32();
  accepted.acceptance = decode_acceptance(reader.raw(length));
  accepted.closed_puts = decode_clock(reader);
  reader.finish();
  return accepted;
}

Bytes encode_authors(const AuthorsReply& reply) {
  const auto& authors = reply.authors;
  Writer writer;
  writer.u32(static_cast<uint32_t>(authors.own.size()));
  for (const auto& author : authors.own) writer.fixed(author.bytes);
  writer.u8(authors.node ? 1 : 0);
  if (authors.node) writer.fixed(authors.node->bytes);
  encode_clock(writer, reply.closed_puts);
  writer.u32(static_cast<uint32_t>(reply.heads.size()));
  for (const auto& head : reply.heads) {
    writer.u64(head.generation);
    writer.fixed(head.hash.bytes);
  }
  return writer.take();
}

AuthorsReply decode_authors(std::span<const uint8_t> payload) {
  Reader reader(payload);
  AuthorsReply reply;
  auto& authors = reply.authors;
  for (auto left = reader.u32(); left > 0; --left) authors.own.push_back(NodeId{reader.fixed<16>()});
  const auto node = reader.u8();
  if (node > 1) throw DecodeError("an authors reply's node flag is neither yes nor no");
  if (node) authors.node = NodeId{reader.fixed<16>()};
  reply.closed_puts = decode_clock(reader);
  for (auto left = reader.u32(); left > 0; --left) {
    HeadIdentity head;
    head.generation = reader.u64();
    head.hash.bytes = reader.fixed<32>();
    reply.heads.push_back(head);
  }
  reader.finish();
  return reply;
}

Bytes with_space(Bytes payload, const std::optional<SpaceId>& space) {
  if (space) payload.insert(payload.end(), space->bytes.begin(), space->bytes.end());
  return payload;
}

std::optional<SpaceId> space_of_empty(std::span<const uint8_t> payload) {
  if (payload.empty()) return std::nullopt;
  if (payload.size() != sizeof(SpaceId{}.bytes)) throw DecodeError("a request with no body carries nothing but a space id");
  SpaceId space;
  std::copy(payload.begin(), payload.end(), space.bytes.begin());
  return space;
}

}  // namespace dagda::heads::message
