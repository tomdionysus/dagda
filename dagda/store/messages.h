//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "dagda/contract/claim_store.h"
#include "dagda/export.h"
#include "dagda/ledger/held_ledger.h"
#include "dagda/store/durability_ticket.h"
#include "dagda/store/object_id.h"
#include "dagda/store/remove.h"
#include "dannan/context.h"
#include "dannan/contract/scope.h"
#include "dannan/net/codec.h"
#include "dannan/net/routes.h"

// The store's messages on Dannan (requirements 4.2, S30). Each type is Dagda's
// own, registered by its name, "dagda/<message>", which is what the type is:
// Dannan works its 64-bit number out from the name (wire version 4), so no
// block of numbers is agreed with anyone. Dannan's framing, lanes and refusals
// carry them, and the payloads are protocol 23's byte for byte: its framing,
// handshake and numbers are gone (the maintainer, 2026-11-04), only the
// payload bytes are kept. Refusals are Dannan's error replies; a reply of
// nothing more than "done" is Dannan's ok.
namespace dagda::store::message {

using dannan::net::MessageType;

// Requests. DATA lane: get_object, put_object, put_object_deferred,
// object_durability_barrier and durability_covered; CONTROL lane: the rest.
inline constexpr MessageType have_object = dannan::net::message_type("dagda/have_object");
inline constexpr MessageType get_object = dannan::net::message_type("dagda/get_object");
// get_object's 404 says in its code whether the node that has no copy holds a claim on the
// object: this, or "not_found". The status alone is the answer, so a peer that reads only it
// is not misled.
inline constexpr const char* not_found_claimed = "not_found_claimed";
inline constexpr MessageType put_object = dannan::net::message_type("dagda/put_object");
inline constexpr MessageType delete_object = dannan::net::message_type("dagda/delete_object");
inline constexpr MessageType get_control_object = dannan::net::message_type("dagda/get_control_object");
inline constexpr MessageType put_control_object = dannan::net::message_type("dagda/put_control_object");
inline constexpr MessageType put_object_deferred = dannan::net::message_type("dagda/put_object_deferred");
inline constexpr MessageType object_durability_barrier = dannan::net::message_type("dagda/object_durability_barrier");
inline constexpr MessageType retain_objects = dannan::net::message_type("dagda/retain_objects");
inline constexpr MessageType have_objects = dannan::net::message_type("dagda/have_objects");
inline constexpr MessageType have_control_objects = dannan::net::message_type("dagda/have_control_objects");
inline constexpr MessageType have_valid_objects = dannan::net::message_type("dagda/have_valid_objects");
// A question to the peer's held trie (ledger/trie_diff.h's encodings).
inline constexpr MessageType trie_diff = dannan::net::message_type("dagda/trie_diff");
// Dagda's own, not one of protocol 23's: whether a durability ticket's
// generation is durable now, answered without waiting (a ticket's status, as
// object_durability_barrier is its wait). The request is a ticket in its
// protocol-23 form; the reply a bool_reply.
inline constexpr MessageType durability_covered = dannan::net::message_type("dagda/durability_covered");
// The instant delete (remove.h): the caller's observed clock, the ids and
// the writer; the reply is remove_objects_reply.
inline constexpr MessageType remove_objects = dannan::net::message_type("dagda/remove_objects");
inline constexpr MessageType remove_objects_reply = dannan::net::message_type("dagda/remove_objects_reply");
// Repair's offer (the repair redesign, stage 3): the ids a holder is about to
// send this node, asked before any byte moves; the reply says of each whether
// it is wanted. Not a probe: repair still finds its work by diff alone.
inline constexpr MessageType offer_objects = dannan::net::message_type("dagda/offer_objects");
inline constexpr MessageType offer_objects_reply = dannan::net::message_type("dagda/offer_objects_reply");
// Repair's fetch of many (the repair redesign, stage 4): the ids a puller wants from one
// holder; the reply carries as many as an extent holds, in order, and says of each of
// the rest why not. DATA lane.
inline constexpr MessageType get_objects = dannan::net::message_type("dagda/get_objects");
inline constexpr MessageType get_objects_reply = dannan::net::message_type("dagda/get_objects_reply");
// Which claims the peer holds on DATA objects: a node that stores a copy it fetched takes the claims
// of the node that sent it.
inline constexpr MessageType object_claims = dannan::net::message_type("dagda/object_claims");
inline constexpr MessageType object_claims_reply = dannan::net::message_type("dagda/object_claims_reply");
// Whether the peer keeps nothing of some CONTROL objects: asked of every member before one of them
// goes sooner than the grace (unkept.h).
inline constexpr MessageType unkept_objects = dannan::net::message_type("dagda/unkept_objects");
inline constexpr MessageType unkept_objects_reply = dannan::net::message_type("dagda/unkept_objects_reply");
// A claim made before, made again on a member that may not have it: judged there, under the object's own
// lock, against what that member knows has ended. Two types with one form, since an object's bytes go
// by its class's lane: repeat_object carries one DATA object with its claims, repeat_claims the rest.
inline constexpr MessageType repeat_claims = dannan::net::message_type("dagda/repeat_claims");
inline constexpr MessageType repeat_object = dannan::net::message_type("dagda/repeat_object");
inline constexpr MessageType repeat_reply = dannan::net::message_type("dagda/repeat_reply");
// Whether the peer has copies of some objects, of either class, that open: the operator's check
// (heads/head_check.h). Answered by a read that changes nothing there, where have_valid_objects may tidy.
inline constexpr MessageType check_objects = dannan::net::message_type("dagda/check_objects");
inline constexpr MessageType check_objects_reply = dannan::net::message_type("dagda/check_objects_reply");

// Replies.
inline constexpr MessageType bool_reply = dannan::net::message_type("dagda/bool_reply");
inline constexpr MessageType object_reply = dannan::net::message_type("dagda/object_reply");
inline constexpr MessageType control_object_reply = dannan::net::message_type("dagda/control_object_reply");
inline constexpr MessageType have_objects_reply = dannan::net::message_type("dagda/have_objects_reply");
inline constexpr MessageType have_control_objects_reply = dannan::net::message_type("dagda/have_control_objects_reply");
inline constexpr MessageType have_valid_objects_reply = dannan::net::message_type("dagda/have_valid_objects_reply");
inline constexpr MessageType trie_diff_reply = dannan::net::message_type("dagda/trie_diff_reply");

// Bounds every handler checks, Macha's (storage_server.cpp, net.hpp).
inline constexpr size_t max_object_bytes = 128ULL * 1024 * 1024;
inline constexpr uint32_t max_presence_batch = 200000;
inline constexpr uint32_t max_barrier_probe = 4096;
inline constexpr uint32_t max_retain_batch = 1000000;
// Each id of have_valid_objects is a full read on the peer, so a request is
// bounded to one handler-sized job (Macha's have_valid_objects_max).
inline constexpr uint32_t max_valid_batch = 16;
// The ids one remove_objects carries; a larger delete is sent in parts.
inline constexpr uint32_t max_remove_batch = 4096;
// The authors the clock of one remove_objects names: any clock a head carries
// (heads/record.cpp's bound), since the delete is judged by the whole of it.
inline constexpr uint32_t max_remove_clock = 65536;
// The ids one offer_objects carries, and one get_objects.
inline constexpr uint32_t max_offer_batch = 4096;
inline constexpr uint32_t max_fetch_batch = max_offer_batch;
// The dots one object_claims_reply carries, unless the first object alone has more.
inline constexpr size_t max_claims_reply = 65536;
// The ids one unkept_objects carries.
inline constexpr uint32_t max_unkept_batch = 256;
// The ids one repeat_claims carries, counted over all its claims.
inline constexpr uint32_t max_repeat_batch = 65536;

/// Registers every store type's wire rules (not their handlers) on `routes`,
/// each by its name. Before the node starts: Dannan refuses registration after.
/// Throws as Routes::add does.
DAGDA_EXPORT void register_types(dannan::Routes& routes);

/// have_object, get_object, get_control_object, delete_object: the id.
DAGDA_EXPORT Bytes encode_id(const ObjectId& id);
DAGDA_EXPORT ObjectId decode_id(std::span<const uint8_t> payload);

/// Who a write or a claim is for and under what prefix (dannan/contract/
/// scope.h), as put_object, put_object_deferred and retain_objects carry it
/// to the storing replicas (the maintainer, 2026-11-04 evening): appended after
/// protocol 23's fields, whose bytes stay, as u8 kind, the id as a string,
/// the prefix as a string. A payload without it is the sending node's own
/// write under the domain's name, which is what every protocol 23 payload
/// was.
struct DAGDA_EXPORT WritePrincipal {
  /// Who it is for.
  dannan::contract::Principal principal;
  /// Under what prefix.
  std::string prefix;
  /// Equal when both are.
  bool operator==(const WritePrincipal&) const = default;
};
DAGDA_EXPORT void encode_principal(dannan::net::Writer& writer, const WritePrincipal& principal);
/// Throws dannan::net::DecodeError for a kind out of range.
DAGDA_EXPORT WritePrincipal decode_principal(dannan::net::Reader& reader);

/// What an object's payload says of its classes, after the principal when there is one: the byte
/// 0xff (no principal's kind), then a byte of flags (1 of unknown class, 2 of its stored kind's, 4 said
/// by a holder rather than a writer), a count and the names as strings, in order. An object of its stored
/// kind's class alone says nothing and its payload is what it always was. True when `classes` is said.
DAGDA_EXPORT bool says_classes(const ledger::PutClasses& classes);
/// Appends that to a payload built in place (object_room), or nothing when nothing is said. Throws
/// std::invalid_argument, appending nothing, for more or longer names than a record keeps.
DAGDA_EXPORT void append_classes(Bytes& payload, const ledger::PutClasses& classes);

/// put_object, put_object_deferred, put_control_object, object_reply:
/// the id, then the bytes as a blob; for the two puts,
/// the principal when given; for the two puts and object_reply, the classes when said; for the three
/// puts, the claim when there is one: the byte 0xfe (no principal's kind), the space, the author, and
/// the number as a u64, none of them zero; then its end: the byte 0xfd and the milliseconds the sender
/// still waits as a u32, not zero. A claim with no end is refused.
struct DAGDA_EXPORT ObjectPayload {
  /// The object.
  ObjectId id{};
  /// Its bytes.
  Bytes data;
  /// Who it is written for, when the sender named one.
  std::optional<WritePrincipal> principal;
  /// The classes said; nothing when it is of its stored kind's alone.
  std::optional<ledger::PutClasses> classes = std::nullopt;
  /// The claim it is put under; nothing for bytes no space's head will name.
  std::optional<contract::PutClaim> claim = std::nullopt;
  /// How long the sender still waits, from when it wrote this: past it the peer makes no claim and says
  /// so (408 too_late). Said only with a claim.
  std::chrono::milliseconds time_left{0};
};
/// The most append_classes adds: the mark, the flags, the count and as many of the longest names as a record keeps.
inline constexpr size_t classes_overhead = 1 + 1 + 4 + ledger::HeldLedger::max_classes * (4 + ledger::HeldLedger::max_class_name);
/// What a put's claim adds: its mark, the space, the author and the number, then the end's mark and time.
inline constexpr size_t claim_overhead = 1 + 32 + 16 + 8 + 1 + 4;
/// The most encode_object adds to an object's bytes: the id, the length, a principal
/// of the longest id and prefix decode_principal takes, the classes and the claim. A buffer this much
/// larger than the object is never grown.
inline constexpr size_t object_overhead = 32 + 4 + 1 + (4 + 4096) + (4 + 4096) + classes_overhead + claim_overhead;
/// Written into `into` (its bytes replaced, its capacity kept): a buffer taken from the node's
/// transfer pool (Context::buffers), which Dannan gives back once the message is written. Throws
/// std::invalid_argument for a claim with no space, author or number, or with no `time_left`, which is
/// how long the sender still waits and is said only with a claim.
DAGDA_EXPORT Bytes encode_object(const ObjectId& id, std::span<const uint8_t> data, const std::optional<WritePrincipal>& principal = std::nullopt,
                                 Bytes into = {}, const ledger::PutClasses& classes = {}, const std::optional<contract::PutClaim>& claim = std::nullopt,
                                 std::chrono::milliseconds time_left = {});
/// Throws dannan::net::DecodeError past max_object_bytes, and for a claim with no end.
DAGDA_EXPORT ObjectPayload decode_object(std::span<const uint8_t> payload);
/// The same, the bytes borrowed from `payload` rather than copied: an extent received is
/// stored from the message that carried it, never from a second buffer of its size.
struct DAGDA_EXPORT ObjectView {
  /// The object.
  ObjectId id{};
  /// Its bytes, in the payload decoded.
  std::span<const uint8_t> data;
  /// Who it is written for, when the sender named one.
  std::optional<WritePrincipal> principal;
  /// The classes said; nothing when it is of its stored kind's alone.
  std::optional<ledger::PutClasses> classes = std::nullopt;
  /// The claim it is put under; nothing for bytes no space's head will name.
  std::optional<contract::PutClaim> claim = std::nullopt;
  /// How long the sender still waits, from when it wrote this: past it the peer makes no claim and says
  /// so (408 too_late). Said only with a claim.
  std::chrono::milliseconds time_left{0};
};
DAGDA_EXPORT ObjectView decode_object_view(std::span<const uint8_t> payload);
/// object_reply laid out for its bytes to be read straight into it: `payload` is
/// made the id and the length with room for `size` bytes, and the room is
/// returned for the caller to fill. Filled, it is encode_object(id, data).
DAGDA_EXPORT std::span<uint8_t> object_room(Bytes& payload, const ObjectId& id, uint64_t size);

/// bool_reply: one byte, 0 or 1.
DAGDA_EXPORT Bytes encode_bool(bool value);
DAGDA_EXPORT bool decode_bool(std::span<const uint8_t> payload);

/// have_objects, have_control_objects: u32 count, then the ids. Throws
/// dannan::net::DecodeError for none or more than `maximum`.
DAGDA_EXPORT Bytes encode_ids(std::span<const ObjectId> ids);
DAGDA_EXPORT std::vector<ObjectId> decode_ids(std::span<const uint8_t> payload, uint32_t maximum = max_presence_batch);

/// have_control_objects from an offer made for a put: the ids, and the claim the peer makes on every
/// one of them, held there or not, before it answers which it holds.
struct DAGDA_EXPORT ControlQuestion {
  /// The objects asked about.
  std::vector<ObjectId> ids;
  /// The put they are for; nothing when the question is only whether they are held.
  std::optional<contract::PutClaim> claim = std::nullopt;
  /// How long the sender still waits, from when it wrote this: past it the peer makes no claim and says
  /// so (408 too_late). Said only with a claim.
  std::chrono::milliseconds time_left{0};
};
/// As encode_ids, then the claim and its end as encode_object says them; with none, encode_ids(ids)
/// exactly. Throws std::invalid_argument for a claim with no space, author or number, or no time left.
DAGDA_EXPORT Bytes encode_control_question(std::span<const ObjectId> ids, const std::optional<contract::PutClaim>& claim = std::nullopt,
                                           std::chrono::milliseconds time_left = {});
/// Throws dannan::net::DecodeError as decode_ids does, and for a claim that is not whole or has no end.
DAGDA_EXPORT ControlQuestion decode_control_question(std::span<const uint8_t> payload);

/// have_objects_reply, have_control_objects_reply: u32 count, then a byte
/// each. Throws dannan::net::DecodeError unless it answers `expected` ids.
DAGDA_EXPORT Bytes encode_presence(const std::vector<bool>& present);
DAGDA_EXPORT std::vector<bool> decode_presence(std::span<const uint8_t> payload, size_t expected);

/// unkept_objects_reply: u32 count and the members the answering node counts, in id order, then u32
/// count and a byte for each id asked: 1 when nothing on that node keeps the object. The request is
/// encode_ids, at most max_unkept_batch.
struct DAGDA_EXPORT UnkeptAnswer {
  /// The members the answering node counts, itself among them.
  std::set<dannan::identity::NodeId> members;
  /// For each id asked, in order: whether nothing there keeps it.
  std::vector<bool> unkept;
  /// Equal when both are.
  bool operator==(const UnkeptAnswer&) const = default;
};
DAGDA_EXPORT Bytes encode_unkept(const UnkeptAnswer& answer);
/// Throws dannan::net::DecodeError for members out of order, a byte past 1, or an answer of other
/// than `expected` ids.
DAGDA_EXPORT UnkeptAnswer decode_unkept(std::span<const uint8_t> payload, size_t expected);

/// have_valid_objects_reply: u32 count, then a byte each: 1 held and read
/// back intact, 0 not held, 2 cannot say now. Any other byte reads as
/// cannot say, as Macha reads it. Throws dannan::net::DecodeError unless it
/// answers `expected` ids. The request is encode_ids, at most max_valid_batch.
enum class Validity : uint8_t { absent = 0, intact = 1, cannot_say = 2 };
DAGDA_EXPORT Bytes encode_validity(const std::vector<Validity>& answers);
DAGDA_EXPORT std::vector<Validity> decode_validity(std::span<const uint8_t> payload, size_t expected);

/// check_objects: a byte for the class, 0 DATA, 1 CONTROL, then as encode_ids, at most max_valid_batch.
/// The reply, check_objects_reply, is encode_validity.
struct DAGDA_EXPORT CheckQuestion {
  /// The class of every one of them.
  contract::RetentionClass object_class = contract::RetentionClass::data;
  /// The objects asked about.
  std::vector<ObjectId> ids;
  /// Equal when both are.
  bool operator==(const CheckQuestion&) const = default;
};
/// The question's bytes.
DAGDA_EXPORT Bytes encode_check(const CheckQuestion& question);
/// Throws dannan::net::DecodeError for a class that is neither, no ids, or more than max_valid_batch.
DAGDA_EXPORT CheckQuestion decode_check(std::span<const uint8_t> payload);

/// put_object_deferred's reply: the ticket. durability_covered's request is
/// the same bytes.
DAGDA_EXPORT Bytes encode_ticket(const DurabilityTicket& ticket);
DAGDA_EXPORT DurabilityTicket decode_ticket(std::span<const uint8_t> payload);

/// object_durability_barrier: the ticket, then, to ask again after the
/// peer's process changed, u32 count and the ids (at most max_barrier_probe),
/// then, when they were put under a claim, that claim and its end as encode_object says them.
struct DAGDA_EXPORT BarrierRequest {
  /// What the barrier is to cover.
  DurabilityTicket ticket;
  /// The objects to look for afresh; empty for a first ask.
  std::vector<ObjectId> probe;
  /// The claim every one of them was put under, which the peer makes again, durably, before it says it
  /// holds one: a restart can keep the bytes and lose the claim. Nothing for objects put under none.
  std::optional<contract::PutClaim> claim = std::nullopt;
  /// How long the sender still waits, from when it wrote this: past it the peer makes no claim and says
  /// so (408 too_late). Said only with a claim.
  std::chrono::milliseconds time_left{0};
};
/// With no claim the bytes are what they were before a probe could carry one. Throws
/// std::invalid_argument for a claim with no ids, with no space, author or number, or no time left.
DAGDA_EXPORT Bytes encode_barrier(const BarrierRequest& request);
/// Throws dannan::net::DecodeError for too many ids, fewer than the count, a claim with no ids, one
/// that is not whole or one with no end, and anything after it.
DAGDA_EXPORT BarrierRequest decode_barrier(std::span<const uint8_t> payload);

/// The reply to a probe: the peer's current epoch, u32 count, then each id it
/// holds with its fresh domain, generation and backend instance.
struct DAGDA_EXPORT BarrierProbeAnswer {
  /// The peer's process, new at each start.
  dannan::identity::NodeId epoch;
  /// The objects it holds, each with a ticket of now.
  std::vector<std::pair<ObjectId, DurabilityTicket>> present;
};
DAGDA_EXPORT Bytes encode_probe_answer(const BarrierProbeAnswer& answer);
/// Each ticket carries the answer's epoch.
DAGDA_EXPORT BarrierProbeAnswer decode_probe_answer(std::span<const uint8_t> payload);

/// retain_objects: u8 class, the dot's origin (16) and sequence (u64), u32
/// count, then the ids; then the principal when given; then the end, as encode_object says one.
struct DAGDA_EXPORT RetainRequest {
  /// DATA or CONTROL.
  contract::RetentionClass object_class = contract::RetentionClass::data;
  /// The claim's dot, one for them all.
  contract::RetentionDot dot;
  /// The objects claimed.
  std::vector<ObjectId> ids;
  /// Who they are claimed for, when the sender named one.
  std::optional<WritePrincipal> principal;
  /// How long the sender still waits, from when it wrote this: past it the peer claims nothing more and
  /// says so (408 too_late).
  std::chrono::milliseconds time_left{0};
};
/// Throws std::invalid_argument for no time left, or more than a u32 of milliseconds holds.
DAGDA_EXPORT Bytes encode_retain(const RetainRequest& request);
/// Throws dannan::net::DecodeError for a class out of range, no ids or
/// more than max_retain_batch, or no end.
DAGDA_EXPORT RetainRequest decode_retain(std::span<const uint8_t> payload);

/// remove_objects: u32 n, then (node 16, u64 sequence) x n, the caller's
/// observed clock as the claims' release frame carries it; u32 count and the
/// ids; the writer (always present); the end, as encode_object says one.
struct DAGDA_EXPORT RemoveRequest {
  /// The claims the caller has seen, which are those removed.
  contract::RetentionClock observed;
  /// The objects.
  std::vector<ObjectId> ids;
  /// Who asks.
  WritePrincipal writer;
  /// How long the sender still waits, from when it wrote this: past it the peer removes nothing more
  /// and says so (408 too_late).
  std::chrono::milliseconds time_left{0};
};
/// Throws std::invalid_argument for no time left, or more than a u32 of milliseconds holds.
DAGDA_EXPORT Bytes encode_remove(const RemoveRequest& request);
/// Throws dannan::net::DecodeError for a clock entry with no node or
/// sequence, a repeated node, no ids or more than max_remove_batch, or no end.
DAGDA_EXPORT RemoveRequest decode_remove(std::span<const uint8_t> payload);

/// remove_objects_reply: u8 refused; refused, u64 scope generation and the
/// reason as a string; otherwise u32 count, then per object the id, u8 state
/// (RemoveState), u16 n and the remaining claims that name no space (origin 16,
/// u64 sequence) x n, then u16 m and those that name theirs (space 32, u8 kind,
/// author 16, u64 sequence) x m.
DAGDA_EXPORT Bytes encode_removal(const ReplicaRemoval& removal);
/// Throws dannan::net::DecodeError for a state or a claim's kind out of range, a
/// claim naming its space that is not whole, or past the bounds.
DAGDA_EXPORT ReplicaRemoval decode_removal(std::span<const uint8_t> payload);

/// offer_objects: encode_ids, at most max_offer_batch. offer_objects_reply: u32
/// count, then a byte each: what the receiver says of the copy offered.
enum class OfferAnswer : uint8_t {
  /// Send it: the receiver has said it wants it from this sender, and will not
  /// fetch it meanwhile.
  wanted = 0,
  /// It holds a copy already: the sender counts it a keeper.
  held = 1,
  /// Its own repair is fetching it, or another sender has been told it is
  /// wanted: nothing is sent, and the sender asks again later.
  fetching = 2,
  /// It could not store it: no disk online, or no room for an extent.
  no_room = 3,
};
DAGDA_EXPORT Bytes encode_offer_answers(const std::vector<OfferAnswer>& answers);
/// Throws dannan::net::DecodeError unless it answers `expected` ids, each with
/// one of the four answers.
DAGDA_EXPORT std::vector<OfferAnswer> decode_offer_answers(std::span<const uint8_t> payload, size_t expected);

/// get_objects: encode_ids, at most max_fetch_batch. get_objects_reply: u32 count, then
/// for each id asked, in order, a byte saying what became of it and, for one sent, its
/// bytes as a blob. The holder sends in order until the next would take the reply past
/// an extent, and always sends the first it holds.
enum class Fetched : uint8_t {
  sent = 0,
  /// Not held, with every disk online: this holder will not have it.
  absent = 1,
  /// Not on the disks online, or not readable now: ask again later.
  unavailable = 2,
  /// Past the reply's extent: ask again.
  left = 3,
  /// Sent, and its classes after its bytes (append_classes): one not of its stored kind's alone.
  sent_classed = 4,
};
/// One id's part of the reply.
struct DAGDA_EXPORT FetchedObject {
  /// What became of it.
  Fetched as = Fetched::left;
  /// Its bytes when sent; otherwise empty.
  Bytes data;
  /// The classes said; nothing when it is of its stored kind's alone, or not sent.
  std::optional<ledger::PutClasses> classes = std::nullopt;
};
DAGDA_EXPORT Bytes encode_fetched(const std::vector<FetchedObject>& objects);
/// The same reply built in place, each object read straight into it: the count
/// first, then per id asked either fetched_answer for one not sent or
/// fetched_room for one sent. fetched_room cuts `payload` back to `mark` (its
/// size before this object), writes the sent byte and the length with room for
/// `size` bytes, and returns the room for the caller to fill; asked again for
/// the same object it starts again from `mark`. Built in order, it is
/// encode_fetched's bytes.
DAGDA_EXPORT void fetched_count(Bytes& payload, uint32_t count);
DAGDA_EXPORT void fetched_answer(Bytes& payload, Fetched as);
DAGDA_EXPORT std::span<uint8_t> fetched_room(Bytes& payload, size_t mark, uint64_t size);
/// The classes of the object whose room, filled, began at `mark` and ends the payload: makes it
/// sent_classed and appends them, or does nothing when nothing is said. Throws as append_classes does.
DAGDA_EXPORT void fetched_classes(Bytes& payload, size_t mark, const ledger::PutClasses& classes);
/// Throws dannan::net::DecodeError unless it answers `expected` ids, each with one of
/// the answers, none past max_object_bytes, and only a sent one with bytes. One sent with its
/// classes is `sent`, the classes beside it.
DAGDA_EXPORT std::vector<FetchedObject> decode_fetched(std::span<const uint8_t> payload, size_t expected);
/// The same, each object's bytes borrowed from `payload` rather than copied: a
/// fetch of an extent is stored from the reply that carried it.
struct DAGDA_EXPORT FetchedView {
  /// What became of it.
  Fetched as = Fetched::left;
  /// Its bytes when sent, in the payload decoded; otherwise empty.
  std::span<const uint8_t> data;
  /// The classes said; nothing when it is of its stored kind's alone, or not sent.
  std::optional<ledger::PutClasses> classes = std::nullopt;
};
DAGDA_EXPORT std::vector<FetchedView> decode_fetched_view(std::span<const uint8_t> payload, size_t expected);

/// object_claims: encode_ids, at most max_fetch_batch. object_claims_reply: u32 count of the ids
/// answered, the leading ones of those asked and at least the first; then for each, in order, u32 n and
/// its claims (origin 16, u64 sequence) x n. The rest are asked for again.
DAGDA_EXPORT Bytes encode_claims(const std::vector<std::vector<contract::RetentionDot>>& claims);
/// Throws dannan::net::DecodeError for a reply that answers none, or more than `asked`, or whose claims do
/// not match their counts.
DAGDA_EXPORT std::vector<std::vector<contract::RetentionDot>> decode_claims(std::span<const uint8_t> payload, size_t asked);

/// control_object_reply: the id, the bytes as a blob, then u32 n and the CONTROL claims the sender holds on
/// it (origin 16, u64 sequence) x n, none when it holds none. The node that keeps the copy makes them its own.
struct DAGDA_EXPORT ControlObject {
  /// The object.
  ObjectId id{};
  /// Its bytes.
  Bytes data;
  /// The sender's claims on it, every one.
  std::vector<contract::RetentionDot> claims;
};
DAGDA_EXPORT Bytes encode_control_object(const ObjectId& id, std::span<const uint8_t> data, const std::vector<contract::RetentionDot>& claims);
/// Throws dannan::net::DecodeError past max_object_bytes, for a reply that does not say its claims (the form
/// before 0.9.0, the object alone), and for claims that do not match their count or name no origin or sequence.
DAGDA_EXPORT ControlObject decode_control_object(std::span<const uint8_t> payload);

/// One claim made again: by whom, under what number, on what, and for which space.
struct DAGDA_EXPORT RepeatedClaim {
  /// The space whose commit made it; nothing when the sender cannot tell.
  std::optional<contract::SpaceId> space;
  /// The claim.
  contract::RetentionDot dot;
  /// The objects claimed.
  std::vector<ObjectId> ids;
  /// Equal when all three are.
  bool operator==(const RepeatedClaim&) const = default;
};
/// repeat_claims, repeat_object: u8 class; u32 the milliseconds the sender still waits; u32 count, then each
/// claim as u8 whether it names a space, the space (32) when it does, origin (16), u64 sequence, u32 n and the
/// ids; u8 whether bytes come, and they as a blob; then the principal and the classes, as a put carries them.
struct DAGDA_EXPORT RepeatRequest {
  /// DATA or CONTROL.
  contract::RetentionClass object_class = contract::RetentionClass::data;
  /// What is left of the sender's wait when it sent this. The receiver does nothing once it has run out.
  std::chrono::milliseconds time_left{0};
  /// The claims.
  std::vector<RepeatedClaim> claims;
  /// The object's bytes, when every claim is on one object and no other. Decoded, they are in the payload.
  std::optional<std::span<const uint8_t>> data = std::nullopt;
  /// Who they are claimed for, when the sender named one.
  std::optional<WritePrincipal> principal = std::nullopt;
  /// The object's classes; only with its bytes.
  std::optional<ledger::PutClasses> classes = std::nullopt;
};
/// The most a claim that names no space adds to a repeat of one object.
inline constexpr size_t repeat_claim_overhead = 1 + 16 + 8 + 4 + 32;
/// Written into `into`, as encode_object is. Throws std::invalid_argument for what decode_repeat would refuse.
DAGDA_EXPORT Bytes encode_repeat(const RepeatRequest& request, Bytes into = {});
/// Throws dannan::net::DecodeError for a class out of range, no time left, no claims, a claim with no origin,
/// sequence or ids or that names a zero space, more than max_repeat_batch ids, and bytes or classes on
/// claims that are not all on one object.
DAGDA_EXPORT RepeatRequest decode_repeat(std::span<const uint8_t> payload);
/// What a member did with one claim on one object.
enum class Repeated : uint8_t {
  /// It stands there, the object with it.
  stands = 1,
  /// It has ended, as that member knows: nothing was written, and that member is owed it no more.
  over = 2,
  /// It would stand, but the member has no copy and none came.
  absent = 3,
  /// The member could not judge it. Nothing was written, and it is still owed.
  unchecked = 4,
};
/// repeat_reply: u32 count, then a byte for each id of each claim, in the request's order.
DAGDA_EXPORT Bytes encode_repeated(const std::vector<Repeated>& answers);
/// Throws dannan::net::DecodeError for other than `expected` answers, or one that is none of the four.
DAGDA_EXPORT std::vector<Repeated> decode_repeated(std::span<const uint8_t> payload, size_t expected);

}  // namespace dagda::store::message
