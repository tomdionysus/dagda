//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The store's messages: protocol 23's payloads byte for byte (requirements
// 4.2), pinned by known answers computed outside both codebases (Python's
// hashlib and struct, big-endian, from the layout in storage_server.cpp and
// distributed_store.cpp at Macha develop 5a06d3c), and Dagda's types by name
// on Dannan's routes.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "dagda/ledger/held_ledger.h"
#include "dagda/ledger/trie_diff.h"
#include "dagda/store/messages.h"
#include "dannan/contract/names.h"
#include "dannan/encoding/base.h"
#include "dannan/identity/crypto.h"
#include "dannan/net/routes.h"

namespace dagda::store::message {
namespace {

using dannan::encoding::hex;

Bytes unhex(const std::string& text) { return dannan::encoding::unhex(text).value(); }

const Bytes dagda_bytes{'d', 'a', 'g', 'd', 'a'};
const Bytes macha_bytes{'m', 'a', 'c', 'h', 'a'};
const auto id_a = object_id(dagda_bytes);
const auto id_b = object_id(macha_bytes);

DurabilityTicket ticket_of(uint8_t first, uint64_t domain, uint64_t generation, uint64_t instance) {
  DurabilityTicket ticket;
  for (size_t i = 0; i < 16; ++i) ticket.epoch.bytes[i] = static_cast<uint8_t>(first + i);
  ticket.domain = domain;
  ticket.generation = generation;
  ticket.backend_instance = instance;
  return ticket;
}

TEST(StoreMessages, IdsAreTheHashesTheAnswersWereComputedOver) {
  EXPECT_EQ(to_string(id_a), "f110686f239efc75e4b3d14dbfd31600eaa4de19089d633bbea49bfec8740ac7");
  EXPECT_EQ(to_string(id_b), "99f12af7fc1e445f724cbb357fb31cfd220ff639ad9380b4fd0d6a5d8435f8e6");
}

// have_object, get_object, get_control_object: the id alone.
TEST(StoreMessages, AnIdRequestIsTheIdsBytes) {
  EXPECT_EQ(hex(encode_id(id_a)), to_string(id_a));
  EXPECT_EQ(decode_id(unhex(to_string(id_b))), id_b);
  EXPECT_THROW(decode_id(Bytes(31, 0)), dannan::net::DecodeError);
  EXPECT_THROW(decode_id(Bytes(33, 0)), dannan::net::DecodeError);
}

// put_object, put_object_deferred, put_control_object, object_reply: id, u32 length, bytes.
TEST(StoreMessages, AnObjectIsItsIdThenItsBytesAsABlob) {
  const auto expected = "f110686f239efc75e4b3d14dbfd31600eaa4de19089d633bbea49bfec8740ac7000000056461676461";
  EXPECT_EQ(hex(encode_object(id_a, dagda_bytes)), expected);
  const auto decoded = decode_object(unhex(expected));
  EXPECT_EQ(decoded.id, id_a);
  EXPECT_EQ(decoded.data, dagda_bytes);
  auto truncated = unhex(expected);
  truncated.pop_back();
  EXPECT_THROW(decode_object(truncated), dannan::net::DecodeError);
}

// The view decodes the same object without copying it: its bytes are the payload's own.
TEST(StoreMessages, AnObjectViewBorrowsThePayloadsBytes) {
  const auto payload = encode_object(id_a, dagda_bytes, WritePrincipal{});
  const auto view = decode_object_view(payload);
  const auto copied = decode_object(payload);
  EXPECT_EQ(view.id, id_a);
  EXPECT_EQ(Bytes(view.data.begin(), view.data.end()), dagda_bytes);
  EXPECT_EQ(view.data.data(), payload.data() + 32 + 4);
  EXPECT_EQ(view.principal.has_value(), copied.principal.has_value());
  auto truncated = encode_object(id_a, dagda_bytes);
  truncated.pop_back();
  EXPECT_THROW(decode_object_view(truncated), dannan::net::DecodeError);
}

// An object reply laid out for its bytes to be read into it is encode_object's,
// whatever the payload held before; the room is the reply's own bytes.
TEST(StoreMessages, AnObjectRoomFilledIsTheEncodedObject) {
  Bytes payload{1, 2, 3};
  const auto room = object_room(payload, id_a, dagda_bytes.size());
  ASSERT_EQ(room.size(), dagda_bytes.size());
  EXPECT_EQ(room.data(), payload.data() + 32 + 4);
  std::copy(dagda_bytes.begin(), dagda_bytes.end(), room.begin());
  EXPECT_EQ(payload, encode_object(id_a, dagda_bytes));
  EXPECT_EQ(object_room(payload, id_b, 0).size(), 0u);
  EXPECT_EQ(payload, encode_object(id_b, Bytes{}));
}

// A fetch's reply built in place, an object's room made again where a copy did
// not open, is encode_fetched's bytes.
TEST(StoreMessages, AFetchReplyBuiltInPlaceIsTheEncodedReply) {
  std::vector<FetchedObject> objects(5);
  objects[0] = {Fetched::sent, Bytes{0xab, 0xcd}};
  objects[1].as = Fetched::absent;
  objects[2] = {Fetched::sent, Bytes{0x01, 0x02, 0x03}};
  objects[3].as = Fetched::unavailable;
  objects[4].as = Fetched::left;

  Bytes payload;
  fetched_count(payload, 5);
  auto room = fetched_room(payload, payload.size(), 2);
  std::copy(objects[0].data.begin(), objects[0].data.end(), room.begin());
  fetched_answer(payload, Fetched::absent);
  const auto mark = payload.size();
  // A first copy of another size that did not open, then the copy that did.
  room = fetched_room(payload, mark, 7);
  std::fill(room.begin(), room.end(), 0xff);
  room = fetched_room(payload, mark, 3);
  std::copy(objects[2].data.begin(), objects[2].data.end(), room.begin());
  // A room made and given up: the object is answered as not sent.
  const auto given_up = payload.size();
  (void)fetched_room(payload, given_up, 4);
  payload.resize(given_up);
  fetched_answer(payload, Fetched::unavailable);
  fetched_answer(payload, Fetched::left);

  EXPECT_EQ(payload, encode_fetched(objects));
  EXPECT_THROW((void)fetched_room(payload, payload.size() + 1, 1), std::logic_error);
}

TEST(StoreMessages, ABoolReplyIsOneByte) {
  EXPECT_EQ(encode_bool(true), Bytes{1});
  EXPECT_EQ(encode_bool(false), Bytes{0});
  EXPECT_TRUE(decode_bool(Bytes{1}));
  EXPECT_FALSE(decode_bool(Bytes{0}));
  EXPECT_THROW(decode_bool(Bytes{}), dannan::net::DecodeError);
}

// unkept_objects_reply: the members the answering node counts, in order, then a byte an id. What does
// not say yes or no plainly is no answer.
TEST(StoreMessages, AnUnkeptReplyIsItsMembersThenAByteAnId) {
  dannan::identity::NodeId first{}, second{};
  first.bytes.back() = 1;
  second.bytes.back() = 2;
  const UnkeptAnswer answer{{second, first}, {true, false}};
  const auto expected = "00000002" + hex(first.bytes) + hex(second.bytes) + "000000020100";
  EXPECT_EQ(hex(encode_unkept(answer)), expected);
  EXPECT_EQ(decode_unkept(unhex(expected), 2), answer);
  EXPECT_THROW(decode_unkept(unhex(expected), 3), dannan::net::DecodeError);
  EXPECT_THROW(decode_unkept(unhex(expected + "00"), 2), dannan::net::DecodeError);
  EXPECT_THROW(decode_unkept(unhex("ffffffff" + hex(first.bytes)), 2), dannan::net::DecodeError);
  EXPECT_THROW(decode_unkept(unhex("00000002" + hex(second.bytes) + hex(first.bytes) + "000000020100"), 2), dannan::net::DecodeError);
  EXPECT_THROW(decode_unkept(unhex("00000002" + hex(first.bytes) + hex(first.bytes) + "000000020100"), 2), dannan::net::DecodeError);
  EXPECT_THROW(decode_unkept(unhex("00000000"
                                   "000000020102"),
                             2),
               dannan::net::DecodeError);
  EXPECT_THROW(decode_ids(encode_ids(std::vector<ObjectId>(max_unkept_batch + 1, id_a)), max_unkept_batch), dannan::net::DecodeError);
}

// have_objects and have_control_objects, and their replies.
TEST(StoreMessages, PresenceIsACountThenIdsAndACountThenBytes) {
  const std::vector<ObjectId> ids{id_a, id_b};
  const auto request =
      "00000002f110686f239efc75e4b3d14dbfd31600eaa4de19089d633bbea49bfec8740ac799f12af7fc1e445f724cbb357fb31cfd220ff639ad9380b4fd0d6a5d8435f8e6";
  EXPECT_EQ(hex(encode_ids(ids)), request);
  EXPECT_EQ(decode_ids(unhex(request)), ids);
  EXPECT_EQ(hex(encode_presence({true, false})), "000000020100");
  EXPECT_EQ(decode_presence(unhex("000000020100"), 2), (std::vector<bool>{true, false}));
  // Macha's bounds: none, or past 200,000, is refused; a reply must answer
  // every id asked.
  EXPECT_THROW(decode_ids(unhex("00000000")), dannan::net::DecodeError);
  EXPECT_THROW(decode_ids(unhex("00030d41")), dannan::net::DecodeError);
  EXPECT_THROW(decode_presence(unhex("000000020100"), 3), dannan::net::DecodeError);
  // A count claiming more ids than the payload holds is refused before
  // anything is reserved for them.
  EXPECT_THROW(decode_ids(unhex("00000003" + to_string(id_a))), dannan::net::DecodeError);
}

// put_object_deferred's reply, and the head of object_durability_barrier:
// epoch 16, domain, generation, backend instance.
TEST(StoreMessages, ATicketIsTheEpochThenThreeU64s) {
  const auto ticket = ticket_of(0, 3, 7, 2);
  const auto expected = "000102030405060708090a0b0c0d0e0f000000000000000300000000000000070000000000000002";
  EXPECT_EQ(hex(encode_ticket(ticket)), expected);
  EXPECT_EQ(decode_ticket(unhex(expected)), ticket);
  EXPECT_EQ(hex(encode_barrier({ticket, {}})), expected);
  EXPECT_EQ(decode_barrier(unhex(expected)).ticket, ticket);
  EXPECT_TRUE(decode_barrier(unhex(expected)).probe.empty());
}

// A barrier carrying ids is a probe; its answer names the peer's new epoch
// and a fresh ticket for each id it holds.
TEST(StoreMessages, ABarrierProbeAndItsAnswer) {
  const auto ticket = ticket_of(0, 3, 7, 2);
  const auto probe = "000102030405060708090a0b0c0d0e0f00000000000000030000000000000007000000000000000200000001" + to_string(id_a);
  EXPECT_EQ(hex(encode_barrier({ticket, {id_a}})), probe);
  const auto decoded = decode_barrier(unhex(probe));
  EXPECT_EQ(decoded.ticket, ticket);
  EXPECT_EQ(decoded.probe, std::vector<ObjectId>{id_a});

  BarrierProbeAnswer answer;
  for (size_t i = 0; i < 16; ++i) answer.epoch.bytes[i] = static_cast<uint8_t>(15 - i);
  auto fresh = ticket_of(0, 4, 9, 5);
  fresh.epoch = answer.epoch;
  answer.present.emplace_back(id_a, fresh);
  const auto expected = "0f0e0d0c0b0a0908070605040302010000000001" + to_string(id_a) + "000000000000000400000000000000090000000000000005";
  EXPECT_EQ(hex(encode_probe_answer(answer)), expected);
  const auto back = decode_probe_answer(unhex(expected));
  EXPECT_EQ(back.epoch, answer.epoch);
  ASSERT_EQ(back.present.size(), 1u);
  EXPECT_EQ(back.present[0].first, id_a);
  EXPECT_EQ(back.present[0].second, fresh);
  // Past Macha's 4096 a probe is refused.
  EXPECT_THROW(decode_barrier(unhex("000102030405060708090a0b0c0d0e0f000000000000000300000000000000070000000000000002"
                                    "00001001")),
               dannan::net::DecodeError);
}

// What ends every message that makes or ends a claim: its mark, and the milliseconds its sender still waits.
constexpr std::chrono::milliseconds waits{5000};
const std::string waits_said = "fd00001388";

// A probe for objects put under a claim says it after the ids, as a put does, with how long the asker
// waits; without one the bytes are what they were.
TEST(StoreMessages, ABarrierProbeCarriesTheClaimItsObjectsWerePutUnder) {
  contract::PutClaim claim;
  claim.space.bytes.fill(0x51);
  claim.author.bytes.fill(0xa1);
  claim.number = 7;
  BarrierRequest request{ticket_of(0, 3, 7, 2), {id_a, id_b}};
  const auto without = hex(encode_barrier(request));
  request.claim = claim;
  request.time_left = waits;
  const auto unnumbered = without + "fe" + hex(claim.space.bytes) + hex(claim.author.bytes);
  const auto with = unnumbered + "0000000000000007" + waits_said;
  EXPECT_EQ(hex(encode_barrier(request)), with);
  EXPECT_FALSE(decode_barrier(unhex(without)).claim);
  std::optional<BarrierRequest> back;
  ASSERT_NO_THROW(back = decode_barrier(unhex(with)));
  EXPECT_EQ(back->ticket, request.ticket);
  EXPECT_EQ(back->probe, request.probe);
  EXPECT_EQ(back->claim, std::optional(claim));
  EXPECT_EQ(back->time_left, waits);

  EXPECT_THROW(decode_barrier(unhex(with + "00")), dannan::net::DecodeError);
  EXPECT_THROW(decode_barrier(unhex(with.substr(0, with.size() - 2))), dannan::net::DecodeError);
  EXPECT_THROW(decode_barrier(unhex(without + "01")), dannan::net::DecodeError);
  // A number of zero, on either side.
  EXPECT_THROW(decode_barrier(unhex(unnumbered + "0000000000000000" + waits_said)), dannan::net::DecodeError);
  request.claim->number = 0;
  EXPECT_THROW(encode_barrier(request), std::invalid_argument);
  // A first ask names no object, so it has no claim to make.
  EXPECT_THROW(encode_barrier({request.ticket, {}, claim, waits}), std::invalid_argument);
  EXPECT_THROW(decode_barrier(unhex(hex(encode_ticket(request.ticket)) + "00000000" + with.substr(without.size()))), dannan::net::DecodeError);
}

// retain_objects: class, origin, sequence, count, ids, the end.
TEST(StoreMessages, AClaimIsClassDotThenIds) {
  RetainRequest request;
  request.object_class = contract::RetentionClass::control;
  request.dot.origin.bytes.fill(0xaa);
  request.dot.sequence = 42;
  request.ids = {id_a, id_b};
  request.time_left = waits;
  const auto expected = "02aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa000000000000002a00000002" + to_string(id_a) + to_string(id_b) + waits_said;
  EXPECT_EQ(hex(encode_retain(request)), expected);
  const auto back = decode_retain(unhex(expected));
  EXPECT_EQ(back.object_class, contract::RetentionClass::control);
  EXPECT_EQ(back.dot, request.dot);
  EXPECT_EQ(back.ids, request.ids);
  EXPECT_EQ(back.time_left, waits);
  auto bad_class = unhex(expected);
  bad_class[0] = 3;
  EXPECT_THROW(decode_retain(bad_class), dannan::net::DecodeError);
}

// repeat_claims, repeat_object: class, the time left, the claims with the space each is for, the bytes
// when it carries them, then the principal and the classes.
TEST(StoreMessages, ARepeatIsItsTimeLeftItsClaimsAndTheirSpaces) {
  RepeatRequest request;
  request.object_class = contract::RetentionClass::control;
  request.time_left = std::chrono::milliseconds(30000);
  RepeatedClaim with_space;
  with_space.space.emplace().bytes.fill(0xbb);
  with_space.dot.origin.bytes.fill(0xaa);
  with_space.dot.sequence = 42;
  with_space.ids = {id_a, id_b};
  RepeatedClaim without;
  without.dot.origin.bytes.fill(0xcc);
  without.dot.sequence = 7;
  without.ids = {id_a};
  request.claims = {with_space, without};
  const std::string space(64, 'b');
  const std::string expected = "02000075300000000201" + space + std::string(32, 'a') + "000000000000002a00000002" + to_string(id_a) + to_string(id_b) + "00" +
                               std::string(32, 'c') + "000000000000000700000001" + to_string(id_a) + "00";
  EXPECT_EQ(hex(encode_repeat(request)), expected);
  const auto payload = unhex(expected);
  const auto back = decode_repeat(payload);
  EXPECT_EQ(back.object_class, contract::RetentionClass::control);
  EXPECT_EQ(back.time_left, std::chrono::milliseconds(30000));
  EXPECT_EQ(back.claims, request.claims);
  EXPECT_FALSE(back.data || back.principal || back.classes);
}

TEST(StoreMessages, ARepeatCarriesTheBytesOfOneObjectWithAllItsClaims) {
  RepeatRequest request;
  request.time_left = std::chrono::milliseconds(1);
  RepeatedClaim claim;
  claim.dot.origin.bytes.fill(0xaa);
  claim.dot.sequence = 1;
  claim.ids = {id_a};
  auto second = claim;
  second.dot.sequence = 2;
  request.claims = {claim, second};
  request.data = std::span<const uint8_t>(dagda_bytes);
  request.principal = WritePrincipal{{dannan::contract::Principal::Kind::directory, "someone"}, "prefix/"};
  auto& classes = request.classes.emplace();
  classes.said = ledger::PutClasses::Said::holder;
  classes.classes.names = {"one", "two"};
  const auto payload = encode_repeat(request);
  const auto back = decode_repeat(payload);
  ASSERT_TRUE(back.data && back.principal && back.classes);
  EXPECT_EQ(Bytes(back.data->begin(), back.data->end()), dagda_bytes);
  EXPECT_EQ(back.principal, request.principal);
  EXPECT_EQ(back.classes->said, classes.said);
  EXPECT_EQ(back.classes->classes.names, classes.classes.names);
  EXPECT_EQ(back.claims, request.claims);

  // Nothing says which object the bytes are when the claims are on two.
  request.claims[1].ids = {id_b};
  EXPECT_THROW(encode_repeat(request), std::invalid_argument);
  request.claims[1].ids = {id_a, id_b};
  EXPECT_THROW(encode_repeat(request), std::invalid_argument);
}

// A repeat that does not say all it must is refused, never judged on what is there.
TEST(StoreMessages, ARepeatThatDoesNotSayAllItMustIsRefused) {
  RepeatRequest good;
  good.time_left = std::chrono::milliseconds(1);
  RepeatedClaim claim;
  claim.dot.origin.bytes.fill(0xaa);
  claim.dot.sequence = 1;
  claim.ids = {id_a};
  good.claims = {claim};
  const auto bytes = encode_repeat(good);
  EXPECT_NO_THROW(decode_repeat(bytes));
  const auto refused = [](auto change, RepeatRequest request) {
    change(request);
    EXPECT_THROW(encode_repeat(request), std::invalid_argument);
  };
  refused([](RepeatRequest& r) { r.time_left = std::chrono::milliseconds(0); }, good);
  refused([](RepeatRequest& r) { r.claims.clear(); }, good);
  refused([](RepeatRequest& r) { r.claims[0].ids.clear(); }, good);
  refused([](RepeatRequest& r) { r.claims[0].dot.sequence = 0; }, good);
  refused([](RepeatRequest& r) { r.claims[0].dot.origin = {}; }, good);
  refused([](RepeatRequest& r) { r.claims[0].space.emplace(); }, good);
  refused([](RepeatRequest& r) { r.claims[0].ids.assign(max_repeat_batch + 1, id_a); }, good);
  // The same, read: class (1), time left (4), claims (4), space mark (1), origin (16), sequence (8), ids (4), id, bytes mark.
  const auto damaged = [&](size_t from, size_t count, uint8_t to) {
    auto payload = bytes;
    std::fill_n(payload.begin() + static_cast<std::ptrdiff_t>(from), count, to);
    EXPECT_THROW(decode_repeat(payload), dannan::net::DecodeError) << "at " << from;
  };
  damaged(0, 1, 3);
  damaged(1, 4, 0);
  damaged(5, 4, 0);
  damaged(5, 4, 0xff);
  damaged(9, 1, 2);
  damaged(10, 16, 0);
  damaged(26, 8, 0);
  damaged(34, 4, 0);
  damaged(34, 4, 0xff);
  damaged(70, 1, 2);
  auto cut = bytes;
  cut.pop_back();
  EXPECT_THROW(decode_repeat(cut), dannan::net::DecodeError);
  // The form a claim had before: a frame of it sent here is refused, not read as a repeat.
  RetainRequest old;
  old.object_class = contract::RetentionClass::data;
  old.dot = claim.dot;
  old.ids = {id_a};
  old.time_left = waits;
  EXPECT_THROW(decode_repeat(encode_retain(old)), dannan::net::DecodeError);
}

TEST(StoreMessages, ARepeatsReplyAnswersEachClaimOnEachObject) {
  const std::vector<Repeated> answers{Repeated::stands, Repeated::over, Repeated::absent, Repeated::unchecked};
  EXPECT_EQ(hex(encode_repeated(answers)), "0000000401020304");
  EXPECT_EQ(decode_repeated(unhex("0000000401020304"), 4), answers);
  EXPECT_THROW(decode_repeated(unhex("0000000401020304"), 3), dannan::net::DecodeError);
  EXPECT_THROW(decode_repeated(unhex("00000004010203"), 4), dannan::net::DecodeError);
  // An answer this node does not know is not taken for any of them.
  EXPECT_THROW(decode_repeated(unhex("0000000100"), 1), dannan::net::DecodeError);
  EXPECT_THROW(decode_repeated(unhex("0000000105"), 1), dannan::net::DecodeError);
}

// Repair's messages (step 3b). have_valid_objects: the presence request's
// bytes, at most 16 ids; its reply a count then a byte each, 1 intact, 0
// absent, 2 cannot say (and any other byte read as cannot say, as Macha's
// reader does). delete_object: the id. trie_diff: ledger/trie_diff's
// question, here a root question (kind 0, trie 0, a zero hash, no
// prefixes).
TEST(StoreMessages, RepairsMessagesAreProtocol23s) {
  const std::vector<ObjectId> ids{id_a, id_b};
  const auto request =
      "00000002f110686f239efc75e4b3d14dbfd31600eaa4de19089d633bbea49bfec8740ac799f12af7fc1e445f724cbb357fb31cfd220ff639ad9380b4fd0d6a5d8435f8e6";
  EXPECT_EQ(hex(encode_ids(ids)), request);
  EXPECT_EQ(decode_ids(unhex(request), max_valid_batch), ids);
  std::vector<ObjectId> seventeen(17, id_a);
  EXPECT_THROW(decode_ids(encode_ids(seventeen), max_valid_batch), dannan::net::DecodeError);

  const std::vector<Validity> answers{Validity::intact, Validity::absent, Validity::cannot_say};
  EXPECT_EQ(hex(encode_validity(answers)), "00000003010002");
  EXPECT_EQ(decode_validity(unhex("00000003010002"), 3), answers);
  EXPECT_EQ(decode_validity(unhex("0000000107"), 1), std::vector<Validity>{Validity::cannot_say});
  EXPECT_THROW(decode_validity(unhex("00000003010002"), 2), dannan::net::DecodeError);
  EXPECT_THROW(decode_validity(unhex("000000030100"), 3), dannan::net::DecodeError);

  EXPECT_EQ(hex(encode_id(id_a)), "f110686f239efc75e4b3d14dbfd31600eaa4de19089d633bbea49bfec8740ac7");

  ledger::TrieQuestion root;
  EXPECT_EQ(hex(ledger::encode_trie_question(root)), "0000" + std::string(64, '0') + "00000000");
}

// The check's question: the class, 0 DATA and 1 CONTROL, then the ids as repair asks them, at most 16.
TEST(StoreMessages, TheChecksQuestionSaysItsClass) {
  const auto ids = std::string("00000001f110686f239efc75e4b3d14dbfd31600eaa4de19089d633bbea49bfec8740ac7");
  const CheckQuestion data{contract::RetentionClass::data, {id_a}};
  const CheckQuestion control{contract::RetentionClass::control, {id_a}};
  EXPECT_EQ(hex(encode_check(data)), "00" + ids);
  EXPECT_EQ(hex(encode_check(control)), "01" + ids);
  EXPECT_EQ(decode_check(encode_check(data)), data);
  EXPECT_EQ(decode_check(encode_check(control)), control);
  EXPECT_THROW(decode_check(unhex("02" + ids)), dannan::net::DecodeError);
  EXPECT_THROW(decode_check({}), dannan::net::DecodeError);
  EXPECT_THROW(decode_check(unhex("0100000000")), dannan::net::DecodeError);
  EXPECT_THROW(decode_check(encode_check({contract::RetentionClass::data, std::vector<ObjectId>(17, id_a)})), dannan::net::DecodeError);
}

// Records the wire rules registered on `table`, as Dannan's node registers them.
struct RecordingRoutes final : dannan::Routes {
  explicit RecordingRoutes(dannan::net::RouteTable& t) : table(t) {}
  dannan::net::RouteTable& table;
  dannan::net::MessageType add(dannan::net::Registration registration, dannan::net::RequestHandler) override { return table.add(std::move(registration)); }
  void retire(const std::string&) override {}
  void bind(dannan::net::MessageType, dannan::net::RequestHandler) override {}
  void bind_deferred(dannan::net::MessageType, dannan::net::DeferringHandler) override {}
  void unbind(dannan::net::MessageType) override {}
  std::shared_ptr<dannan::net::CallHandle> call(const dannan::membership::NodeRecord&, dannan::net::MessageType, dannan::net::Bytes, dannan::sched::FrameType,
                                                std::chrono::milliseconds, boost::asio::any_io_executor, Done, dannan::net::CallWatch) override {
    return {};
  }
  std::shared_ptr<dannan::net::CallHandle> call(const dannan::net::Endpoint&, dannan::net::MessageType, dannan::net::Bytes, dannan::sched::FrameType,
                                                std::chrono::milliseconds, boost::asio::any_io_executor, Done, dannan::net::CallWatch) override {
    return {};
  }
  dannan::net::CallOutcome call_and_wait(const dannan::membership::NodeRecord&, dannan::net::MessageType, dannan::net::Bytes, dannan::sched::FrameType,
                                         std::chrono::milliseconds, dannan::net::CallWatch) override {
    return {};
  }
  dannan::net::CallOutcome call_and_wait(const dannan::net::Endpoint&, dannan::net::MessageType, dannan::net::Bytes, dannan::sched::FrameType,
                                         std::chrono::milliseconds, dannan::net::CallWatch) override {
    return {};
  }
};

// Dagda's types: each is the number its name gives (the maintainer's decision of
// 2026-12-20: types by name, so no table of numbers), all of them past Dannan's own,
// none of them two things, and registered under that name.
TEST(StoreMessages, EachTypeIsItsNamesNumber) {
  const std::map<std::string, dannan::net::MessageType> named{
      {"dagda/have_object", have_object},
      {"dagda/get_object", get_object},
      {"dagda/put_object", put_object},
      {"dagda/delete_object", delete_object},
      {"dagda/get_control_object", get_control_object},
      {"dagda/put_control_object", put_control_object},
      {"dagda/put_object_deferred", put_object_deferred},
      {"dagda/object_durability_barrier", object_durability_barrier},
      {"dagda/retain_objects", retain_objects},
      {"dagda/have_objects", have_objects},
      {"dagda/have_control_objects", have_control_objects},
      {"dagda/have_valid_objects", have_valid_objects},
      {"dagda/trie_diff", trie_diff},
      {"dagda/durability_covered", durability_covered},
      {"dagda/remove_objects", remove_objects},
      {"dagda/remove_objects_reply", remove_objects_reply},
      {"dagda/offer_objects", offer_objects},
      {"dagda/offer_objects_reply", offer_objects_reply},
      {"dagda/get_objects", get_objects},
      {"dagda/get_objects_reply", get_objects_reply},
      {"dagda/bool_reply", bool_reply},
      {"dagda/object_reply", object_reply},
      {"dagda/control_object_reply", control_object_reply},
      {"dagda/have_objects_reply", have_objects_reply},
      {"dagda/have_control_objects_reply", have_control_objects_reply},
      {"dagda/have_valid_objects_reply", have_valid_objects_reply},
      {"dagda/trie_diff_reply", trie_diff_reply},
      {"dagda/object_claims", object_claims},
      {"dagda/object_claims_reply", object_claims_reply},
      {"dagda/unkept_objects", unkept_objects},
      {"dagda/unkept_objects_reply", unkept_objects_reply},
      {"dagda/repeat_claims", repeat_claims},
      {"dagda/repeat_object", repeat_object},
      {"dagda/repeat_reply", repeat_reply},
      {"dagda/check_objects", check_objects},
      {"dagda/check_objects_reply", check_objects_reply},
  };
  EXPECT_EQ(named.size(), 36u);
  std::set<dannan::net::MessageType> seen;
  for (const auto& [name, type] : named) {
    EXPECT_EQ(type, dannan::net::message_type(name)) << name;
    EXPECT_GE(static_cast<uint64_t>(type), dannan::contract::first_named_number) << name;
    EXPECT_TRUE(seen.insert(type).second) << name;
  }

  // Registered on a table as Dannan's node registers them, with the lanes
  // protocol 23 gave each.
  auto table = dannan::net::RouteTable::with_dannan_types();
  RecordingRoutes routes(table);
  register_types(routes);
  for (const auto& [name, type] : named) {
    EXPECT_FALSE(table.is_core(type)) << name;
    EXPECT_EQ(table.name(type), name);
  }
  using dannan::net::Lane;
  using dannan::sched::FrameType;
  for (const auto type : {get_object, put_object, put_object_deferred, object_durability_barrier, repeat_object}) {
    EXPECT_TRUE(table.allowed(type, Lane::data, FrameType::loader)) << table.name(type);
    EXPECT_FALSE(table.allowed(type, Lane::control, FrameType::loader)) << table.name(type);
    EXPECT_FALSE(table.allowed(type, Lane::data, FrameType::control)) << table.name(type);
  }
  for (const auto type : {have_object, get_control_object, put_control_object, retain_objects, have_objects, repeat_claims}) {
    EXPECT_TRUE(table.allowed(type, Lane::control, FrameType::speculative)) << table.name(type);
    EXPECT_FALSE(table.allowed(type, Lane::data, FrameType::speculative)) << table.name(type);
  }
  // Repair's: a validated presence and a delete take DATA credit on the
  // peer, so never in the control frame; a trie question in any class.
  for (const auto type : {delete_object, have_valid_objects, check_objects}) {
    EXPECT_TRUE(table.allowed(type, Lane::control, FrameType::speculative)) << table.name(type);
    EXPECT_FALSE(table.allowed(type, Lane::control, FrameType::control)) << table.name(type);
    EXPECT_FALSE(table.allowed(type, Lane::data, FrameType::speculative)) << table.name(type);
  }
  EXPECT_TRUE(table.allowed(trie_diff, Lane::control, FrameType::speculative));
  EXPECT_TRUE(table.allowed(trie_diff, Lane::control, FrameType::control));
  EXPECT_FALSE(table.allowed(trie_diff, Lane::data, FrameType::speculative));
  EXPECT_TRUE(table.allowed(have_control_objects, Lane::control, FrameType::control));
  EXPECT_FALSE(table.allowed(have_control_objects, Lane::control, FrameType::speculative));
  EXPECT_TRUE(table.allowed(object_reply, Lane::data, FrameType::foreground));
  // One reply for a claim made again, whichever lane it was asked on.
  for (const auto lane : {Lane::data, Lane::control}) EXPECT_TRUE(table.allowed(repeat_reply, lane, FrameType::speculative));
  // Registering twice is a clash, refused.
  EXPECT_THROW(register_types(routes), std::invalid_argument);
}

// Step 6: the principal and the prefix a write or a claim is checked under
// ride after protocol 23's fields, which keep their bytes; without them a
// payload is the sending node's own write (every protocol 23 payload).
TEST(StoreMessages, APutOrAClaimCarriesItsPrincipalAfterMachasFields) {
  const WritePrincipal alice{{dannan::contract::Principal::Kind::directory, "alice"}, "lugh/secrets"};
  const auto plain = encode_object(id_a, dagda_bytes);
  const auto with = encode_object(id_a, dagda_bytes, alice);
  EXPECT_EQ(hex(plain), "f110686f239efc75e4b3d14dbfd31600eaa4de19089d633bbea49bfec8740ac7000000056461676461");
  EXPECT_EQ(hex(with), hex(plain) + "01" + "00000005616c696365" + "0000000c6c7567682f73656372657473");
  EXPECT_FALSE(decode_object(plain).principal.has_value());
  const auto decoded = decode_object(with);
  EXPECT_EQ(decoded.id, id_a);
  EXPECT_EQ(decoded.data, dagda_bytes);
  EXPECT_EQ(decoded.principal, std::optional<WritePrincipal>(alice));
  // A node principal is kind 0.
  const WritePrincipal node{{dannan::contract::Principal::Kind::node, "00112233445566778899aabbccddeeff"}, "macha"};
  EXPECT_EQ(decode_object(encode_object(id_b, macha_bytes, node)).principal, std::optional<WritePrincipal>(node));
  auto bad_kind = with;
  bad_kind[plain.size()] = 7;
  EXPECT_THROW(decode_object(bad_kind), dannan::net::DecodeError);
  auto truncated = with;
  truncated.pop_back();
  EXPECT_THROW(decode_object(truncated), dannan::net::DecodeError);

  // An extent is encoded in one allocation of its exact size: a buffer grown as it is
  // written copies and zeroes an extent's pages again (the side-by-side harness found
  // it the largest part of Dagda's CPU over Macha's on a publication, 2026-11-15).
  const Bytes extent(4 * 1024 * 1024 + 7, 0x5a);
  const auto sized = encode_object(id_a, extent, alice);
  EXPECT_EQ(sized.capacity(), sized.size());
  EXPECT_EQ(decode_object(sized).data, extent);
  EXPECT_EQ(decode_object(sized).principal, std::optional<WritePrincipal>(alice));
  EXPECT_EQ(encode_object(id_a, extent).capacity(), encode_object(id_a, extent).size());

  contract::RetentionDot dot;
  dot.origin.bytes.fill(0x11);
  dot.sequence = 5;
  const auto claim = encode_retain({contract::RetentionClass::data, dot, {id_a}, std::nullopt, waits});
  const auto claim_with = encode_retain({contract::RetentionClass::data, dot, {id_a}, alice, waits});
  const auto unended = hex(claim).substr(0, hex(claim).size() - waits_said.size());
  EXPECT_EQ(hex(claim_with), unended + "01" + "00000005616c696365" + "0000000c6c7567682f73656372657473" + waits_said);
  EXPECT_FALSE(decode_retain(claim).principal.has_value());
  const auto decoded_claim = decode_retain(claim_with);
  EXPECT_EQ(decoded_claim.ids, std::vector<ObjectId>{id_a});
  EXPECT_EQ(decoded_claim.principal, std::optional<WritePrincipal>(alice));
  auto short_claim = claim;
  short_claim.pop_back();
  EXPECT_THROW(decode_retain(short_claim), dannan::net::DecodeError);
}

contract::PutClaim claim_of(uint8_t space, uint8_t author, uint64_t number) {
  contract::PutClaim out;
  out.space.bytes.fill(space);
  out.author.bytes.fill(author);
  out.number = number;
  return out;
}

// The collection rule, stage 2: a put says which hold of which writer for which space it is under, after
// what it said before. One that says none is the payload it always was.
TEST(StoreMessages, APutCarriesTheClaimItIsMadeUnder) {
  const auto claim = claim_of(0x22, 0x33, 0x0102030405060708);
  const auto said = "fe" + std::string(64, '2') + std::string(32, '3') + "0102030405060708" + waits_said;
  const WritePrincipal alice{{dannan::contract::Principal::Kind::directory, "alice"}, "lugh/secrets"};
  ledger::PutClasses classes;
  classes.said = ledger::PutClasses::Said::writer;
  classes.classes.names = {"packs"};

  for (const bool with_principal : {false, true})
    for (const bool with_classes : {false, true}) {
      SCOPED_TRACE(std::string(with_principal ? "a principal" : "no principal") + (with_classes ? ", classes" : ", no classes"));
      const auto principal = with_principal ? std::optional(alice) : std::nullopt;
      const auto given = with_classes ? classes : ledger::PutClasses{};
      const auto plain = encode_object(id_a, dagda_bytes, principal, {}, given);
      EXPECT_FALSE(decode_object(plain).claim.has_value());
      const auto with = encode_object(id_a, dagda_bytes, principal, {}, given, claim, waits);
      EXPECT_EQ(hex(with), hex(plain) + said);
      EXPECT_EQ(with.capacity(), with.size());

      const auto wire = unhex(hex(plain) + said);
      ObjectPayload owned;
      ASSERT_NO_THROW(owned = decode_object(wire));
      EXPECT_EQ(owned.claim, std::optional(claim));
      EXPECT_EQ(owned.time_left, waits);
      EXPECT_EQ(owned.data, dagda_bytes);
      EXPECT_EQ(owned.principal, principal);
      EXPECT_EQ(owned.classes.has_value(), with_classes);
      const auto view = decode_object_view(wire);
      EXPECT_EQ(view.claim, std::optional(claim));
      EXPECT_EQ(view.time_left, waits);
      EXPECT_EQ(view.principal, principal);
      EXPECT_EQ(view.classes.has_value(), with_classes);
    }
}

// A claim that names no space, no author or no number would keep the object for nobody or for ever: the
// writer cannot say one and a holder does not read one, nor one cut short, said twice or out of its place.
TEST(StoreMessages, AControlQuestionCarriesThePutItIsAskedFor) {
  const std::vector<ObjectId> ids{object_id(Bytes{1}), object_id(Bytes{2})};
  EXPECT_EQ(message::encode_control_question(ids), message::encode_ids(ids));
  const auto plain = message::decode_control_question(message::encode_ids(ids));
  EXPECT_EQ(plain.ids, ids);
  EXPECT_FALSE(plain.claim);

  const auto claim = claim_of(0x51, 0xa1, 7);
  const auto bytes = message::encode_control_question(ids, claim, waits);
  const auto asked = message::decode_control_question(bytes);
  EXPECT_EQ(asked.ids, ids);
  EXPECT_EQ(asked.claim, claim);
  EXPECT_EQ(asked.time_left, waits);
  EXPECT_THROW(message::encode_control_question(ids, contract::PutClaim{}, waits), std::invalid_argument);
  for (size_t cut = message::encode_ids(ids).size() + 1; cut < bytes.size(); ++cut)
    EXPECT_THROW(message::decode_control_question(std::span(bytes).first(cut)), dannan::net::DecodeError) << cut;
}

TEST(StoreMessages, APutsClaimIsWholeOrRefused) {
  const auto plain = hex(encode_object(id_a, dagda_bytes));
  const auto wire = [&](const contract::PutClaim& claim) {
    return plain + "fe" + hex(claim.space.bytes) + hex(claim.author.bytes) + "0000000000000007" + waits_said;
  };
  const auto whole = wire(claim_of(1, 2, 7));
  ASSERT_NO_THROW((void)decode_object(unhex(whole)));

  for (const auto& claim : {claim_of(0, 2, 7), claim_of(1, 0, 7), claim_of(1, 2, 0)})
    EXPECT_THROW((void)encode_object(id_a, dagda_bytes, std::nullopt, {}, {}, claim, waits), std::invalid_argument);
  EXPECT_THROW((void)decode_object(unhex(wire(claim_of(0, 2, 7)))), dannan::net::DecodeError);
  EXPECT_THROW((void)decode_object(unhex(wire(claim_of(1, 0, 7)))), dannan::net::DecodeError);
  EXPECT_THROW((void)decode_object(unhex(whole.substr(0, whole.size() - 16 - waits_said.size()) + "0000000000000000" + waits_said)), dannan::net::DecodeError);
  EXPECT_THROW((void)decode_object(unhex(whole.substr(0, whole.size() - 2))), dannan::net::DecodeError);
  EXPECT_THROW((void)decode_object(unhex(whole + whole.substr(plain.size()))), dannan::net::DecodeError);
  // The principal comes before it.
  EXPECT_THROW((void)decode_object(unhex(whole + "01" + "00000005616c696365" + "00000000")), dannan::net::DecodeError);
}

// The end of a call is said by everything that makes or ends a claim: one without it comes from a node
// that would not notice its work done after it gave up, so it is refused for that, never read as endless.
TEST(StoreMessages, WhatMakesOrEndsAClaimSaysHowLongItsSenderWaits) {
  using std::chrono::milliseconds;
  const auto claim = claim_of(1, 2, 7);
  contract::RetentionDot dot;
  dot.origin.bytes.fill(0x11);
  dot.sequence = 5;
  const WritePrincipal alice{{dannan::contract::Principal::Kind::directory, "alice"}, "lugh/secrets"};
  const std::vector<ObjectId> ids{id_a, id_b};
  struct Form {
    std::string name;
    std::function<Bytes(milliseconds)> encode;
    std::function<milliseconds(const Bytes&)> decode;
  };
  const std::vector<Form> forms{
      {"a put", [&](milliseconds left) { return encode_object(id_a, dagda_bytes, alice, {}, {}, claim, left); },
       [](const Bytes& bytes) { return decode_object(bytes).time_left; }},
      {"a put, viewed", [&](milliseconds left) { return encode_object(id_a, dagda_bytes, std::nullopt, {}, {}, claim, left); },
       [](const Bytes& bytes) { return decode_object_view(bytes).time_left; }},
      {"an offer", [&](milliseconds left) { return encode_control_question(ids, claim, left); },
       [](const Bytes& bytes) { return decode_control_question(bytes).time_left; }},
      {"a probe", [&](milliseconds left) { return encode_barrier({ticket_of(0, 3, 7, 2), ids, claim, left}); },
       [](const Bytes& bytes) { return decode_barrier(bytes).time_left; }},
      {"a claim", [&](milliseconds left) { return encode_retain({contract::RetentionClass::data, dot, ids, std::nullopt, left}); },
       [](const Bytes& bytes) { return decode_retain(bytes).time_left; }},
      {"a claim for a principal", [&](milliseconds left) { return encode_retain({contract::RetentionClass::data, dot, ids, alice, left}); },
       [](const Bytes& bytes) { return decode_retain(bytes).time_left; }},
      {"a delete", [&](milliseconds left) { return encode_remove({{{dot.origin, 5}}, ids, alice, left}); },
       [](const Bytes& bytes) { return decode_remove(bytes).time_left; }},
  };
  for (const auto& form : forms) {
    SCOPED_TRACE(form.name);
    const auto bytes = form.encode(waits);
    ASSERT_GT(bytes.size(), 5u);
    EXPECT_EQ(hex(bytes).substr(hex(bytes).size() - waits_said.size()), waits_said);
    EXPECT_EQ(form.decode(bytes), waits);
    EXPECT_EQ(form.decode(form.encode(milliseconds(0xffffffff))), milliseconds(0xffffffff));

    const Bytes unended(bytes.begin(), bytes.end() - 5);
    try {
      (void)form.decode(unended);
      ADD_FAILURE() << "taken with no end";
    } catch (const dannan::net::DecodeError& error) {
      EXPECT_NE(std::string(error.what()).find("how long its sender waits"), std::string::npos) << error.what();
    }
    auto over = bytes;
    std::fill(over.end() - 4, over.end(), uint8_t{0});
    EXPECT_THROW((void)form.decode(over), dannan::net::DecodeError);
    auto more = bytes;
    more.push_back(0);
    EXPECT_THROW((void)form.decode(more), dannan::net::DecodeError);
    for (const auto left : {milliseconds(0), milliseconds(-1), milliseconds(0x100000000)})
      EXPECT_THROW((void)form.encode(left), std::invalid_argument) << left.count();
  }
  // Without a claim there is nothing to be late for, and the bytes are what they always were.
  EXPECT_EQ(encode_object(id_a, dagda_bytes, alice, {}, {}, std::nullopt, waits), encode_object(id_a, dagda_bytes, alice));
  EXPECT_EQ(encode_control_question(ids, std::nullopt, waits), encode_ids(ids));
}

// A buffer taken for an object and object_overhead more never grows, whatever the put says.
TEST(StoreMessages, ThePutThatSaysTheMostFitsTheOverhead) {
  const WritePrincipal longest{{dannan::contract::Principal::Kind::directory, std::string(4096, 'i')}, std::string(4096, 'p')};
  ledger::PutClasses classes;
  classes.said = ledger::PutClasses::Said::holder;
  for (size_t i = 0; i < ledger::HeldLedger::max_classes; ++i) {
    auto name = std::to_string(100000 + i);
    name.resize(ledger::HeldLedger::max_class_name, 'c');
    classes.classes.names.insert(name);
  }
  const auto payload = encode_object(id_a, dagda_bytes, longest, {}, classes, claim_of(1, 2, 7), waits);
  EXPECT_EQ(payload.size(), dagda_bytes.size() + object_overhead);
  EXPECT_TRUE(decode_object(payload).claim.has_value());
}

// Step 7b, the instant delete, Dagda's own types from 768: the request is the
// observed clock as the claims' release frame carries it, the ids and the
// writer; the reply a replica's refusal (its generation and reason) or each
// object's state with the claims that remain.
TEST(StoreMessages, ADeleteCarriesItsClockIdsAndWriterAndItsAnswerEachObjectsState) {
  EXPECT_EQ(remove_objects, dannan::net::message_type("dagda/remove_objects"));
  EXPECT_EQ(remove_objects_reply, dannan::net::message_type("dagda/remove_objects_reply"));
  const WritePrincipal alice{{dannan::contract::Principal::Kind::directory, "alice"}, "lugh/secrets"};
  contract::NodeId origin;
  origin.bytes.fill(0x11);
  const auto request = encode_remove({{{origin, 5}}, {id_a}, alice, waits});
  const auto expected = "00000001" + std::string(32, '1') + "0000000000000005" + "00000001" + to_string(id_a) + "01" + "00000005616c696365" +
                        "0000000c6c7567682f73656372657473" + waits_said;
  EXPECT_EQ(hex(request), expected);
  const auto back = decode_remove(request);
  EXPECT_EQ(back.observed, (contract::RetentionClock{{origin, 5}}));
  EXPECT_EQ(back.ids, std::vector<ObjectId>{id_a});
  EXPECT_EQ(back.writer, alice);
  EXPECT_EQ(back.time_left, waits);
  EXPECT_THROW(decode_remove(encode_remove({{{origin, 0}}, {id_a}, alice, waits})), dannan::net::DecodeError);
  EXPECT_THROW(decode_remove(encode_remove({{}, {}, alice, waits})), dannan::net::DecodeError);
  // A clock names every author its space has had, and has nothing to do with
  // how many objects one request may name: as long as a head's, it is read.
  contract::RetentionClock every_author;
  for (uint32_t i = 0; i < 65536; ++i) {
    contract::NodeId node;
    node.bytes[0] = 1;
    node.bytes[14] = static_cast<uint8_t>(i >> 8);
    node.bytes[15] = static_cast<uint8_t>(i);
    every_author[node] = 1;
  }
  EXPECT_EQ(decode_remove(encode_remove({every_author, {id_a}, alice, waits})).observed, every_author);
  every_author[origin] = 1;
  EXPECT_THROW(decode_remove(encode_remove({every_author, {id_a}, alice, waits})), dannan::net::DecodeError);
  auto unwritten = request;
  unwritten.resize(unwritten.size() - 31 - waits_said.size() / 2);
  EXPECT_THROW(decode_remove(unwritten), dannan::net::DecodeError);

  ReplicaRemoval answer;
  const std::vector<contract::NamedClaim> named{{contract::SpaceId{{7}}, contract::ClaimKind::put, origin, 9}};
  answer.objects = {{id_a, RemoveState::kept_by_claim, {{origin, 5}}, named}, {id_b, RemoveState::removed, {}, {}}};
  const auto reply = encode_removal(answer);
  EXPECT_EQ(hex(reply), "00" + std::string("00000002") + to_string(id_a) + "02" + "0001" + std::string(32, '1') + "0000000000000005" + "0001" + "07" +
                            std::string(62, '0') + "02" + std::string(32, '1') + "0000000000000009" + to_string(id_b) + "00" + "0000" + "0000");
  const auto decoded = decode_removal(reply);
  EXPECT_FALSE(decoded.refused);
  ASSERT_EQ(decoded.objects.size(), 2u);
  EXPECT_EQ(decoded.objects[0].state, RemoveState::kept_by_claim);
  EXPECT_EQ(decoded.objects[0].claims, (std::vector<contract::RetentionDot>{{origin, 5}}));
  EXPECT_EQ(decoded.objects[0].named, named);
  EXPECT_EQ(decoded.objects[1].id, id_b);
  EXPECT_EQ(decoded.objects[1].state, RemoveState::removed);
  EXPECT_TRUE(decoded.objects[1].named.empty());
  // A claim that names its space is whole, and a commit's or a put's.
  const size_t space_at = 1 + 4 + 32 + 1 + 2 + 24 + 2;
  auto no_space = reply;
  no_space[space_at] = 0;
  EXPECT_THROW(decode_removal(no_space), dannan::net::DecodeError);
  auto no_kind = reply;
  no_kind[space_at + 32] = 3;
  EXPECT_THROW(decode_removal(no_kind), dannan::net::DecodeError);
  auto no_sequence = reply;
  no_sequence[space_at + 32 + 1 + 16 + 7] = 0;
  EXPECT_THROW(decode_removal(no_sequence), dannan::net::DecodeError);
  ReplicaRemoval refused;
  refused.refused = true;
  refused.scope_generation = 42;
  refused.why = "nope";
  EXPECT_EQ(hex(encode_removal(refused)), "01000000000000002a000000046e6f7065");
  const auto said_no = decode_removal(encode_removal(refused));
  EXPECT_TRUE(said_no.refused);
  EXPECT_EQ(said_no.scope_generation, 42u);
  EXPECT_EQ(said_no.why, "nope");
  // A replica answers only the four states it can know; refused and
  // unreachable are the caller's words.
  auto bad_state = reply;
  bad_state[1 + 4 + 32] = static_cast<uint8_t>(RemoveState::refused);
  EXPECT_THROW(decode_removal(bad_state), dannan::net::DecodeError);
}

// The repair redesign's stage 3, the offer: Dagda's own types after the delete's. The
// request is the ids as a presence names them; the reply a byte each, one of four
// answers, on the control lane in any class.
TEST(StoreMessages, AnOfferNamesItsIdsAndItsAnswerSaysOfEachWhetherItIsWanted) {
  EXPECT_EQ(offer_objects, dannan::net::message_type("dagda/offer_objects"));
  EXPECT_EQ(offer_objects_reply, dannan::net::message_type("dagda/offer_objects_reply"));
  const std::vector<ObjectId> ids{id_a, id_b};
  const auto request = encode_ids(ids);
  EXPECT_EQ(hex(request), "00000002" + to_string(id_a) + to_string(id_b));
  EXPECT_EQ(decode_ids(request, max_offer_batch), ids);
  EXPECT_THROW(decode_ids(encode_ids(std::vector<ObjectId>(max_offer_batch + 1, id_a)), max_offer_batch), dannan::net::DecodeError);

  const std::vector<OfferAnswer> answers{OfferAnswer::wanted, OfferAnswer::held, OfferAnswer::fetching, OfferAnswer::no_room};
  const auto reply = encode_offer_answers(answers);
  EXPECT_EQ(hex(reply), "0000000400010203");
  EXPECT_EQ(decode_offer_answers(reply, 4), answers);
  EXPECT_THROW(decode_offer_answers(reply, 3), dannan::net::DecodeError);
  auto unknown = reply;
  unknown.back() = 4;
  EXPECT_THROW(decode_offer_answers(unknown, 4), dannan::net::DecodeError);
  auto truncated = reply;
  truncated.pop_back();
  EXPECT_THROW(decode_offer_answers(truncated, 4), dannan::net::DecodeError);

  auto table = dannan::net::RouteTable::with_dannan_types();
  RecordingRoutes routes(table);
  register_types(routes);
  using dannan::net::Lane;
  using dannan::sched::FrameType;
  for (const auto type : {offer_objects, offer_objects_reply}) {
    EXPECT_TRUE(table.allowed(type, Lane::control, FrameType::speculative)) << table.name(type);
    EXPECT_FALSE(table.allowed(type, Lane::data, FrameType::speculative)) << table.name(type);
  }
}

// The repair redesign's stage 4, the fetch of many: the ids as a presence names them;
// the reply a byte each and, for one sent, its bytes. On the DATA lane, never in the
// control class, as get_object.
TEST(StoreMessages, AFetchOfManyNamesItsIdsAndItsReplyCarriesEachOrSaysWhyNot) {
  EXPECT_EQ(get_objects, dannan::net::message_type("dagda/get_objects"));
  EXPECT_EQ(get_objects_reply, dannan::net::message_type("dagda/get_objects_reply"));
  EXPECT_EQ(max_fetch_batch, max_offer_batch);
  const std::vector<ObjectId> ids{id_a, id_b};
  EXPECT_EQ(decode_ids(encode_ids(ids), max_fetch_batch), ids);
  EXPECT_THROW(decode_ids(encode_ids(std::vector<ObjectId>(max_fetch_batch + 1, id_a)), max_fetch_batch), dannan::net::DecodeError);

  std::vector<FetchedObject> objects(4);
  objects[0] = {Fetched::sent, Bytes{0xab, 0xcd}};
  objects[1].as = Fetched::absent;
  objects[2].as = Fetched::unavailable;
  objects[3].as = Fetched::left;
  const auto reply = encode_fetched(objects);
  EXPECT_EQ(hex(reply),
            "00000004"
            "00"
            "00000002abcd"
            "01"
            "02"
            "03");
  const auto decoded = decode_fetched(reply, 4);
  ASSERT_EQ(decoded.size(), 4u);
  for (size_t i = 0; i < decoded.size(); ++i) {
    EXPECT_EQ(decoded[i].as, objects[i].as) << i;
    EXPECT_EQ(decoded[i].data, objects[i].data) << i;
  }
  EXPECT_THROW(decode_fetched(reply, 3), dannan::net::DecodeError);
  auto unknown = reply;
  unknown.back() = 4;
  EXPECT_THROW(decode_fetched(unknown, 4), dannan::net::DecodeError);
  auto truncated = reply;
  truncated.pop_back();
  EXPECT_THROW(decode_fetched(truncated, 4), dannan::net::DecodeError);

  auto table = dannan::net::RouteTable::with_dannan_types();
  RecordingRoutes routes(table);
  register_types(routes);
  using dannan::net::Lane;
  using dannan::sched::FrameType;
  for (const auto type : {get_objects, get_objects_reply}) {
    EXPECT_TRUE(table.allowed(type, Lane::data, FrameType::speculative)) << table.name(type);
    EXPECT_FALSE(table.allowed(type, Lane::control, FrameType::speculative)) << table.name(type);
  }
  EXPECT_FALSE(table.allowed(get_objects, Lane::data, FrameType::control));
}

// Step 5: an object of a named class, or of an unknown one, says so after its principal, or straight
// after its bytes when none is named. One of its stored kind's class says nothing: its bytes stay.
TEST(StoreMessages, AnObjectSaysItsClassesUnlessItIsOfItsStoredKindsAlone) {
  using ledger::PutClasses;
  const WritePrincipal alice{{dannan::contract::Principal::Kind::directory, "alice"}, "lugh/secrets"};
  const auto plain = encode_object(id_a, dagda_bytes);
  const auto principal = encode_object(id_a, dagda_bytes, alice);
  for (const auto& quiet : {PutClasses{}, PutClasses::written(""), PutClasses::copied({.unknown = false, .stored_kind = true, .names = {}})}) {
    EXPECT_FALSE(says_classes(quiet));
    EXPECT_EQ(encode_object(id_a, dagda_bytes, std::nullopt, {}, quiet), plain);
    EXPECT_EQ(encode_object(id_a, dagda_bytes, alice, {}, quiet), principal);
  }
  EXPECT_FALSE(decode_object(principal).classes.has_value());

  const auto written = PutClasses::written("one");
  const auto by_writer = encode_object(id_a, dagda_bytes, alice, {}, written);
  EXPECT_EQ(hex(by_writer), hex(principal) + "ff" + "00" + "00000001" + "000000036f6e65");
  const auto view = decode_object_view(by_writer);
  EXPECT_EQ(view.principal, std::optional<WritePrincipal>(alice));
  ASSERT_TRUE(view.classes.has_value());
  EXPECT_EQ(view.classes->said, PutClasses::Said::writer);
  EXPECT_EQ(view.classes->classes, written.classes);

  const auto copied = PutClasses::copied({.unknown = true, .stored_kind = true, .names = {"five", "one"}});
  const auto by_holder = encode_object(id_a, dagda_bytes, std::nullopt, {}, copied);
  EXPECT_EQ(hex(by_holder), hex(plain) + "ff" + "07" + "00000002" + "0000000466697665" + "000000036f6e65");
  const auto decoded = decode_object(by_holder);
  EXPECT_FALSE(decoded.principal.has_value());
  EXPECT_EQ(decoded.data, dagda_bytes);
  ASSERT_TRUE(decoded.classes.has_value());
  EXPECT_EQ(decoded.classes->said, PutClasses::Said::holder);
  EXPECT_EQ(decoded.classes->classes, copied.classes);
  EXPECT_EQ(by_holder.capacity(), by_holder.size());
  EXPECT_TRUE(says_classes(PutClasses::copied({.unknown = true, .stored_kind = false, .names = {}})));

  // A reply built in place ends as the encoded one does.
  Bytes payload;
  const auto room = object_room(payload, id_a, dagda_bytes.size());
  std::copy(dagda_bytes.begin(), dagda_bytes.end(), room.begin());
  append_classes(payload, copied);
  EXPECT_EQ(payload, by_holder);
}

// What no sender writes is refused: another flag, nothing said, a name empty, out of order or
// repeated, more or longer ones than a record keeps, and a cut or trailing payload.
TEST(StoreMessages, ClassesNoSenderWritesAreRefused) {
  using ledger::HeldLedger;
  using ledger::PutClasses;
  const auto plain = encode_object(id_a, dagda_bytes);
  const auto with = [&](const std::string& tail) {
    auto out = plain;
    const auto more = unhex(tail);
    out.insert(out.end(), more.begin(), more.end());
    return out;
  };
  ASSERT_TRUE(decode_object(with("ff000000000100000001"
                                 "61"))
                  .classes.has_value());
  for (const char* tail : {"ff08000000010000000161", "ff0000000000", "ff0200000000", "ff000000000100000000",
                           "ff0000000002"
                           "0000000162"
                           "0000000161",
                           "ff0000000002"
                           "0000000161"
                           "0000000161",
                           "ff0000000001"
                           "00000001",
                           "ff000000000100000001"
                           "6100",
                           "ff"})
    EXPECT_THROW(decode_object(with(tail)), dannan::net::DecodeError) << tail;

  PutClasses most;
  most.said = PutClasses::Said::writer;
  for (size_t i = 0; i < HeldLedger::max_classes; ++i) most.classes.names.insert(std::string(HeldLedger::max_class_name - 1, 'c') + static_cast<char>('0' + i));
  Bytes payload;
  append_classes(payload, most);
  EXPECT_EQ(payload.size(), classes_overhead);
  EXPECT_EQ(decode_object(encode_object(id_a, dagda_bytes, std::nullopt, {}, most)).classes->classes, most.classes);
  auto more = most;
  more.classes.names.insert("one more");
  EXPECT_THROW(append_classes(payload, more), std::invalid_argument);
  EXPECT_THROW(append_classes(payload, PutClasses::written(std::string(HeldLedger::max_class_name + 1, 'x'))), std::invalid_argument);
  EXPECT_EQ(payload.size(), classes_overhead);
}

// A fetch of many says the classes of each object sent that is not of its stored kind's alone.
TEST(StoreMessages, AFetchOfManySaysEachObjectsClasses) {
  using ledger::PutClasses;
  const auto copied = PutClasses::copied({.unknown = false, .stored_kind = false, .names = {"one"}});
  std::vector<FetchedObject> objects(3);
  objects[0] = {Fetched::sent, Bytes{0xab, 0xcd}, copied};
  objects[1] = {Fetched::sent, Bytes{0x01}};
  objects[2].as = Fetched::left;
  const auto reply = encode_fetched(objects);
  EXPECT_EQ(hex(reply),
            "00000003"
            "04"
            "00000002abcd"
            "ff040000000100000003"
            "6f6e65"
            "00"
            "0000000101"
            "03");
  const auto decoded = decode_fetched(reply, 3);
  ASSERT_EQ(decoded.size(), 3u);
  EXPECT_EQ(decoded[0].as, Fetched::sent);
  EXPECT_EQ(decoded[0].data, objects[0].data);
  ASSERT_TRUE(decoded[0].classes.has_value());
  EXPECT_EQ(decoded[0].classes->said, PutClasses::Said::holder);
  EXPECT_EQ(decoded[0].classes->classes, copied.classes);
  EXPECT_EQ(decoded[1].as, Fetched::sent);
  EXPECT_FALSE(decoded[1].classes.has_value());

  Bytes payload;
  fetched_count(payload, 3);
  auto mark = payload.size();
  auto room = fetched_room(payload, mark, 2);
  std::copy(objects[0].data.begin(), objects[0].data.end(), room.begin());
  fetched_classes(payload, mark, copied);
  mark = payload.size();
  room = fetched_room(payload, mark, 1);
  room[0] = 0x01;
  fetched_classes(payload, mark, PutClasses::written(""));
  fetched_answer(payload, Fetched::left);
  EXPECT_EQ(payload, reply);

  auto unknown = reply;
  unknown.back() = 5;
  EXPECT_THROW(decode_fetched(unknown, 3), dannan::net::DecodeError);
}

// control_object_reply: the object, then the sender's claims on it. The object alone is the form before
// 0.9.0, and is refused for what it does not say, never read as an object with no claims.
TEST(StoreMessages, AControlObjectSaysItsSendersClaims) {
  contract::RetentionDot one;
  one.origin.bytes.fill(0x11);
  one.sequence = 7;
  const auto object = hex(encode_object(id_a, dagda_bytes));
  const auto none = encode_control_object(id_a, dagda_bytes, {});
  EXPECT_EQ(hex(none), object + "00000000");
  EXPECT_TRUE(decode_control_object(none).claims.empty());
  const auto claimed = encode_control_object(id_a, dagda_bytes, {one});
  EXPECT_EQ(hex(claimed), object + "00000001" + "11111111111111111111111111111111" + "0000000000000007");
  const auto decoded = decode_control_object(claimed);
  EXPECT_EQ(decoded.id, id_a);
  EXPECT_EQ(decoded.data, dagda_bytes);
  EXPECT_EQ(decoded.claims, std::vector<contract::RetentionDot>{one});
  try {
    (void)decode_control_object(unhex(object));
    ADD_FAILURE() << "the object alone was taken";
  } catch (const dannan::net::DecodeError& error) {
    EXPECT_NE(std::string(error.what()).find("claims"), std::string::npos) << error.what();
  }
  auto truncated = claimed;
  truncated.pop_back();
  EXPECT_THROW(decode_control_object(truncated), dannan::net::DecodeError);
  auto longer = claimed;
  longer.push_back(0);
  EXPECT_THROW(decode_control_object(longer), dannan::net::DecodeError);
  EXPECT_THROW(decode_control_object(unhex(object + "ffffffff")), dannan::net::DecodeError) << "a count past what is there";
}

// The claims a node holds on the objects it has sent: asked by ids, answered with the dots of as many of
// the leading ids as a reply carries. On the control lane in any class, as a claim is.
TEST(StoreMessages, AQuestionOfClaimsIsAnsweredForTheLeadingIdsWithTheirDots) {
  EXPECT_EQ(object_claims, dannan::net::message_type("dagda/object_claims"));
  EXPECT_EQ(object_claims_reply, dannan::net::message_type("dagda/object_claims_reply"));
  contract::RetentionDot one;
  one.origin.bytes.fill(0x11);
  one.sequence = 7;
  contract::RetentionDot two;
  two.origin.bytes.fill(0x22);
  two.sequence = 0x0102;
  const std::vector<std::vector<contract::RetentionDot>> claims{{one, two}, {}};
  const auto reply = encode_claims(claims);
  EXPECT_EQ(hex(reply),
            "00000002"
            "00000002"
            "11111111111111111111111111111111"
            "0000000000000007"
            "22222222222222222222222222222222"
            "0000000000000102"
            "00000000");
  EXPECT_EQ(decode_claims(reply, 2), claims);
  EXPECT_EQ(decode_claims(reply, 5), claims) << "the rest are asked for again";
  EXPECT_THROW(decode_claims(reply, 1), dannan::net::DecodeError) << "more answered than asked";
  EXPECT_THROW(decode_claims(Bytes{0, 0, 0, 0}, 2), dannan::net::DecodeError) << "none answered";
  auto truncated = reply;
  truncated.pop_back();
  EXPECT_THROW(decode_claims(truncated, 2), dannan::net::DecodeError);
  auto longer = reply;
  longer.push_back(0);
  EXPECT_THROW(decode_claims(longer, 2), dannan::net::DecodeError);
  // A count past what is there is refused before anything is reserved for it.
  EXPECT_THROW(decode_claims(Bytes{0, 0, 0, 1, 0xff, 0xff, 0xff, 0xff}, 1), dannan::net::DecodeError);

  auto table = dannan::net::RouteTable::with_dannan_types();
  RecordingRoutes routes(table);
  register_types(routes);
  using dannan::net::Lane;
  using dannan::sched::FrameType;
  for (const auto type : {object_claims, object_claims_reply}) {
    EXPECT_TRUE(table.allowed(type, Lane::control, FrameType::speculative)) << table.name(type);
    EXPECT_FALSE(table.allowed(type, Lane::data, FrameType::speculative)) << table.name(type);
  }
}

}  // namespace
}  // namespace dagda::store::message
