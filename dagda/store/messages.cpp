//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/messages.h"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

namespace dagda::store::message {
namespace {

using dannan::net::DecodeError;
using dannan::net::Frames;
using dannan::net::Lanes;
using dannan::net::Reader;
using dannan::net::Writer;

ObjectId read_id(Reader& reader) { return ObjectId{reader.fixed<32>()}; }

// Registers `name` with its rules. The constant beside it is that name's number, or
// a call under the constant would go out as a type nobody registered.
void add(dannan::Routes& routes, MessageType type, std::string name, Lanes lanes, Frames frames) {
  if (dannan::net::message_type(name) != type) throw std::logic_error("dagda: the constant for " + name + " is not that name's number");
  routes.add({std::move(name), lanes, frames});
}

}  // namespace

void register_types(dannan::Routes& routes) {
  // Objects travel on DATA in any class but control; presence, CONTROL
  // objects and claims on CONTROL at whatever class the caller chose
  // (speculative by default, as protocol 23 sent them). have_control_objects
  // is control work and travels only in the control frame. Replies inherit
  // their request's class.
  add(routes, have_object, "dagda/have_object", Lanes::control, Frames::any);
  add(routes, get_object, "dagda/get_object", Lanes::data, Frames::not_control);
  add(routes, put_object, "dagda/put_object", Lanes::data, Frames::not_control);
  add(routes, get_control_object, "dagda/get_control_object", Lanes::control, Frames::any);
  add(routes, put_control_object, "dagda/put_control_object", Lanes::control, Frames::any);
  add(routes, put_object_deferred, "dagda/put_object_deferred", Lanes::data, Frames::not_control);
  add(routes, object_durability_barrier, "dagda/object_durability_barrier", Lanes::data, Frames::not_control);
  add(routes, retain_objects, "dagda/retain_objects", Lanes::control, Frames::any);
  add(routes, have_objects, "dagda/have_objects", Lanes::control, Frames::any);
  add(routes, have_control_objects, "dagda/have_control_objects", Lanes::control, Frames::control_only);
  add(routes, durability_covered, "dagda/durability_covered", Lanes::data, Frames::not_control);
  // Repair's: a validated presence and a delete each take DATA credit on the
  // peer, so never the control frame; a trie question reads only the state
  // device.
  add(routes, delete_object, "dagda/delete_object", Lanes::control, Frames::not_control);
  add(routes, have_valid_objects, "dagda/have_valid_objects", Lanes::control, Frames::not_control);
  add(routes, check_objects, "dagda/check_objects", Lanes::control, Frames::not_control);
  add(routes, trie_diff, "dagda/trie_diff", Lanes::control, Frames::any);
  // A delete journals claims and unlinks files, never reads an object: the
  // control lane, any class but control.
  add(routes, remove_objects, "dagda/remove_objects", Lanes::control, Frames::not_control);
  add(routes, remove_objects_reply, "dagda/remove_objects_reply", Lanes::control, Frames::any);
  // An offer is answered from the index, as a presence is: the control lane.
  add(routes, offer_objects, "dagda/offer_objects", Lanes::control, Frames::any);
  add(routes, offer_objects_reply, "dagda/offer_objects_reply", Lanes::control, Frames::any);
  // A fetch of many reads DATA, as get_object does.
  add(routes, get_objects, "dagda/get_objects", Lanes::data, Frames::not_control);
  add(routes, get_objects_reply, "dagda/get_objects_reply", Lanes::data, Frames::any);
  // Answered from the ledger: the control lane, as a claim is made on it.
  add(routes, object_claims, "dagda/object_claims", Lanes::control, Frames::any);
  add(routes, object_claims_reply, "dagda/object_claims_reply", Lanes::control, Frames::any);
  // Answered from the claims and the inventory, reading no object.
  add(routes, unkept_objects, "dagda/unkept_objects", Lanes::control, Frames::any);
  add(routes, unkept_objects_reply, "dagda/unkept_objects_reply", Lanes::control, Frames::any);
  // A claim made again: with a DATA object's bytes on DATA, as a put is; else on the control lane, a
  // CONTROL object's bytes too. One reply serves both.
  add(routes, repeat_claims, "dagda/repeat_claims", Lanes::control, Frames::any);
  add(routes, repeat_object, "dagda/repeat_object", Lanes::data, Frames::not_control);
  add(routes, repeat_reply, "dagda/repeat_reply", Lanes::both, Frames::any);
  add(routes, bool_reply, "dagda/bool_reply", Lanes::both, Frames::any);
  add(routes, object_reply, "dagda/object_reply", Lanes::data, Frames::any);
  add(routes, control_object_reply, "dagda/control_object_reply", Lanes::control, Frames::any);
  add(routes, have_objects_reply, "dagda/have_objects_reply", Lanes::control, Frames::any);
  add(routes, have_control_objects_reply, "dagda/have_control_objects_reply", Lanes::control, Frames::any);
  add(routes, have_valid_objects_reply, "dagda/have_valid_objects_reply", Lanes::control, Frames::any);
  add(routes, check_objects_reply, "dagda/check_objects_reply", Lanes::control, Frames::any);
  add(routes, trie_diff_reply, "dagda/trie_diff_reply", Lanes::control, Frames::any);
}

Bytes encode_id(const ObjectId& id) {
  Writer writer;
  writer.fixed(id.bytes);
  return writer.take();
}

ObjectId decode_id(std::span<const uint8_t> payload) {
  Reader reader(payload);
  const auto id = read_id(reader);
  reader.finish();
  return id;
}

void encode_principal(Writer& writer, const WritePrincipal& principal) {
  writer.u8(static_cast<uint8_t>(principal.principal.kind));
  writer.string(principal.principal.id);
  writer.string(principal.prefix);
}

WritePrincipal decode_principal(Reader& reader) {
  WritePrincipal out;
  const auto kind = reader.u8();
  if (kind > static_cast<uint8_t>(dannan::contract::Principal::Kind::directory)) throw DecodeError("invalid principal kind");
  out.principal.kind = static_cast<dannan::contract::Principal::Kind>(kind);
  out.principal.id = reader.string(4096);
  out.prefix = reader.string(4096);
  return out;
}

bool says_classes(const ledger::PutClasses& classes) {
  return classes.said != ledger::PutClasses::Said::nothing && (classes.classes.unknown || !classes.classes.names.empty());
}

namespace {

// No principal's kind, so what follows an object's bytes is told from its first byte.
constexpr uint8_t classes_mark = 0xff;
constexpr uint8_t claim_mark = 0xfe;
constexpr uint8_t end_mark = 0xfd;
constexpr uint8_t class_unknown = 1;
constexpr uint8_t class_of_stored_kind = 2;
constexpr uint8_t class_said_by_holder = 4;

void encode_classes(Writer& writer, const ledger::PutClasses& classes) {
  if (!says_classes(classes)) return;
  ledger::HeldLedger::check(classes);
  const auto& held = classes.classes;
  if (held.names.size() > ledger::HeldLedger::max_classes) throw std::invalid_argument("an object of more classes than a record keeps");
  writer.u8(classes_mark);
  writer.u8(static_cast<uint8_t>((held.unknown ? class_unknown : 0) | (held.stored_kind ? class_of_stored_kind : 0) |
                                 (classes.said == ledger::PutClasses::Said::holder ? class_said_by_holder : 0)));
  writer.u32(static_cast<uint32_t>(held.names.size()));
  for (const auto& name : held.names) writer.string(name);
}

// What follows the mark.
ledger::PutClasses decode_classes(Reader& reader) {
  const auto flags = reader.u8();
  if (flags > (class_unknown | class_of_stored_kind | class_said_by_holder)) throw DecodeError("invalid object class flags");
  ledger::PutClasses out;
  out.said = flags & class_said_by_holder ? ledger::PutClasses::Said::holder : ledger::PutClasses::Said::writer;
  out.classes.unknown = flags & class_unknown;
  out.classes.stored_kind = flags & class_of_stored_kind;
  const auto count = reader.u32();
  if (count > ledger::HeldLedger::max_classes) throw DecodeError("too many object classes");
  for (uint32_t i = 0; i < count; ++i) {
    auto name = reader.string(ledger::HeldLedger::max_class_name);
    if (name.empty() || (!out.classes.names.empty() && name <= *out.classes.names.rbegin())) throw DecodeError("object classes out of order");
    out.classes.names.insert(std::move(name));
  }
  if (!says_classes(out)) throw DecodeError("object classes that say nothing");
  return out;
}

bool whole(const contract::PutClaim& claim) { return claim.space != contract::SpaceId{} && claim.author != contract::NodeId{} && claim.number; }

void encode_claim(Writer& writer, const contract::PutClaim& claim) {
  if (!whole(claim)) throw std::invalid_argument("a put's claim with no space, author or number");
  writer.u8(claim_mark);
  writer.fixed(claim.space.bytes);
  writer.fixed(claim.author.bytes);
  writer.u64(claim.number);
}

// What follows the mark.
contract::PutClaim decode_claim(Reader& reader) {
  contract::PutClaim out;
  out.space.bytes = reader.fixed<32>();
  out.author.bytes = reader.fixed<16>();
  out.number = reader.u64();
  if (!whole(out)) throw DecodeError("a put's claim with no space, author or number");
  return out;
}

// Whether a message can say it: some time, and no more than its four bytes hold.
bool sayable(std::chrono::milliseconds time_left) { return time_left.count() > 0 && time_left.count() <= 0xffffffffll; }

void encode_end(Writer& writer, std::chrono::milliseconds time_left) {
  if (!sayable(time_left)) throw std::invalid_argument("a claim made or ended with no time left, or more than its message can say");
  writer.u8(end_mark);
  writer.u32(static_cast<uint32_t>(time_left.count()));
}

// The mark and what follows it: nothing that makes or ends a claim is taken without it.
std::chrono::milliseconds decode_end(Reader& reader) {
  if (!reader.remaining() || reader.u8() != end_mark)
    throw DecodeError("a claim is made or ended with no word of how long its sender waits: the message's form is older than this node's");
  const std::chrono::milliseconds out(reader.u32());
  if (!sayable(out)) throw DecodeError("a claim made or ended with no time left");
  return out;
}

// What follows an object's bytes in a payload of its own: a principal, its classes and the claim it is
// put under with the time its sender waits, in that order, each there or not.
template <typename Object>
void decode_trailer(std::span<const uint8_t> payload, Reader& reader, Object& out) {
  const auto next = [&] { return payload[payload.size() - reader.remaining()]; };
  if (reader.remaining() && next() != classes_mark && next() != claim_mark) out.principal = decode_principal(reader);
  if (reader.remaining() && next() == classes_mark) {
    (void)reader.u8();
    out.classes = decode_classes(reader);
  }
  if (reader.remaining() && next() == claim_mark) {
    (void)reader.u8();
    out.claim = decode_claim(reader);
    out.time_left = decode_end(reader);
  }
  reader.finish();
}

}  // namespace

void append_classes(Bytes& payload, const ledger::PutClasses& classes) {
  Writer tail;
  encode_classes(tail, classes);
  payload.insert(payload.end(), tail.data().begin(), tail.data().end());
}

Bytes encode_object(const ObjectId& id, std::span<const uint8_t> data, const std::optional<WritePrincipal>& principal, Bytes into,
                    const ledger::PutClasses& classes, const std::optional<contract::PutClaim>& claim, std::chrono::milliseconds time_left) {
  // The writer's bytes, laid out in one allocation of the exact size: an extent
  // written through a growing buffer is copied and its pages zeroed again.
  if (data.size() > 0xffffffffull) throw std::length_error("encoded blob too large");
  Writer tail;
  if (principal) encode_principal(tail, *principal);
  encode_classes(tail, classes);
  if (claim) {
    encode_claim(tail, *claim);
    encode_end(tail, time_left);
  }
  const auto& trailer = tail.data();
  Bytes out = std::move(into);
  out.clear();
  out.reserve(id.bytes.size() + 4 + data.size() + trailer.size());
  out.insert(out.end(), id.bytes.begin(), id.bytes.end());
  const auto length = static_cast<uint32_t>(data.size());
  for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(length >> shift));
  out.insert(out.end(), data.begin(), data.end());
  out.insert(out.end(), trailer.begin(), trailer.end());
  return out;
}

namespace {

// A blob's length, as Writer::bytes writes it.
void put_length(Bytes& out, uint64_t size) {
  if (size > 0xffffffffull) throw std::length_error("encoded blob too large");
  for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(size >> shift));
}

}  // namespace

Bytes encode_control_question(std::span<const ObjectId> ids, const std::optional<contract::PutClaim>& claim, std::chrono::milliseconds time_left) {
  auto out = encode_ids(ids);
  if (!claim) return out;
  Writer tail;
  encode_claim(tail, *claim);
  encode_end(tail, time_left);
  out.insert(out.end(), tail.data().begin(), tail.data().end());
  return out;
}

ControlQuestion decode_control_question(std::span<const uint8_t> payload) {
  const auto listed = 4 + static_cast<size_t>(Reader(payload).u32()) * 32;
  ControlQuestion out;
  if (payload.size() <= listed) {
    out.ids = decode_ids(payload);
    return out;
  }
  out.ids = decode_ids(payload.first(listed));
  Reader reader(payload.subspan(listed));
  if (reader.u8() != claim_mark) throw DecodeError("a question's ids are followed by something other than a put's claim");
  out.claim = decode_claim(reader);
  out.time_left = decode_end(reader);
  reader.finish();
  return out;
}

std::span<uint8_t> object_room(Bytes& payload, const ObjectId& id, uint64_t size) {
  payload.clear();
  payload.reserve(id.bytes.size() + 4 + size);
  payload.insert(payload.end(), id.bytes.begin(), id.bytes.end());
  put_length(payload, size);
  const auto start = payload.size();
  payload.resize(start + size);
  return std::span<uint8_t>(payload).subspan(start);
}

ObjectPayload decode_object(std::span<const uint8_t> payload) {
  Reader reader(payload);
  ObjectPayload out;
  out.id = read_id(reader);
  out.data = reader.bytes(max_object_bytes);
  decode_trailer(payload, reader, out);
  return out;
}

ObjectView decode_object_view(std::span<const uint8_t> payload) {
  Reader reader(payload);
  ObjectView out;
  out.id = read_id(reader);
  out.data = reader.view_bytes(max_object_bytes);
  decode_trailer(payload, reader, out);
  return out;
}

Bytes encode_bool(bool value) { return Bytes{static_cast<uint8_t>(value ? 1 : 0)}; }

bool decode_bool(std::span<const uint8_t> payload) {
  Reader reader(payload);
  const auto value = reader.u8();
  reader.finish();
  return value != 0;
}

Bytes encode_ids(std::span<const ObjectId> ids) {
  Writer writer;
  writer.u32(static_cast<uint32_t>(ids.size()));
  for (const auto& id : ids) writer.fixed(id.bytes);
  return writer.take();
}

std::vector<ObjectId> decode_ids(std::span<const uint8_t> payload, uint32_t maximum) {
  Reader reader(payload);
  const auto count = reader.u32();
  if (!count || count > maximum) throw DecodeError("invalid presence batch count");
  // The count is checked against what is there before anything is reserved.
  if (reader.remaining() != static_cast<size_t>(count) * 32) throw DecodeError("presence batch size does not match its count");
  std::vector<ObjectId> ids;
  ids.reserve(count);
  for (uint32_t i = 0; i < count; ++i) ids.push_back(read_id(reader));
  reader.finish();
  return ids;
}

Bytes encode_presence(const std::vector<bool>& present) {
  Writer writer;
  writer.u32(static_cast<uint32_t>(present.size()));
  for (const bool held : present) writer.u8(held ? 1 : 0);
  return writer.take();
}

std::vector<bool> decode_presence(std::span<const uint8_t> payload, size_t expected) {
  Reader reader(payload);
  if (reader.u32() != expected) throw DecodeError("presence reply count mismatch");
  std::vector<bool> out;
  out.reserve(expected);
  for (size_t i = 0; i < expected; ++i) out.push_back(reader.u8() != 0);
  reader.finish();
  return out;
}

Bytes encode_unkept(const UnkeptAnswer& answer) {
  Writer writer;
  writer.u32(static_cast<uint32_t>(answer.members.size()));
  for (const auto& member : answer.members) writer.fixed(member.bytes);
  writer.u32(static_cast<uint32_t>(answer.unkept.size()));
  for (const bool unkept : answer.unkept) writer.u8(unkept ? 1 : 0);
  return writer.take();
}

UnkeptAnswer decode_unkept(std::span<const uint8_t> payload, size_t expected) {
  Reader reader(payload);
  UnkeptAnswer out;
  const auto members = reader.u32();
  constexpr size_t id_size = sizeof(dannan::identity::NodeId{}.bytes);
  if (reader.remaining() / id_size < members) throw DecodeError("unkept reply names more members than it carries");
  for (uint32_t i = 0; i < members; ++i) {
    const dannan::identity::NodeId member{reader.fixed<id_size>()};
    if (!out.members.empty() && !(*out.members.rbegin() < member)) throw DecodeError("unkept reply members out of order");
    out.members.insert(out.members.end(), member);
  }
  if (reader.u32() != expected) throw DecodeError("unkept reply count mismatch");
  out.unkept.reserve(expected);
  for (size_t i = 0; i < expected; ++i) {
    const auto said = reader.u8();
    if (said > 1) throw DecodeError("unkept reply says neither yes nor no");
    out.unkept.push_back(said == 1);
  }
  reader.finish();
  return out;
}

Bytes encode_check(const CheckQuestion& question) {
  Writer writer;
  writer.u8(question.object_class == contract::RetentionClass::control ? 1 : 0);
  writer.u32(static_cast<uint32_t>(question.ids.size()));
  for (const auto& id : question.ids) writer.fixed(id.bytes);
  return writer.take();
}

CheckQuestion decode_check(std::span<const uint8_t> payload) {
  if (payload.empty() || payload.front() > 1) throw DecodeError("a check names no class of object");
  return {payload.front() ? contract::RetentionClass::control : contract::RetentionClass::data, decode_ids(payload.subspan(1), max_valid_batch)};
}

Bytes encode_validity(const std::vector<Validity>& answers) {
  Writer writer;
  writer.u32(static_cast<uint32_t>(answers.size()));
  for (const auto answer : answers) writer.u8(static_cast<uint8_t>(answer));
  return writer.take();
}

std::vector<Validity> decode_validity(std::span<const uint8_t> payload, size_t expected) {
  Reader reader(payload);
  if (reader.u32() != expected) throw DecodeError("validated presence reply count mismatch");
  std::vector<Validity> out;
  out.reserve(expected);
  for (size_t i = 0; i < expected; ++i) {
    const auto held = reader.u8();
    out.push_back(held == 1 ? Validity::intact : held == 0 ? Validity::absent : Validity::cannot_say);
  }
  reader.finish();
  return out;
}

Bytes encode_ticket(const DurabilityTicket& ticket) {
  Writer writer;
  encode(writer, ticket);
  return writer.take();
}

DurabilityTicket decode_ticket(std::span<const uint8_t> payload) {
  Reader reader(payload);
  const auto ticket = decode_durability_ticket(reader);
  reader.finish();
  return ticket;
}

Bytes encode_barrier(const BarrierRequest& request) {
  if (request.claim && request.probe.empty()) throw std::invalid_argument("a barrier's claim is for the objects it asks after, and it names none");
  Writer writer;
  encode(writer, request.ticket);
  if (!request.probe.empty()) {
    writer.u32(static_cast<uint32_t>(request.probe.size()));
    for (const auto& id : request.probe) writer.fixed(id.bytes);
    if (request.claim) {
      encode_claim(writer, *request.claim);
      encode_end(writer, request.time_left);
    }
  }
  return writer.take();
}

BarrierRequest decode_barrier(std::span<const uint8_t> payload) {
  Reader reader(payload);
  BarrierRequest out;
  out.ticket = decode_durability_ticket(reader);
  // An optional trailing id list turns a refusal into a probe; the claim its objects were put under follows it, with its end.
  if (reader.remaining()) {
    const auto count = reader.u32();
    if (count > max_barrier_probe) throw DecodeError("too many durability probe ids");
    if (reader.remaining() < static_cast<size_t>(count) * 32) throw DecodeError("durability probe size does not match its count");
    out.probe.reserve(count);
    for (uint32_t i = 0; i < count; ++i) out.probe.push_back(read_id(reader));
    if (reader.remaining()) {
      if (!count || reader.u8() != claim_mark) throw DecodeError("durability probe size does not match its count");
      out.claim = decode_claim(reader);
      out.time_left = decode_end(reader);
    }
  }
  reader.finish();
  return out;
}

Bytes encode_probe_answer(const BarrierProbeAnswer& answer) {
  Writer writer;
  writer.fixed(answer.epoch.bytes);
  writer.u32(static_cast<uint32_t>(answer.present.size()));
  for (const auto& [id, ticket] : answer.present) {
    writer.fixed(id.bytes);
    writer.u64(ticket.domain);
    writer.u64(ticket.generation);
    writer.u64(ticket.backend_instance);
  }
  return writer.take();
}

BarrierProbeAnswer decode_probe_answer(std::span<const uint8_t> payload) {
  Reader reader(payload);
  BarrierProbeAnswer out;
  out.epoch.bytes = reader.fixed<16>();
  const auto count = reader.u32();
  if (count > max_barrier_probe) throw DecodeError("too many reasserted ids");
  if (reader.remaining() != static_cast<size_t>(count) * (32 + 24)) throw DecodeError("reasserted ids do not match their count");
  out.present.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    const auto id = read_id(reader);
    DurabilityTicket ticket;
    ticket.epoch = out.epoch;
    ticket.domain = reader.u64();
    ticket.generation = reader.u64();
    ticket.backend_instance = reader.u64();
    out.present.emplace_back(id, ticket);
  }
  reader.finish();
  return out;
}

Bytes encode_retain(const RetainRequest& request) {
  Writer writer;
  writer.u8(static_cast<uint8_t>(request.object_class));
  writer.fixed(request.dot.origin.bytes);
  writer.u64(request.dot.sequence);
  writer.u32(static_cast<uint32_t>(request.ids.size()));
  for (const auto& id : request.ids) writer.fixed(id.bytes);
  if (request.principal) encode_principal(writer, *request.principal);
  encode_end(writer, request.time_left);
  return writer.take();
}

RetainRequest decode_retain(std::span<const uint8_t> payload) {
  Reader reader(payload);
  RetainRequest out;
  const auto raw_class = reader.u8();
  if (raw_class < static_cast<uint8_t>(contract::RetentionClass::data) || raw_class > static_cast<uint8_t>(contract::RetentionClass::control))
    throw DecodeError("invalid retention object class");
  out.object_class = static_cast<contract::RetentionClass>(raw_class);
  out.dot.origin.bytes = reader.fixed<16>();
  out.dot.sequence = reader.u64();
  const auto count = reader.u32();
  if (!count || count > max_retain_batch) throw DecodeError("invalid retention object count");
  if (reader.remaining() < static_cast<size_t>(count) * 32) throw DecodeError("retention batch size does not match its count");
  out.ids.reserve(count);
  for (uint32_t i = 0; i < count; ++i) out.ids.push_back(read_id(reader));
  if (reader.remaining() && payload[payload.size() - reader.remaining()] != end_mark) out.principal = decode_principal(reader);
  out.time_left = decode_end(reader);
  reader.finish();
  return out;
}

Bytes encode_remove(const RemoveRequest& request) {
  Writer writer;
  writer.u32(static_cast<uint32_t>(request.observed.size()));
  for (const auto& [node, sequence] : request.observed) {
    writer.fixed(node.bytes);
    writer.u64(sequence);
  }
  writer.u32(static_cast<uint32_t>(request.ids.size()));
  for (const auto& id : request.ids) writer.fixed(id.bytes);
  encode_principal(writer, request.writer);
  encode_end(writer, request.time_left);
  return writer.take();
}

RemoveRequest decode_remove(std::span<const uint8_t> payload) {
  Reader reader(payload);
  RemoveRequest out;
  const auto clocks = reader.u32();
  if (clocks > max_remove_clock) throw DecodeError("too many observed clock entries");
  for (uint32_t i = 0; i < clocks; ++i) {
    contract::NodeId node{reader.fixed<16>()};
    const auto sequence = reader.u64();
    if (node == contract::NodeId{} || !sequence || !out.observed.emplace(node, sequence).second) throw DecodeError("bad observed clock entry");
  }
  const auto count = reader.u32();
  if (!count || count > max_remove_batch) throw DecodeError("invalid remove object count");
  if (reader.remaining() < static_cast<size_t>(count) * 32) throw DecodeError("remove batch size does not match its count");
  out.ids.reserve(count);
  for (uint32_t i = 0; i < count; ++i) out.ids.push_back(read_id(reader));
  out.writer = decode_principal(reader);
  out.time_left = decode_end(reader);
  reader.finish();
  return out;
}

Bytes encode_removal(const ReplicaRemoval& removal) {
  Writer writer;
  writer.u8(removal.refused ? 1 : 0);
  if (removal.refused) {
    writer.u64(removal.scope_generation);
    writer.string(removal.why);
    return writer.take();
  }
  writer.u32(static_cast<uint32_t>(removal.objects.size()));
  for (const auto& object : removal.objects) {
    writer.fixed(object.id.bytes);
    writer.u8(static_cast<uint8_t>(object.state));
    writer.u16(static_cast<uint16_t>(std::min<size_t>(object.claims.size(), UINT16_MAX)));
    for (size_t i = 0; i < object.claims.size() && i < UINT16_MAX; ++i) {
      writer.fixed(object.claims[i].origin.bytes);
      writer.u64(object.claims[i].sequence);
    }
    writer.u16(static_cast<uint16_t>(std::min<size_t>(object.named.size(), UINT16_MAX)));
    for (size_t i = 0; i < object.named.size() && i < UINT16_MAX; ++i) {
      const auto& claim = object.named[i];
      writer.fixed(claim.space.bytes);
      writer.u8(static_cast<uint8_t>(claim.kind));
      writer.fixed(claim.author.bytes);
      writer.u64(claim.sequence);
    }
  }
  return writer.take();
}

ReplicaRemoval decode_removal(std::span<const uint8_t> payload) {
  Reader reader(payload);
  ReplicaRemoval out;
  const auto refused = reader.u8();
  if (refused > 1) throw DecodeError("invalid removal flag");
  if (refused) {
    out.refused = true;
    out.scope_generation = reader.u64();
    out.why = reader.string(4096);
    reader.finish();
    return out;
  }
  const auto count = reader.u32();
  if (count > max_remove_batch) throw DecodeError("too many removal answers");
  out.objects.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    RemovedObject object;
    object.id = read_id(reader);
    const auto state = reader.u8();
    if (state > static_cast<uint8_t>(RemoveState::kept_referenced)) throw DecodeError("invalid removal state");
    object.state = static_cast<RemoveState>(state);
    const auto claims = reader.u16();
    for (uint16_t c = 0; c < claims; ++c) {
      contract::RetentionDot dot;
      dot.origin.bytes = reader.fixed<16>();
      dot.sequence = reader.u64();
      object.claims.push_back(dot);
    }
    const auto named = reader.u16();
    for (uint16_t c = 0; c < named; ++c) {
      contract::NamedClaim claim;
      claim.space.bytes = reader.fixed<32>();
      const auto kind = reader.u8();
      if (kind != static_cast<uint8_t>(contract::ClaimKind::commit) && kind != static_cast<uint8_t>(contract::ClaimKind::put))
        throw DecodeError("invalid kind of a claim that names its space");
      claim.kind = static_cast<contract::ClaimKind>(kind);
      claim.author.bytes = reader.fixed<16>();
      claim.sequence = reader.u64();
      if (claim.space == contract::SpaceId{} || claim.author == contract::NodeId{} || !claim.sequence)
        throw DecodeError("a claim that names its space with no space, author or sequence");
      object.named.push_back(claim);
    }
    out.objects.push_back(std::move(object));
  }
  reader.finish();
  return out;
}

Bytes encode_offer_answers(const std::vector<OfferAnswer>& answers) {
  Writer writer;
  writer.u32(static_cast<uint32_t>(answers.size()));
  for (const auto answer : answers) writer.u8(static_cast<uint8_t>(answer));
  return writer.take();
}

std::vector<OfferAnswer> decode_offer_answers(std::span<const uint8_t> payload, size_t expected) {
  Reader reader(payload);
  if (reader.u32() != expected) throw DecodeError("offer reply count mismatch");
  std::vector<OfferAnswer> out;
  out.reserve(expected);
  for (size_t i = 0; i < expected; ++i) {
    const auto answer = reader.u8();
    if (answer > static_cast<uint8_t>(OfferAnswer::no_room)) throw DecodeError("invalid offer answer");
    out.push_back(static_cast<OfferAnswer>(answer));
  }
  reader.finish();
  return out;
}

Bytes encode_fetched(const std::vector<FetchedObject>& objects) {
  Writer writer;
  writer.u32(static_cast<uint32_t>(objects.size()));
  for (const auto& object : objects) {
    const bool classed = object.as == Fetched::sent && object.classes && says_classes(*object.classes);
    writer.u8(static_cast<uint8_t>(classed ? Fetched::sent_classed : object.as));
    if (object.as == Fetched::sent) writer.bytes(object.data);
    if (classed) encode_classes(writer, *object.classes);
  }
  return writer.take();
}

void fetched_count(Bytes& payload, uint32_t count) {
  for (int shift = 24; shift >= 0; shift -= 8) payload.push_back(static_cast<uint8_t>(count >> shift));
}

void fetched_answer(Bytes& payload, Fetched as) { payload.push_back(static_cast<uint8_t>(as)); }

std::span<uint8_t> fetched_room(Bytes& payload, size_t mark, uint64_t size) {
  if (mark > payload.size()) throw std::logic_error("fetch reply mark past its end");
  payload.resize(mark);
  fetched_answer(payload, Fetched::sent);
  put_length(payload, size);
  const auto start = payload.size();
  payload.resize(start + size);
  return std::span<uint8_t>(payload).subspan(start);
}

void fetched_classes(Bytes& payload, size_t mark, const ledger::PutClasses& classes) {
  if (mark >= payload.size()) throw std::logic_error("fetch reply mark past its end");
  if (!says_classes(classes)) return;
  append_classes(payload, classes);
  payload[mark] = static_cast<uint8_t>(Fetched::sent_classed);
}

std::vector<FetchedObject> decode_fetched(std::span<const uint8_t> payload, size_t expected) {
  std::vector<FetchedObject> out;
  out.reserve(expected);
  for (const auto& view : decode_fetched_view(payload, expected)) out.push_back({view.as, Bytes(view.data.begin(), view.data.end()), view.classes});
  return out;
}

std::vector<FetchedView> decode_fetched_view(std::span<const uint8_t> payload, size_t expected) {
  Reader reader(payload);
  if (reader.u32() != expected) throw DecodeError("fetch reply count mismatch");
  std::vector<FetchedView> out;
  out.reserve(expected);
  for (size_t i = 0; i < expected; ++i) {
    const auto as = reader.u8();
    if (as > static_cast<uint8_t>(Fetched::sent_classed)) throw DecodeError("invalid fetch answer");
    const bool classed = as == static_cast<uint8_t>(Fetched::sent_classed);
    FetchedView object;
    object.as = classed ? Fetched::sent : static_cast<Fetched>(as);
    if (object.as == Fetched::sent) object.data = reader.view_bytes(max_object_bytes);
    if (classed) {
      if (reader.u8() != classes_mark) throw DecodeError("fetched object without its classes");
      object.classes = decode_classes(reader);
    }
    out.push_back(std::move(object));
  }
  reader.finish();
  return out;
}

namespace {

// One object's claims: u32 n, then (origin 16, u64 sequence) x n.
void put_dots(Writer& writer, const std::vector<contract::RetentionDot>& dots) {
  writer.u32(static_cast<uint32_t>(dots.size()));
  for (const auto& dot : dots) {
    writer.fixed(dot.origin.bytes);
    writer.u64(dot.sequence);
  }
}

std::vector<contract::RetentionDot> read_dots(Reader& reader) {
  constexpr size_t dot_bytes = 24;
  const size_t count = reader.u32();
  if (count > reader.remaining() / dot_bytes) throw DecodeError("claims reply shorter than its counts");
  std::vector<contract::RetentionDot> dots(count);
  for (auto& dot : dots) {
    dot.origin.bytes = reader.fixed<16>();
    dot.sequence = reader.u64();
    if (dot.origin == dannan::identity::NodeId{} || !dot.sequence) throw DecodeError("invalid claim in a claims reply");
  }
  return dots;
}

}  // namespace

Bytes encode_claims(const std::vector<std::vector<contract::RetentionDot>>& claims) {
  Writer writer;
  writer.u32(static_cast<uint32_t>(claims.size()));
  for (const auto& dots : claims) put_dots(writer, dots);
  return writer.take();
}

std::vector<std::vector<contract::RetentionDot>> decode_claims(std::span<const uint8_t> payload, size_t asked) {
  Reader reader(payload);
  const size_t answered = reader.u32();
  if (!answered || answered > asked) throw DecodeError("claims reply count mismatch");
  std::vector<std::vector<contract::RetentionDot>> out(answered);
  for (auto& dots : out) dots = read_dots(reader);
  reader.finish();
  return out;
}

Bytes encode_control_object(const ObjectId& id, std::span<const uint8_t> data, const std::vector<contract::RetentionDot>& claims) {
  Writer tail;
  put_dots(tail, claims);
  // Laid out in one allocation, as encode_object is.
  Bytes out;
  out.reserve(id.bytes.size() + 4 + data.size() + tail.data().size());
  out.insert(out.end(), id.bytes.begin(), id.bytes.end());
  put_length(out, data.size());
  out.insert(out.end(), data.begin(), data.end());
  out.insert(out.end(), tail.data().begin(), tail.data().end());
  return out;
}

ControlObject decode_control_object(std::span<const uint8_t> payload) {
  Reader reader(payload);
  ControlObject out;
  out.id = read_id(reader);
  out.data = reader.bytes(max_object_bytes);
  if (!reader.remaining()) throw DecodeError("the reply does not say the sender's claims: its form is older than this node's");
  out.claims = read_dots(reader);
  reader.finish();
  return out;
}

namespace {

// Why a repeat is not one, or nothing: the same rules for the node that sends it and the one that reads it.
const char* repeat_fault(const RepeatRequest& request) {
  if (request.object_class != contract::RetentionClass::data && request.object_class != contract::RetentionClass::control)
    return "invalid object class in a repeated claim";
  if (!sayable(request.time_left)) return "a repeated claim with no time left, or more than it can say";
  if (request.claims.empty()) return "a repeat of no claims";
  size_t ids = 0;
  bool one_object = true;
  for (const auto& claim : request.claims) {
    if (claim.space && *claim.space == contract::SpaceId{}) return "a repeated claim that names the zero space";
    if (claim.dot.origin == contract::NodeId{} || !claim.dot.sequence) return "a repeated claim with no origin or sequence";
    if (claim.ids.empty()) return "a repeated claim on no object";
    ids += claim.ids.size();
    if (ids > max_repeat_batch) return "too many objects in one repeat";
    if (claim.ids.size() != 1 || claim.ids.front() != request.claims.front().ids.front()) one_object = false;
  }
  if (request.data && !one_object) return "bytes with claims that are not all on one object";
  if (request.data && request.data->size() > max_object_bytes) return "a repeated object larger than an object may be";
  if (request.classes && !request.data) return "object classes with no object";
  return nullptr;
}

}  // namespace

Bytes encode_repeat(const RepeatRequest& request, Bytes into) {
  if (const auto* fault = repeat_fault(request)) throw std::invalid_argument(fault);
  Writer head;
  head.u8(static_cast<uint8_t>(request.object_class));
  head.u32(static_cast<uint32_t>(request.time_left.count()));
  head.u32(static_cast<uint32_t>(request.claims.size()));
  for (const auto& claim : request.claims) {
    head.u8(claim.space ? 1 : 0);
    if (claim.space) head.fixed(claim.space->bytes);
    head.fixed(claim.dot.origin.bytes);
    head.u64(claim.dot.sequence);
    head.u32(static_cast<uint32_t>(claim.ids.size()));
    for (const auto& id : claim.ids) head.fixed(id.bytes);
  }
  head.u8(request.data ? 1 : 0);
  Writer tail;
  if (request.principal) encode_principal(tail, *request.principal);
  if (request.classes) encode_classes(tail, *request.classes);
  // Laid out in one allocation, as encode_object is.
  Bytes out = std::move(into);
  out.clear();
  out.reserve(head.data().size() + (request.data ? 4 + request.data->size() : 0) + tail.data().size());
  out.insert(out.end(), head.data().begin(), head.data().end());
  if (request.data) {
    put_length(out, request.data->size());
    out.insert(out.end(), request.data->begin(), request.data->end());
  }
  out.insert(out.end(), tail.data().begin(), tail.data().end());
  return out;
}

RepeatRequest decode_repeat(std::span<const uint8_t> payload) {
  // The least a claim takes: no space, its dot, a count and one id.
  constexpr size_t least_claim = 1 + 16 + 8 + 4 + 32;
  Reader reader(payload);
  RepeatRequest out;
  out.object_class = static_cast<contract::RetentionClass>(reader.u8());
  out.time_left = std::chrono::milliseconds(reader.u32());
  const size_t count = reader.u32();
  if (count > max_repeat_batch || count > reader.remaining() / least_claim) throw DecodeError("a repeat shorter than its count of claims");
  out.claims.resize(count);
  size_t ids = 0;
  for (auto& claim : out.claims) {
    const auto named = reader.u8();
    if (named > 1) throw DecodeError("invalid space mark in a repeated claim");
    if (named) claim.space.emplace().bytes = reader.fixed<32>();
    claim.dot.origin.bytes = reader.fixed<16>();
    claim.dot.sequence = reader.u64();
    const size_t claimed = reader.u32();
    ids += claimed;
    if (ids > max_repeat_batch || claimed > reader.remaining() / 32) throw DecodeError("a repeated claim shorter than its count of objects");
    claim.ids.reserve(claimed);
    for (size_t i = 0; i < claimed; ++i) claim.ids.push_back(read_id(reader));
  }
  const auto carries = reader.u8();
  if (carries > 1) throw DecodeError("invalid object mark in a repeat");
  if (carries) out.data = reader.view_bytes(max_object_bytes);
  const auto next = [&] { return payload[payload.size() - reader.remaining()]; };
  if (reader.remaining() && next() != classes_mark) out.principal = decode_principal(reader);
  if (reader.remaining()) {
    if (reader.u8() != classes_mark) throw DecodeError("more after a repeat than it may carry");
    out.classes = decode_classes(reader);
  }
  reader.finish();
  if (const auto* fault = repeat_fault(out)) throw DecodeError(fault);
  return out;
}

Bytes encode_repeated(const std::vector<Repeated>& answers) {
  Writer writer;
  writer.u32(static_cast<uint32_t>(answers.size()));
  for (const auto answer : answers) writer.u8(static_cast<uint8_t>(answer));
  return writer.take();
}

std::vector<Repeated> decode_repeated(std::span<const uint8_t> payload, size_t expected) {
  Reader reader(payload);
  if (reader.u32() != expected || reader.remaining() != expected) throw DecodeError("a repeat's reply does not match what was asked");
  std::vector<Repeated> out;
  out.reserve(expected);
  for (size_t i = 0; i < expected; ++i) {
    const auto answer = reader.u8();
    if (answer < static_cast<uint8_t>(Repeated::stands) || answer > static_cast<uint8_t>(Repeated::unchecked))
      throw DecodeError("a repeat's reply says nothing this node knows");
    out.push_back(static_cast<Repeated>(answer));
  }
  reader.finish();
  return out;
}

}  // namespace dagda::store::message
