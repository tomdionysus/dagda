//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The heads' messages: their registration (the plan's 2.3, C14), and their bytes. Three proofs
// of the bytes, each independent of the code it tests:
//
// - Known answers written out here by hand from Macha's encoders at 9a08846 (metadata.cpp:1742,
//   :1751, :1811, :1859; metadata_server.cpp:15; cluster.cpp:743).
// - What two real Macha 0.93.4 nodes wrote: heads.meta's plaintext is the certificate set a
//   metadata_heads_reply carries, a history frame's the entry a put carries, checkpoint.meta's the
//   record a metadata_reply carries (metadata.cpp:2431, :2731). A few are checked in as hex, and the
//   rest are read from Macha's fixtures and skip, saying so, where those are absent. They are
//   opaque: the owner's payload inside is never parsed.
// - The same real history carried between two Dagda nodes over Dannan, under an owner's names, and
//   captured at the receiver: the payloads on the wire are those bytes, with nothing after them.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "dagda/agree/space_founding.h"
#include "dagda/domain/storage_key.h"
#include "dagda/domain/wrap_keys.h"
#include "dagda/heads/exchange.h"
#include "dagda/heads/messages.h"
#include "dagda/heads/sealed_file.h"
#include "dagda/store/control_store.h"
#include "dagda/store/messages.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/crypto.h"
#include "dagda/test/fixtures/heads.h"
#include "dagda/test/fixtures/heads_space.h"
#include "dagda/test/fixtures/root.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/contract/names.h"
#include "dannan/encoding/base.h"
#include "dannan/identity/cluster_key.h"
#include "dannan/identity/crypto.h"
#include "dannan/net/routes.h"
#include "dannan/test/fixtures/gate.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace dagda::heads {
namespace {

using namespace std::chrono_literals;
using dannan::encoding::hex;
using dannan::encoding::unhex;
using dannan::net::Lane;
using dannan::net::Reader;
using dannan::net::RouteTable;
using dannan::sched::FrameType;
using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;
using test::wait_until;

Bytes bytes_of(const std::string& hexed) {
  const auto out = unhex(hexed);
  EXPECT_TRUE(out.has_value()) << hexed;
  return out.value_or(Bytes{});
}

// Hash256 of one repeated byte.
Hash256 filled(uint8_t byte) {
  Hash256 out;
  out.bytes.fill(byte);
  return out;
}

std::string repeated(const std::string& pair, size_t times) {
  std::string out;
  for (size_t i = 0; i < times; ++i) out += pair;
  return out;
}

struct Recorder final : dannan::Routes {
  explicit Recorder(RouteTable& t) : table(t) {}
  RouteTable& table;
  dannan::net::MessageType add(dannan::net::Registration registration, dannan::net::RequestHandler) override { return table.add(std::move(registration)); }
  void retire(const std::string&) override {}
  void bind(dannan::net::MessageType, dannan::net::RequestHandler) override {}
  void bind_deferred(dannan::net::MessageType, dannan::net::DeferringHandler) override {}
  void unbind(dannan::net::MessageType) override {}
  std::shared_ptr<dannan::net::CallHandle> call(const dannan::membership::NodeRecord&, dannan::net::MessageType, dannan::net::Bytes, FrameType,
                                                std::chrono::milliseconds, boost::asio::any_io_executor, Done, dannan::net::CallWatch) override {
    return {};
  }
  std::shared_ptr<dannan::net::CallHandle> call(const dannan::net::Endpoint&, dannan::net::MessageType, dannan::net::Bytes, FrameType,
                                                std::chrono::milliseconds, boost::asio::any_io_executor, Done, dannan::net::CallWatch) override {
    return {};
  }
  dannan::net::CallOutcome call_and_wait(const dannan::membership::NodeRecord&, dannan::net::MessageType, dannan::net::Bytes, FrameType,
                                         std::chrono::milliseconds, dannan::net::CallWatch) override {
    return {};
  }
  dannan::net::CallOutcome call_and_wait(const dannan::net::Endpoint&, dannan::net::MessageType, dannan::net::Bytes, FrameType, std::chrono::milliseconds,
                                         dannan::net::CallWatch) override {
    return {};
  }
};

std::vector<message::Named> all_of(const message::Types& n) {
  return {n.put_history_entry,  n.put_commit,     n.accept_commit,       n.get_history_entry, n.has_history_entry, n.get_heads,
          n.get_history_record, n.get_committed,  n.get_current,         n.get_identity,      n.get_authors,       n.notice,
          n.record_reply,       n.identity_reply, n.history_entry_reply, n.heads_reply,       n.authors_reply};
}

// C14. Three mutations ordered, per peer (H26), and no other, under Dagda's names and an owner's.
TEST(HeadsMessages, TheThreeMutationsAreOrderedAndNoOther) {
  for (const auto& types : {message::Types{}, test::owner_types()}) {
    auto table = RouteTable::with_dannan_types();
    Recorder routes(table);
    message::register_types(routes, types);
    const std::set<dannan::net::MessageType> ordered{types.put_history_entry, types.put_commit, types.accept_commit};
    for (const auto& type : all_of(types)) {
      EXPECT_EQ(table.is_ordered(type), ordered.contains(type)) << type.name();
      EXPECT_EQ(table.is_notification(type), type.type() == types.notice.type()) << type.name();
      EXPECT_FALSE(table.is_fast_control(type)) << type.name();
      EXPECT_EQ(table.name(type), type.name());
    }
  }
}

// C14. The CONTROL lane in any class, as lane_for puts them (net.cpp:2027-2037); a name taken
// refuses, as Dannan refuses it; and a type is the number its name gives (the maintainer's
// decision of 2026-12-20: types by name, no table of numbers), past Dannan's own and unlike
// every other. Which names a node runs under is the owner's to say, and Dagda's own clash
// with neither the store's nor an owner's.
TEST(HeadsMessages, LanesFramesAndADuplicateRegistration) {
  const auto types = test::owner_types();
  auto table = RouteTable::with_dannan_types();
  Recorder routes(table);
  message::register_types(routes, types);
  for (const auto& type : all_of(types)) {
    for (const auto frame : {FrameType::control, FrameType::read_ahead, FrameType::speculative}) {
      EXPECT_TRUE(table.allowed(type, Lane::control, frame)) << type.name();
      EXPECT_FALSE(table.allowed(type, Lane::data, frame)) << type.name();
    }
  }
  EXPECT_THROW(message::register_types(routes, types), std::invalid_argument);

  std::set<dannan::net::MessageType> seen;
  for (const auto& owned : {message::Types{}, types}) {
    for (const auto& type : all_of(owned)) {
      EXPECT_EQ(type.type(), dannan::net::message_type(type.name())) << type.name();
      EXPECT_GE(static_cast<uint64_t>(type.type()), dannan::contract::first_named_number) << type.name();
      EXPECT_FALSE(table.is_core(type)) << type.name();
      EXPECT_TRUE(seen.insert(type).second) << type.name();
    }
  }
  EXPECT_EQ(seen.size(), 2 * all_of(types).size());
  // Each of Dagda's own is "dagda/heads/" and the field's name, which is what a peer registers.
  EXPECT_EQ(message::Types{}.put_commit.name(), "dagda/heads/put_commit");
  EXPECT_EQ(message::Types{}.heads_reply.name(), "dagda/heads/heads_reply");

  // The founding act's two, by the same rule.
  for (const auto& [name, type] : std::map<std::string, dannan::net::MessageType>{{"dagda/founding", agree::message::founding},
                                                                                  {"dagda/founding_reply", agree::message::founding_reply}}) {
    EXPECT_EQ(type, dannan::net::message_type(name)) << name;
    EXPECT_GE(static_cast<uint64_t>(type), dannan::contract::first_named_number) << name;
    EXPECT_TRUE(seen.insert(type).second) << name;
  }

  // The store's, the wrap keys', the founding's, Dagda's own heads' and an owner's in one table, as a node registers
  // them: no name of one is another's number, and a number taken twice keeps every store from opening.
  auto own_table = RouteTable::with_dannan_types();
  Recorder own_routes(own_table);
  store::message::register_types(own_routes);
  EXPECT_NO_THROW(domain::message::register_wrap_types(own_routes));
  EXPECT_NO_THROW(agree::message::register_founding_types(own_routes));
  EXPECT_EQ(own_table.name(agree::message::founding), "dagda/founding");
  EXPECT_EQ(own_table.name(agree::message::founding_reply), "dagda/founding_reply");
  EXPECT_NO_THROW(message::register_types(own_routes, message::Types{}));
  EXPECT_NO_THROW(message::register_types(own_routes, types));
}

// A node's registration under `heads` off and on, on a real node. Off stands for the first
// stage of the port, whose owner registers these types itself, ordered: nothing here collides.
TEST(HeadsMessages, OffRegistersNothingSoAnOwnersOwnRegistrationStands) {
  Cluster cluster;
  ClusterNodeOptions off;
  off.heads = false;
  auto& a = cluster.add("a", off);
  a.open();
  const auto types = test::owner_types();
  // The owner's own, under those names: the node does not take them.
  EXPECT_NO_THROW(message::register_types(a.context().routes(), types));
  a.start();

  ClusterNodeOptions on;
  on.exchange.types = types;
  auto& b = cluster.add("b", on);
  b.open();
  // One registration of a name is all Dannan allows.
  EXPECT_THROW(message::register_types(b.context().routes(), types), std::invalid_argument);
  b.start();
}

// ---- Known answers ----------------------------------------------------------

TEST(HeadsWire, EveryPayloadIsTheFormsKnownAnswer) {
  // A history entry: u8 body, u64 generation, previous, hash, u8 previous_known, u32 parents and
  // each, then the payload as a u32-prefixed blob.
  HistoryEntry entry;
  entry.body = HistoryEntry::Body::delta;
  entry.generation = 0x0102030405060708ULL;
  entry.previous = filled(0xAA);
  entry.hash = filled(0xBB);
  entry.previous_known = true;
  entry.merge_parents = {filled(0xCC)};
  entry.payload = {0x11, 0x22, 0x33};
  const auto entry_bytes = bytes_of(
      "02"
      "0102030405060708" +
      repeated("aa", 32) + repeated("bb", 32) +
      "01"
      "00000001" +
      repeated("cc", 32) +
      "00000003"
      "112233");
  EXPECT_EQ(encode_history_entry(entry), entry_bytes);
  EXPECT_EQ(decode_history_entry(entry_bytes), entry);

  // A certificate: u64 generation, hash, u32 required, u32 count, each replica sorted.
  NodeId low{};
  low.bytes.fill(0x01);
  NodeId high{};
  high.bytes.fill(0x02);
  const Acceptance acceptance{7, filled(0xDD), 2, {high, low}};
  const auto acceptance_bytes = bytes_of("0000000000000007" + repeated("dd", 32) +
                                         "00000002"
                                         "00000002" +
                                         repeated("01", 16) + repeated("02", 16));
  EXPECT_EQ(encode_acceptance(acceptance), acceptance_bytes);
  EXPECT_EQ(decode_acceptance(acceptance_bytes).replicas, (std::vector<NodeId>{low, high}));

  // The set: u32 count, each a u32-prefixed certificate.
  // 8 + 32 + 4 + 4 + 16 + 16 = 80.
  EXPECT_EQ(encode_acceptance_set({acceptance}), bytes_of("00000001"
                                                          "00000050" +
                                                          hex(acceptance_bytes)));

  // An acceptance offered to a peer: the certificate, u32-prefixed, then the numbers its commit closes as a clock.
  const auto accept_bytes = bytes_of("00000050" + hex(acceptance_bytes) + "00000001" + repeated("01", 16) + "0000000000000007");
  EXPECT_EQ(message::encode_accept({acceptance, {{low, 7}}}), accept_bytes);
  EXPECT_EQ(message::decode_accept(accept_bytes).acceptance.hash, acceptance.hash);
  EXPECT_EQ(message::decode_accept(accept_bytes).acceptance.replicas, (std::vector<NodeId>{low, high}));
  EXPECT_EQ(message::decode_accept(accept_bytes).closed_puts, (HeadClock{{low, 7}}));
  EXPECT_EQ(message::encode_accept({acceptance, {}}), bytes_of("00000050" + hex(acceptance_bytes) + "00000000"));

  // A record: u64 generation, previous, hash, then the payload as a blob.
  const auto payload = Bytes{0x41, 0x42};
  auto record = test::make_record(3, filled(0xEE), payload);
  EXPECT_EQ(encode_record(record), bytes_of("0000000000000003" + repeated("ee", 32) + hex(record.hash.bytes) +
                                            "00000002"
                                            "4142"));

  // The identity reply: u64 generation, hash; 40 bytes, as SM:4206 counts them.
  const auto identity = message::encode_identity({9, filled(0x77)});
  EXPECT_EQ(identity, bytes_of("0000000000000009" + repeated("77", 32)));
  EXPECT_EQ(identity.size(), 40u);
  EXPECT_EQ(message::decode_identity(identity), (HeadIdentity{9, filled(0x77)}));

  // The authors reply: u32 count and each, then u8 and the node id where one is known; the closed numbers as a
  // clock, u32 count and each author with its u64; u32 count of heads, each an identity.
  const message::AuthorsReply said{{{high, low}, low}, {{low, 7}}, {{9, filled(0x77)}}};
  const auto authors = message::encode_authors(said);
  EXPECT_EQ(authors, bytes_of("00000002" + repeated("02", 16) + repeated("01", 16) + "01" + repeated("01", 16) + "00000001" + repeated("01", 16) +
                              "0000000000000007" + "00000001" + "0000000000000009" + repeated("77", 32)));
  const auto heard = message::decode_authors(authors);
  EXPECT_EQ(heard.authors.own, (std::vector<NodeId>{high, low}));
  EXPECT_EQ(heard.authors.node, low);
  EXPECT_EQ(heard.closed_puts, (HeadClock{{low, 7}}));
  EXPECT_EQ(heard.heads, (std::vector<HeadIdentity>{{9, filled(0x77)}}));
  EXPECT_EQ(message::encode_authors({}), bytes_of("00000000000000000000000000"));
  EXPECT_FALSE(message::decode_authors(bytes_of("00000000000000000000000000")).authors.node);

  // A notice: the generation alone. A hash request: the hash alone.
  EXPECT_EQ(message::encode_notice(0x10), bytes_of("0000000000000010"));
  EXPECT_EQ(message::decode_notice(bytes_of("0000000000000010")), 0x10u);
  EXPECT_EQ(message::encode_hash(filled(0x55)), bytes_of(repeated("55", 32)));
  EXPECT_EQ(message::decode_hash(bytes_of(repeated("55", 32))), filled(0x55));

  // A yes or a no, the store's: one byte.
  EXPECT_EQ(store::message::encode_bool(true), Bytes{1});
  EXPECT_EQ(store::message::encode_bool(false), Bytes{0});
}

// Macha's decoders call finish(): nothing may trail a form on its one space.
TEST(HeadsWire, NoFormTakesATrailingByteAndAnIdIsOnlyAnId) {
  const auto hash = message::encode_hash(filled(0x55));
  const auto trailing = [](Bytes bytes) {
    bytes.push_back(0);
    return bytes;
  };
  EXPECT_THROW((void)message::decode_hash(trailing(hash)), DecodeError);
  EXPECT_THROW((void)message::decode_notice(trailing(message::encode_notice(1))), DecodeError);
  EXPECT_THROW((void)message::decode_identity(trailing(message::encode_identity({1, filled(1)}))), DecodeError);
  EXPECT_THROW((void)message::decode_authors(trailing(message::encode_authors({}))), DecodeError);
  EXPECT_THROW((void)message::decode_authors(bytes_of("00000000020000000000000000")), DecodeError) << "neither yes nor no";
  EXPECT_THROW((void)message::decode_authors(bytes_of("ffffffff00")), DecodeError) << "more counted than sent";
  EXPECT_THROW((void)message::decode_authors(bytes_of("0000000000")), DecodeError) << "no closed numbers and no heads";
  EXPECT_THROW((void)message::decode_authors(bytes_of("0000000000"
                                                      "00000001" +
                                                      repeated("01", 16) +
                                                      "0000000000000000"
                                                      "00000000")),
               DecodeError)
      << "a number of 0 closes nothing, and an author with nothing closed has no entry";
  EXPECT_THROW((void)message::decode_authors(bytes_of("000000000000000000ffffffff")), DecodeError) << "more heads counted than sent";

  const Acceptance certificate{7, filled(0xDD), 1, {NodeId{{1}}}};
  const auto accept = message::encode_accept({certificate, {}});
  EXPECT_THROW((void)message::decode_accept(trailing(accept)), DecodeError);
  EXPECT_THROW((void)message::decode_accept(encode_acceptance(certificate)), DecodeError) << "a certificate alone";
  EXPECT_THROW((void)message::decode_accept(std::span(accept).first(accept.size() - 4)), DecodeError) << "no closed numbers";

  const auto space = filled(0x99);
  const auto decode = [](std::span<const uint8_t> bytes) { return message::decode_hash(bytes); };
  // Unaddressed, the bytes go straight through.
  const auto plain = message::addressed(hash, decode);
  EXPECT_EQ(plain.form, filled(0x55));
  EXPECT_FALSE(plain.space.has_value());
  // Addressed, exactly the id follows.
  const auto with = message::with_space(hash, space);
  EXPECT_EQ(with.size(), hash.size() + 32);
  const auto named = message::addressed(with, decode);
  EXPECT_EQ(named.form, filled(0x55));
  EXPECT_EQ(named.space, space);
  EXPECT_EQ(message::with_space(hash, std::nullopt), hash);
  // Anything else is refused, not guessed at.
  EXPECT_THROW((void)message::addressed(trailing(with), decode), DecodeError);
  EXPECT_THROW((void)message::addressed(Bytes(5, 0), decode), DecodeError);
  EXPECT_FALSE(message::space_of_empty({}).has_value());
  EXPECT_EQ(message::space_of_empty(message::with_space({}, space)), space);
  EXPECT_THROW((void)message::space_of_empty(Bytes(5, 0)), DecodeError);
}

// ---- What real Macha nodes wrote --------------------------------------------

constexpr Magic checkpoint_magic{'D', 'H', 'T', 'M', 'D', 'B', '0', '1'};
constexpr Magic journal_magic{'D', 'H', 'T', 'M', 'J', 'N', 'L', '1'};
constexpr Magic history_magic{'D', 'H', 'T', 'M', 'H', 'S', 'T', '1'};
constexpr Magic heads_magic{'D', 'H', 'T', 'M', 'A', 'C', 'C', '1'};
constexpr Magic author_magic{'D', 'H', 'T', 'M', 'A', 'U', 'T', '1'};
constexpr Magic set_aside_magic{'D', 'H', 'T', 'M', 'S', 'A', 'S', '1'};

std::shared_ptr<const domain::StorageKey> fixture_key(dannan::storage::FileSystem& files) {
  dannan::test::TempDir dir;
  {
    std::ofstream key(dir.path() / "cluster.key", std::ios::binary);
    key << "macha-fixture-cluster-key\n";
  }
  return test::shared_storage_key_v1(files, dir.path() / "cluster.key");
}

const std::filesystem::path checked_in = std::filesystem::path(DAGDA_SOURCE_DIR) / "dagda/test/data/replica-0.93.4";

std::filesystem::path macha_fixtures() {
  if (const char* given = std::getenv("DAGDA_MACHA_FIXTURES")) return given;
  return "../../macha/build/macha-fixtures";
}

Bytes read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return Bytes(std::istreambuf_iterator<char>(in), {});
}

using SmallFiles = std::map<std::string, Bytes>;

SmallFiles read_checked_in(const std::string& name) {
  SmallFiles out;
  std::ifstream in(checked_in / (name + ".txt"));
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const auto gap = line.find(' ');
    out[line.substr(0, gap)] = bytes_of(line.substr(gap + 1));
  }
  return out;
}

// Each history frame's plaintext.
std::vector<Bytes> history_plaintexts(std::span<const uint8_t> history, const domain::StorageKey& key) {
  std::vector<Bytes> out;
  size_t at = 0;
  while (at < history.size()) {
    Reader length(history.subspan(at, 4));
    const auto size = length.u32();
    const auto envelope = parse_frame_envelope(history.subspan(at + 4, size));
    out.push_back(open_frame_envelope(key, history_magic, envelope));
    at += 4 + size;
  }
  return out;
}

// What the files of one fixture node's metadata carry on the wire when served: a set, a record and
// entries. Each re-encodes to the bytes a real Macha node wrote.
void expect_wire_forms_are_real(const std::filesystem::path& state_name, const Bytes& heads_file, const Bytes& checkpoint_file, const Bytes& history_file,
                                const domain::StorageKey& key) {
  const auto set_plain = open_file(key, heads_magic, heads_magic, heads_file);
  const auto set = decode_acceptance_set(set_plain);
  EXPECT_FALSE(set.empty()) << state_name;
  EXPECT_EQ(encode_acceptance_set(set), set_plain) << state_name;
  const auto served = message::addressed(set_plain, [](std::span<const uint8_t> bytes) { return decode_acceptance_set(bytes); });
  EXPECT_FALSE(served.space.has_value()) << state_name;
  for (const auto& certificate : set) {
    const auto alone = encode_acceptance(certificate);
    EXPECT_EQ(decode_acceptance(alone), certificate) << state_name;
    EXPECT_FALSE(message::addressed(alone, [](std::span<const uint8_t> bytes) { return decode_acceptance(bytes); }).space.has_value()) << state_name;
  }

  const auto record_plain = open_file(key, checkpoint_magic, checkpoint_magic, checkpoint_file);
  const auto record = decode_record(record_plain);
  EXPECT_EQ(encode_record(record), record_plain) << state_name;

  size_t frames = 0;
  for (const auto& plain : history_plaintexts(history_file, key)) {
    const auto entry = decode_history_entry(plain);
    EXPECT_EQ(encode_history_entry(entry), plain) << state_name;
    EXPECT_FALSE(message::addressed(plain, [](std::span<const uint8_t> bytes) { return decode_history_entry(bytes); }).space.has_value()) << state_name;
    ++frames;
  }
  EXPECT_GT(frames, 0u) << state_name;
}

TEST(HeadsWireCheckedIn, TheFormsAreWhatRealNodesWrote) {
  test::TestPorts ports;
  const auto key = fixture_key(ports.files());
  for (const auto* state : {"state-scratch", "branch", "delete"}) {
    const auto files = read_checked_in(state);
    expect_wire_forms_are_real(state, files.at("heads.meta"), files.at("checkpoint.meta"), files.at("history.log"), *key);
  }
}

class HeadsWireFixture : public testing::Test {
 protected:
  void SetUp() override {
    if (!std::filesystem::exists(macha_fixtures())) GTEST_SKIP() << "Macha's fixtures are not here: " << macha_fixtures();
  }
};

// Every state, a two-head heads.meta among them: a survey's reply is exactly that file's plaintext.
TEST_F(HeadsWireFixture, TheFormsAreWhatRealNodesWroteInEveryState) {
  test::TestPorts ports;
  const auto key = fixture_key(ports.files());
  for (const auto* state : {"state-scratch-0.93.4", "state-scratch-0.93.4-branch", "state-scratch-0.93.4-delete", "state-scratch-0.93.4-markers",
                            "state-scratch-0.93.4-truncated", "state-scratch-0.93.4-seed", "state-scratch-0.93.4-twoheads"}) {
    for (const auto* node : {"a", "b"}) {
      const auto directory = macha_fixtures() / state / node / "metadata";
      if (!std::filesystem::exists(directory / "heads.meta") || !std::filesystem::exists(directory / "checkpoint.meta") ||
          !std::filesystem::exists(directory / "history.log"))
        continue;
      expect_wire_forms_are_real(std::string(state) + "/" + node, read_file(directory / "heads.meta"), read_file(directory / "checkpoint.meta"),
                                 read_file(directory / "history.log"), *key);
    }
  }
  const auto two =
      decode_acceptance_set(open_file(*key, heads_magic, heads_magic, read_file(macha_fixtures() / "state-scratch-0.93.4-twoheads/a/metadata/heads.meta")));
  EXPECT_EQ(two.size(), 2u);
  EXPECT_EQ(two.front().generation, 4u);
}

// ---- Real history over Dannan -----------------------------------------------

// An owner's record held as bytes: the clock and the merge parents read from Macha's head section,
// nothing past it parsed. A delta is applied only where a whole frame of the same hash gives its
// result, as heads_replica_bytes_test.cpp does it (the plan's section 4.3).
struct OpaqueState {
  Bytes payload;
};

HeadFields opaque_fields(std::span<const uint8_t> payload) {
  static const Bytes genesis{'D', 'H', 'T', 'M', 'G', 'E', 'N', '1'};
  if (std::equal(payload.begin(), payload.end(), genesis.begin(), genesis.end())) return {};
  HeadFields out;
  out.floor = 1;
  Reader in(payload);
  const auto magic = in.view(8);
  const std::string form(magic.begin(), magic.end());
  if (form != "DHTMETB4" && form != "DHTMETB6" && form != "DHTMETB7" && form != "DHTMETB9") throw DecodeError("not a whole record");
  const auto voters = in.u32();
  (void)in.view(size_t{voters} * 16);
  (void)in.view(4 + 8);
  out.clock = decode_clock(in);
  (void)in.view(32);
  if (in.u8() != 0) (void)in.view(32);
  const auto garbage = in.u32();
  (void)in.view(size_t{garbage} * 56);
  if (in.u32() != 0 || in.u32() != 0) throw DecodeError("a status or reset section this test does not read");
  out.merge_parents = decode_merge_parents(in);
  return out;
}

class OpaqueCodec final : public Codec {
 public:
  Bytes genesis() const override { return Bytes{'D', 'H', 'T', 'M', 'G', 'E', 'N', '1'}; }
  State decode_full(std::span<const uint8_t> payload) const override {
    (void)opaque_fields(payload);
    return std::make_shared<const OpaqueState>(OpaqueState{Bytes(payload.begin(), payload.end())});
  }
  Bytes encode_full(const State& state) const override { return std::static_pointer_cast<const OpaqueState>(state)->payload; }
  std::optional<Bytes> encode_delta(const State&, const State&) const override { return std::nullopt; }
  void check_delta(std::span<const uint8_t>) const override {}
  State apply_delta(const State&, std::span<const uint8_t>, TreeNodeStore*) const override {
    throw DecodeError("only the owner's codec applies an owner's delta");
  }
  Bytes encode_after_delta(std::span<const uint8_t>, const State&) const override { throw DecodeError("only the owner's codec applies an owner's delta"); }
  HeadFields head_fields(const State& state) const override { return opaque_fields(std::static_pointer_cast<const OpaqueState>(state)->payload); }
  uint64_t resident_bytes(const State& state) const override { return std::static_pointer_cast<const OpaqueState>(state)->payload.size(); }
};

// Macha's magics are the parameters they are, here in a test.
ReplicaMagics owner_magics() { return {checkpoint_magic, journal_magic, history_magic, heads_magic, author_magic, set_aside_magic}; }

SpaceSpec opaque_spec() {
  SpaceSpec spec;
  spec.name = "test/opaque";
  spec.codec = std::make_shared<OpaqueCodec>();
  spec.magics = owner_magics();
  spec.seed_magic = Magic{'D', 'H', 'T', 'C', 'M', 'E', 'T', '1'};
  spec.unaddressed = true;
  return spec;
}

struct CapturedRequests {
  std::mutex mutex;
  std::map<dannan::net::MessageType, std::vector<Bytes>> asked;
  test::Interpose hook() {
    return [this](dannan::net::MessageType type, const dannan::membership::NodeRecord&,
                  const dannan::net::Message& request) -> std::optional<dannan::net::Handled> {
      std::lock_guard lock(mutex);
      asked[type].push_back(request.payload);
      return std::nullopt;
    };
  }
  std::vector<Bytes> of(dannan::net::MessageType type) {
    std::lock_guard lock(mutex);
    return asked[type];
  }
};

// The real history of each node of a state, whole frames carried between two Dagda nodes on an
// owner's names and in the one space that carries no id, captured at the receiver: what goes
// over Dannan is the frame's plaintext and a real certificate, byte for byte. `-truncated`'s two
// nodes hold differing histories; each frame the receiver asked for or was pushed is that frame.
TEST_F(HeadsWireFixture, RealHistoryCrossesTheWireAsItIs) {
  test::TestPorts ports;
  const auto key = fixture_key(ports.files());
  for (const auto* state : {"state-scratch-0.93.4-truncated", "state-scratch-0.93.4"}) {
    for (const auto* node : {"a", "b"}) {
      const auto directory = macha_fixtures() / state / node / "metadata";
      if (!std::filesystem::exists(directory / "history.log")) continue;
      std::map<Hash256, Bytes> frames;
      std::map<Hash256, HistoryEntry> entries;
      // In the file's order, as a node's own history is.
      std::vector<Hash256> in_order;
      for (const auto& plain : history_plaintexts(read_file(directory / "history.log"), *key)) {
        auto entry = decode_history_entry(plain);
        frames[entry.hash] = plain;
        in_order.push_back(entry.hash);
        entries[entry.hash] = std::move(entry);
      }
      const auto certificates = decode_acceptance_set(open_file(*key, heads_magic, heads_magic, read_file(directory / "heads.meta")));
      ASSERT_FALSE(certificates.empty());
      // A head reached by whole frames alone, so an opaque owner can hold it.
      std::optional<Acceptance> usable;
      for (const auto& certificate : certificates) {
        const auto found = entries.find(certificate.hash);
        if (found != entries.end() && found->second.body == HistoryEntry::Body::full) usable = certificate;
      }
      if (!usable) continue;

      const auto types = test::owner_types();
      CapturedRequests captured;
      Cluster cluster;
      ClusterNodeOptions options;
      options.spaces = {opaque_spec()};
      options.exchange.types = types;
      options.exchange.write_copies = 1;
      auto& from = cluster.add("from", options);
      auto& to = cluster.add("to", options);
      cluster.start_all();
      ASSERT_TRUE(wait_until([&] { return from.context().nodes().active().size() >= 2 && to.context().nodes().active().size() >= 2; }));
      to.interpose(captured.hook());

      auto& source = *from.dagda_node().spaces()->exchange(from.api().heads().id_of("test/opaque"));
      auto& target = *to.dagda_node().spaces()->exchange(to.api().heads().id_of("test/opaque"));
      // The node's own history, whole frames only, under this node's own seal.
      std::set<Hash256> held_before;
      std::map<Hash256, bool> parent_was_held;
      for (const auto& hash : in_order) {
        const auto& entry = entries.at(hash);
        if (entry.body != HistoryEntry::Body::full) continue;
        parent_was_held[hash] = held_before.contains(entry.previous);
        ASSERT_TRUE(source.space().replica().import_history(entry)) << hex(hash.bytes);
        held_before.insert(hash);
      }
      Acceptance certificate = *usable;
      ASSERT_TRUE(source.space().accept(certificate));
      ASSERT_EQ(source.space().replica().committed().hash, certificate.hash);

      // A publish: a put of the frame, then the certificate.
      dannan::membership::NodeRecord peer;
      for (const auto& record : from.context().nodes().active())
        if (record.id == to.id()) peer = record;
      const auto record = source.space().replica().committed();
      const auto published = source.publish_commit({from.context().nodes().self(), peer}, record, {}, FrameType::control);
      EXPECT_FALSE(published.stored_on.empty());
      // write_copies 1: this node alone. A repair offers it to every node present.
      source.repair_once();

      const auto has = captured.of(types.has_history_entry);
      for (const auto& asked : has) EXPECT_EQ(asked.size(), 32u) << "a has carries a hash and nothing after it";
      const auto puts = captured.of(types.put_history_entry);
      ASSERT_FALSE(puts.empty()) << state << "/" << node;
      for (const auto& put : puts) {
        const auto entry = decode_history_entry(put);
        const auto real = frames.find(entry.hash);
        ASSERT_NE(real, frames.end());
        auto expected = real->second;
        // The one byte Macha's import changes on the way in (metadata.cpp's import_history): a
        // whole record does not claim a predecessor it does not hold, and this opaque owner
        // leaves deltas out.
        constexpr size_t previous_known_at = 1 + 8 + 32 + 32;
        if (!parent_was_held.at(entry.hash)) expected[previous_known_at] = 0;
        EXPECT_EQ(put, expected) << "a put is the frame's plaintext";
      }
      const auto accepts = captured.of(types.accept_commit);
      ASSERT_FALSE(accepts.empty());
      EXPECT_EQ(message::decode_accept(accepts.back()).acceptance.hash, certificate.hash);
      for (const auto& accept : accepts) EXPECT_EQ(message::encode_accept(message::decode_accept(accept)), accept);

      EXPECT_EQ(target.space().replica().committed().hash, certificate.hash);
      EXPECT_EQ(target.space().replica().committed().payload, record.payload);
    }
  }
}

// The survey, on the wire, for a two-head state: the reply is the file's plaintext, and each head is
// asked for by hash. The heads stay two, as this space's owner gave no merge.
TEST_F(HeadsWireFixture, ASurveyOfTwoRealHeadsImportsBoth) {
  test::TestPorts ports;
  const auto key = fixture_key(ports.files());
  const auto directory = macha_fixtures() / "state-scratch-0.93.4-twoheads/a/metadata";
  if (!std::filesystem::exists(directory / "heads.meta")) GTEST_SKIP() << "no -twoheads fixture";
  const auto set_plain = open_file(*key, heads_magic, heads_magic, read_file(directory / "heads.meta"));
  const auto certificates = decode_acceptance_set(set_plain);
  ASSERT_EQ(certificates.size(), 2u);
  std::map<Hash256, HistoryEntry> entries;
  for (const auto& plain : history_plaintexts(read_file(directory / "history.log"), *key)) {
    auto entry = decode_history_entry(plain);
    entries[entry.hash] = std::move(entry);
  }
  for (const auto& certificate : certificates) {
    ASSERT_TRUE(entries.contains(certificate.hash));
    ASSERT_EQ(entries.at(certificate.hash).body, HistoryEntry::Body::full) << "the fixture's README says a has 5 full frames";
  }

  const auto types = test::owner_types();
  CapturedRequests at_from;
  Cluster cluster;
  ClusterNodeOptions options;
  options.spaces = {opaque_spec()};
  options.exchange.types = types;
  options.exchange.write_copies = 1;
  auto& from = cluster.add("from", options);
  auto& to = cluster.add("to", options);
  cluster.start_all();
  ASSERT_TRUE(wait_until([&] { return from.context().nodes().active().size() >= 2 && to.context().nodes().active().size() >= 2; }));

  auto& source = *from.dagda_node().spaces()->exchange(from.api().heads().id_of("test/opaque"));
  auto& target = *to.dagda_node().spaces()->exchange(to.api().heads().id_of("test/opaque"));
  for (const auto& [hash, entry] : entries) {
    if (entry.body == HistoryEntry::Body::full) {
      ASSERT_TRUE(source.space().replica().import_history(entry)) << hex(hash.bytes);
    }
  }
  for (const auto& certificate : certificates) ASSERT_TRUE(source.space().accept(certificate));
  ASSERT_EQ(source.space().replica().accepted_heads().size(), 2u);
  from.interpose(at_from.hook());

  // A read on the other node: the survey and the import, then a read that falls back to
  // the own head with two standing, as Macha's does while its merge cannot be made.
  try {
    (void)target.read_base();
    ADD_FAILURE() << "two heads stand and no merge was given";
  } catch (const HeadsNotReady& error) {
    EXPECT_NE(std::string(error.what()).find("gave no merge"), std::string::npos) << error.what();
  }
  EXPECT_EQ(target.space().replica().accepted_heads().size(), 2u);
  const auto asked = at_from.of(types.get_heads);
  ASSERT_FALSE(asked.empty());
  EXPECT_TRUE(asked.front().empty()) << "a survey carries nothing";
  std::set<Hash256> fetched;
  for (const auto& request : at_from.of(types.get_history_entry)) {
    EXPECT_EQ(request.size(), 32u);
    fetched.insert(message::decode_hash(request));
  }
  for (const auto& certificate : certificates) EXPECT_TRUE(fetched.contains(certificate.hash));
}

// An owner's merge whose answer is what a real Macha node's merge came to: the reconciler over it
// has only the two heads and those bytes, and what it mints is measured against what Macha minted.
class ReplayedMerge final : public heads::Merge {
 public:
  ReplayedMerge(Bytes payload, Bytes delta) : _payload(std::move(payload)), _delta(std::move(delta)) {}
  Result merge(const std::optional<State>&, const heads::MergeHeads&) const override {
    Result out;
    out.state = OpaqueCodec().decode_full(_payload);
    out.delta = _delta;
    return out;
  }

 private:
  const Bytes _payload;
  const Bytes _delta;
};

// The fold against Macha's own bytes. -branch: a fork merged by a delta. -markers: a standing conflict
// and a merge stored whole. Given the two heads and the merge's payload, the reconciler mints Macha's
// commit: its generation, its previous as the lower hash, so its hash, and one merge parent, the
// higher. The merge itself is the owner's; nothing here parses it past the fields it must name.
TEST_F(HeadsWireFixture, TheFoldMintsMachasOwnMergeFromItsTwoHeads) {
  test::TestPorts ports;
  const auto key = fixture_key(ports.files());
  size_t proved = 0;
  for (const auto* state : {"state-scratch-0.93.4-branch", "state-scratch-0.93.4-markers"}) {
    for (const auto* node : {"a", "b"}) {
      const auto directory = macha_fixtures() / state / node / "metadata";
      if (!std::filesystem::exists(directory / "history.log")) continue;
      std::map<Hash256, HistoryEntry> entries;
      const HistoryEntry* found = nullptr;
      for (const auto& plain : history_plaintexts(read_file(directory / "history.log"), *key)) {
        auto entry = decode_history_entry(plain);
        entries[entry.hash] = std::move(entry);
      }
      for (const auto& [hash, entry] : entries)
        if (!entry.merge_parents.empty() && (!found || entry.generation > found->generation)) found = &entry;
      if (!found) continue;
      ASSERT_EQ(found->merge_parents.size(), 1u) << state << " " << node << ": Macha's merge names one merge parent";
      EXPECT_LT(found->previous, found->merge_parents.front()) << state << " " << node << ": its previous is the lower hash";
      if (!entries.contains(found->previous) || !entries.contains(found->merge_parents.front())) continue;
      const auto& primary = entries.at(found->previous);
      const auto& secondary = entries.at(found->merge_parents.front());
      EXPECT_EQ(found->generation, std::max(primary.generation, secondary.generation) + 1) << state << " " << node;
      // The merge's record whole somewhere: its frame, or the checkpoint when it is the head.
      Bytes payload;
      Bytes delta;
      if (found->body == HistoryEntry::Body::full) {
        payload.assign(found->payload.begin(), found->payload.end());
      } else {
        delta.assign(found->payload.begin(), found->payload.end());
        const auto committed = decode_record(open_file(*key, checkpoint_magic, checkpoint_magic, read_file(directory / "checkpoint.meta")));
        if (committed.hash != found->hash) continue;
        EXPECT_LT(delta.size(), committed.payload.size()) << state << " " << node;
        payload.assign(committed.payload.begin(), committed.payload.end());
      }
      // A delta only applies under the owner's codec, so minting it here takes two whole parents.
      if (primary.body != HistoryEntry::Body::full || secondary.body != HistoryEntry::Body::full) continue;

      auto spec = opaque_spec();
      spec.merge = std::make_shared<ReplayedMerge>(payload, delta);
      ClusterNodeOptions options;
      options.spaces = {spec};
      options.exchange.types = test::owner_types();
      options.exchange.write_copies = 1;
      options.exchange.view_ttl = std::chrono::milliseconds(0);
      Cluster cluster;
      auto& from = cluster.add("from", options);
      from.start();
      auto& exchange = *from.dagda_node().spaces()->exchange(from.api().heads().id_of("test/opaque"));
      auto& replica = exchange.space().replica();
      for (const auto* parent : {&primary, &secondary}) {
        ASSERT_TRUE(replica.import_history(*parent)) << state << " " << node;
        ASSERT_TRUE(exchange.space().accept(Acceptance{parent->generation, parent->hash, 1, {from.id()}})) << state << " " << node;
      }
      ASSERT_EQ(replica.accepted_heads().size(), 2u) << state << " " << node;
      const auto minted = exchange.read_base().record;
      EXPECT_EQ(minted.generation, found->generation) << state << " " << node;
      EXPECT_EQ(minted.previous, found->previous) << state << " " << node;
      EXPECT_EQ(minted.hash, found->hash) << state << " " << node;
      EXPECT_EQ(minted.payload, payload) << state << " " << node;
      ASSERT_EQ(replica.accepted_heads().size(), 1u) << state << " " << node;
      EXPECT_EQ(replica.history_links(minted.hash)->merge_parents, found->merge_parents) << state << " " << node;
      std::cout << "BENCH name=heads.fixture.merge_minted state=" << state << " node=" << node << " generation=" << minted.generation
                << " delta=" << !delta.empty() << '\n';
      ++proved;
    }
  }
  std::cout << "BENCH name=heads.fixture.merges_minted ops=" << proved << '\n';
  EXPECT_GT(proved, 0u) << "no fixture held a merge over two whole frames";
}

// A space not the unaddressed one adds exactly its id, on every request, and reaches that space.
TEST(HeadsWire, AnotherSpacesMessagesCarryItsIdAndReachIt) {
  CapturedRequests captured;
  Cluster cluster;
  ClusterNodeOptions options;
  auto first = test::founded_spec("test/first");
  first.unaddressed = true;
  auto second = test::founded_spec("test/second");
  options.spaces = {first, second};
  options.exchange.write_copies = 2;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(wait_until([&] { return a.context().nodes().active().size() >= 2 && b.context().nodes().active().size() >= 2; }));
  b.interpose(captured.hook());
  const auto types = a.options().exchange.types;
  const auto first_id = a.api().heads().id_of("test/first");
  const auto second_id = a.api().heads().id_of("test/second");

  (void)a.dagda_node().spaces()->find(first_id)->converged();
  const auto first_gets = captured.of(types.get_heads).size();
  const auto first_puts = captured.of(types.put_commit);
  ASSERT_FALSE(first_puts.empty());
  for (const auto& put : first_puts) EXPECT_EQ(encode_history_entry(decode_history_entry(put)), put) << "no id on the unaddressed space";
  EXPECT_EQ(b.dagda_node().spaces()->find(second_id)->replica().committed_generation(), 1u) << "the first's commit reached only the first";
  EXPECT_EQ(b.dagda_node().spaces()->find(first_id)->replica().committed_generation(), 2u);

  (void)a.dagda_node().spaces()->find(second_id)->converged();
  const auto gets = captured.of(types.get_heads);
  ASSERT_GT(gets.size(), first_gets);
  EXPECT_EQ(gets.back(), Bytes(second_id.bytes.begin(), second_id.bytes.end()));
  const auto puts = captured.of(types.put_commit);
  ASSERT_GT(puts.size(), first_puts.size());
  const auto last = message::addressed(puts.back(), [](std::span<const uint8_t> bytes) { return decode_history_entry(bytes); });
  EXPECT_EQ(last.space, second_id);
  EXPECT_EQ(b.dagda_node().spaces()->find(second_id)->replica().committed_generation(), 2u);
}

// ---- Ordered work, on real nodes --------------------------------------------

Bytes a_full_entry(uint64_t generation) {
  HistoryEntry entry;
  entry.generation = generation;
  entry.hash = filled(static_cast<uint8_t>(generation));
  entry.body = HistoryEntry::Body::full;
  entry.payload = Bytes{1};
  return encode_history_entry(entry);
}

// C14. H26 on two real nodes: one peer's imports run in arrival order, one at a time, and a control
// commit call overtakes the queue. The scheduler's own proofs are Dannan's; this is that the types
// reach them. Answered in front of the handler, so the bytes need mean nothing.
TEST(HeadsExchange, ACommitOvertakesImportsAndOnePeersOrderHolds) {
  dannan::test::Gate first_running;
  std::mutex mutex;
  std::vector<std::string> ran;
  std::atomic_int active{0};
  std::atomic_int peak{0};
  Cluster cluster;
  dannan::test::GateOpener open_on_exit(first_running);
  ClusterNodeOptions options;
  options.exchange.write_copies = 1;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(wait_until([&] { return a.context().nodes().active().size() >= 2 && b.context().nodes().active().size() >= 2; }));
  const auto types = a.options().exchange.types;
  b.interpose(
      [&](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message& request) -> std::optional<dannan::net::Handled> {
        if (type != types.put_history_entry && type != types.accept_commit) return std::nullopt;
        const auto now = active.fetch_add(1) + 1;
        auto seen = peak.load();
        while (now > seen && !peak.compare_exchange_weak(seen, now)) {
        }
        std::string name;
        if (type == types.accept_commit) {
          name = "accept";
        } else {
          name = std::to_string(decode_history_entry(request.payload).generation);
        }
        {
          std::lock_guard lock(mutex);
          ran.push_back(name);
        }
        if (name == "1") first_running.enter_and_wait();
        active.fetch_sub(1);
        return dannan::net::Handled::processed(dannan::net::Message{store::message::bool_reply, store::message::encode_bool(true), {}});
      });

  dannan::membership::NodeRecord peer;
  for (const auto& record : a.context().nodes().active())
    if (record.id == b.id()) peer = record;
  auto& routes = a.context().routes();
  const auto executor = a.context().time().executor();
  std::vector<std::shared_ptr<std::promise<dannan::net::CallOutcome>>> pending;
  const auto send = [&](dannan::net::MessageType type, Bytes payload, FrameType frame) {
    auto done = std::make_shared<std::promise<dannan::net::CallOutcome>>();
    pending.push_back(done);
    (void)routes.call(peer, type, std::move(payload), frame, 10s, executor, [done](dannan::net::CallOutcome outcome) { done->set_value(std::move(outcome)); });
  };
  send(types.put_history_entry, a_full_entry(1), FrameType::speculative);
  ASSERT_TRUE(first_running.wait_for_entries(1));
  for (uint64_t generation = 2; generation <= 5; ++generation) send(types.put_history_entry, a_full_entry(generation), FrameType::speculative);
  // Give the queue its four: they wait on the first, and the accept is sent after them all.
  ASSERT_TRUE(wait_until([&] { return b.context().diagnostics().work.ordered_pending_jobs == 4; }, 5s));
  send(types.accept_commit, message::encode_accept({{9, filled(9), 1, {a.id()}}, {}}), FrameType::control);
  ASSERT_TRUE(wait_until([&] { return b.context().diagnostics().work.ordered_pending_jobs == 5; }, 5s));
  first_running.open();
  for (auto& done : pending) EXPECT_TRUE(done->get_future().get().reply.has_value());

  std::lock_guard lock(mutex);
  EXPECT_EQ(ran, (std::vector<std::string>{"1", "accept", "2", "3", "4", "5"}));
  EXPECT_EQ(peak.load(), 1);
}

// C27, H26. An ordered handler must not wait on an ordered call: a commit's replay on b fetches a's
// tree node with get_control_object, unordered, and it completes with a's ordered worker held.
TEST(HeadsExchange, ACommitWhoseReplayNeedsANodeFromTheSamePeerCompletes) {
  dannan::test::Gate a_held;
  Cluster cluster;
  dannan::test::GateOpener open_on_exit(a_held);
  ClusterNodeOptions options;
  // Past one leaf, so a commit's path can run through a node the peer has not read.
  test::NeutralEntries entries;
  for (int i = 0; i < 2000; ++i) entries["k" + std::to_string(1000 + i)] = test::make_group(1);
  auto spec = test::founded_spec("test/neutral");
  spec.founding = test::neutral_founding(std::move(entries));
  options.spaces = {spec};
  options.exchange.joiner = true;
  options.exchange.write_copies = 1;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(wait_until([&] { return a.context().nodes().active().size() >= 2 && b.context().nodes().active().size() >= 2; }));
  const auto id = a.api().heads().id_of("test/neutral");
  auto& space_a = *a.dagda_node().spaces()->find(id);
  auto& space_b = *b.dagda_node().spaces()->find(id);
  auto& exchange_a = *a.dagda_node().spaces()->exchange(id);
  const auto write = [&](const std::string& key) {
    (void)space_a.mutate_delta(test::neutral_mutation([&](test::NeutralEditing& editing) { editing.delta.upsert_keys[key] = test::make_group(1); }));
  };
  ASSERT_TRUE(wait_until(
      [&] {
        try {
          write("k1000x");
          return true;
        } catch (const HeadsNotReady&) {
          return false;
        }
      },
      10s));
  ASSERT_TRUE(exchange_a.wait_replicated(10s));
  ASSERT_EQ(space_b.replica().committed().hash, space_a.replica().committed().hash);

  // a's ordered worker is held by a request from b.
  const auto types = a.options().exchange.types;
  a.interpose([&](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
    if (type == types.put_history_entry) a_held.enter_and_wait();
    return std::nullopt;
  });
  dannan::membership::NodeRecord peer_a;
  for (const auto& record : b.context().nodes().active())
    if (record.id == a.id()) peer_a = record;
  auto held = std::make_shared<std::promise<dannan::net::CallOutcome>>();
  (void)b.context().routes().call(peer_a, types.put_history_entry, a_full_entry(1), FrameType::control, 10s, b.context().time().executor(),
                                  [held](dannan::net::CallOutcome outcome) { held->set_value(std::move(outcome)); });
  ASSERT_TRUE(a_held.wait_for_entries(1));

  const auto fetches_before = a.calls_of(store::message::get_control_object);
  write("k2999x");
  const auto head = space_a.replica().committed();
  // A delta, with its tree's new nodes on a alone until b's replay asks for them.
  const auto links = space_a.replica().history_links(head.hash);
  ASSERT_TRUE(links.has_value());
  EXPECT_EQ(links->body, HistoryEntry::Body::delta);
  ASSERT_TRUE(wait_until([&] { return space_b.replica().committed().hash == head.hash; }, 15s));
  EXPECT_GT(a.calls_of(store::message::get_control_object), fetches_before);
  EXPECT_EQ(a_held.entered(), 1u);
}

// Two nodes of one space, b a joiner, where b learns of a's commits by its own reads alone: it takes
// no push, and a gives its history as whole records, as a merge's is. From a delta b would rebuild the
// tree's new nodes, and taking the head would be right. Which tree nodes a gives is the case's.
class AuthorAlone {
 public:
  using Refuses = std::function<bool(const ObjectId&)>;

  // `wall` dates both nodes' files; `b_files` are what b's stores write through. Both outlive this.
  explicit AuthorAlone(const dannan::contract::WallClock* wall = nullptr, store::LocalStoreFiles* b_files = nullptr) {
    ClusterNodeOptions options;
    options.wall = wall;
    // Past one leaf, so a commit's path has nodes of its own.
    test::NeutralEntries entries;
    for (int i = 0; i < 2000; ++i) entries["k" + std::to_string(1000 + i)] = test::make_group(1);
    auto spec = test::founded_spec("test/neutral");
    spec.founding = test::neutral_founding(std::move(entries));
    options.spaces = {spec};
    options.exchange.joiner = true;
    options.exchange.write_copies = 1;
    _a = &_cluster.add("a", options);
    options.store_files = b_files;
    _b = &_cluster.add("b", options);
  }

  // Both up, holding one head past the founding; then b is cut off from a's pushes.
  void start() {
    _cluster.start_all();
    ASSERT_TRUE(wait_until([&] { return _a->context().nodes().active().size() >= 2 && _b->context().nodes().active().size() >= 2; }));
    const auto id = _a->api().heads().id_of("test/neutral");
    _id = id;
    _space_a = _a->dagda_node().spaces()->find(id);
    _space_b = _b->dagda_node().spaces()->find(id);
    ASSERT_TRUE(wait_until([&] { return writes(a(), "k1000x"); }, 10s)) << refused;
    ASSERT_TRUE(_a->dagda_node().spaces()->exchange(id)->wait_replicated(10s));
    const auto held = a().replica().committed().hash;
    ASSERT_EQ(b().replica().committed().hash, held);
    // A joiner fetches its first tree as it reads it: all of it here, so that what b lacks later is
    // only what a's next commits made.
    std::vector<ObjectId> tree;
    ASSERT_NO_THROW(b().spec().tree->collect_nodes(root(held), *b().reader(), tree));

    const auto types = ExchangeOptions{}.types;
    _a->interpose([this, types](dannan::net::MessageType type, const dannan::membership::NodeRecord&,
                                const dannan::net::Message& ask) -> std::optional<dannan::net::Handled> {
      if (type == store::message::get_control_object) {
        std::lock_guard lock(_mutex);
        if (!_refuses || !_refuses(store::message::decode_id(ask.payload))) return std::nullopt;
        return dannan::net::Handled::failed(503, "refused", "the test's author does not give this tree node");
      }
      if (type != types.get_history_entry) return std::nullopt;
      const auto asked = message::addressed(ask.payload, [](std::span<const uint8_t> bytes) { return message::decode_hash(bytes); });
      const auto whole = a().replica().full_history_record(asked.form);
      if (!whole) return std::nullopt;
      return dannan::net::Handled::processed(dannan::net::Message{types.history_entry_reply, encode_history_entry(*whole), {}});
    });
    _b->interpose([this, types](dannan::net::MessageType type, const dannan::membership::NodeRecord&,
                                const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
      if (type == types.accept_commit && _takes_offers.load()) return std::nullopt;
      if (type == store::message::put_control_object || type == store::message::repeat_claims || type == types.put_history_entry || type == types.put_commit ||
          type == types.accept_commit)
        return dannan::net::Handled::failed(503, "refused", "the test's reader takes no push");
      return std::nullopt;
    });
  }

  Space& a() { return *_space_a; }
  Space& b() { return *_space_b; }
  ClusterNode& author() { return *_a; }
  ClusterNode& reader() { return *_b; }

  void refuse(Refuses refuses) {
    std::lock_guard lock(_mutex);
    _refuses = std::move(refuses);
  }

  bool writes(Space& space, const std::string& key, const test::NeutralItem& item = test::make_group(1)) {
    try {
      (void)space.mutate_delta(test::neutral_mutation([&](test::NeutralEditing& editing) { editing.delta.upsert_keys[key] = item; }));
      return true;
    } catch (const std::exception& error) {
      refused = error.what();
      return false;
    }
  }

  // A read on b, which may be short or refused.
  void read() {
    try {
      (void)b().converged();
    } catch (const HeadsNotReady&) {
    }
  }

  // One answered from the view b had before the commit says nothing: reads until b has heard of
  // the head, and once more.
  bool read_until_heard(const Hash256& head) {
    const bool heard = wait_until(
        [&] {
          read();
          return b().replica().history_contains(head);
        },
        10s);
    read();
    return heard;
  }

  // Offers b a head a holds, as a's publishing does once b has its record. b's answer, or nothing
  // where it gave none.
  std::optional<bool> offer(const Hash256& head) {
    _takes_offers.store(true);
    auto& exchange = *_a->dagda_node().spaces()->exchange(_id);
    const auto held = exchange.certificates();
    const auto found = std::find_if(held.begin(), held.end(), [&](const Acceptance& one) { return one.hash == head; });
    if (found == held.end()) return std::nullopt;
    for (const auto& peer : _a->context().nodes().active()) {
      if (peer.id != _b->id()) continue;
      auto answered = std::make_shared<std::promise<dannan::net::CallOutcome>>();
      (void)_a->context().routes().call(peer, ExchangeOptions{}.types.accept_commit, message::with_space(message::encode_accept({*found, {}}), _id),
                                        FrameType::control, 10s, _a->context().time().executor(),
                                        [answered](dannan::net::CallOutcome outcome) { answered->set_value(std::move(outcome)); });
      const auto outcome = answered->get_future().get();
      if (!outcome.reply) return std::nullopt;
      return store::message::decode_bool(outcome.reply->payload);
    }
    return std::nullopt;
  }

  // The tree of a head a holds.
  ObjectId root(const Hash256& head) { return *a().codec()->head_fields(a().replica().materialized(head)->state).root; }

  std::string refused;

 private:
  std::mutex _mutex;
  Refuses _refuses;
  std::atomic_bool _takes_offers{false};
  SpaceId _id;
  Space* _space_a = nullptr;
  Space* _space_b = nullptr;
  Cluster _cluster;
  ClusterNode* _a = nullptr;
  ClusterNode* _b = nullptr;
};

// A commit's new tree nodes are on its author alone until a peer asks for them. A read that learns of
// such a head must not take it for this node's own until it holds them: the author may go for good, and
// the space would then refuse every write whose path runs through a node nobody has.
TEST(HeadsExchange, AReadDoesNotAdoptAHeadWhoseTreeNodesItCannotHave) {
  AuthorAlone nodes;
  ASSERT_NO_FATAL_FAILURE(nodes.start());
  const auto before = nodes.b().replica().committed();
  nodes.refuse([](const ObjectId&) { return true; });
  ASSERT_TRUE(nodes.writes(nodes.a(), "k2999x")) << nodes.refused;
  const auto head = nodes.a().replica().committed();
  ASSERT_NE(head.hash, before.hash);

  ASSERT_TRUE(nodes.read_until_heard(head.hash)) << "no read learned of the head, so this case shows nothing";
  EXPECT_FALSE(nodes.b().hold_introduced(head.hash)) << "b has the head's tree without its author, so this case shows nothing";
  EXPECT_EQ(nodes.b().replica().committed().hash, before.hash);

  nodes.author().stop();
  EXPECT_TRUE(wait_until([&] { return nodes.writes(nodes.b(), "k2999y"); }, 15s)) << nodes.refused;
}

// The head left is not set aside: once its nodes can be had, a read takes it.
TEST(HeadsExchange, AHeadLeftForItsTreeIsTakenOnceTheTreeCanBeHad) {
  AuthorAlone nodes;
  ASSERT_NO_FATAL_FAILURE(nodes.start());
  const auto before = nodes.b().replica().committed();
  nodes.refuse([](const ObjectId&) { return true; });
  ASSERT_TRUE(nodes.writes(nodes.a(), "k2999x")) << nodes.refused;
  const auto head = nodes.a().replica().committed();
  ASSERT_TRUE(nodes.read_until_heard(head.hash));
  ASSERT_EQ(nodes.b().replica().committed().hash, before.hash);

  nodes.refuse({});
  EXPECT_TRUE(wait_until(
      [&] {
        nodes.read();
        return nodes.b().replica().committed().hash == head.hash;
      },
      10s));
  EXPECT_TRUE(nodes.b().hold_introduced(head.hash));
}

// A member counted for a head answers for all its changed keys hold, and what they hold may have stood
// here unread past the grace: a key written again names the same objects, and beneath its record the
// same nodes. Its yes makes each young first, and so does a read that takes the head.
TEST(HeadsExchange, AHeadTakenMakesWhatItsChangedKeysHoldYoungHere) {
  for (const bool offered : {true, false}) {
    SCOPED_TRACE(offered ? "offered" : "read");
    dannan::test::SteppedWall wall{test::TestPorts{}.wall().unix_ms()};
    AuthorAlone nodes(&wall);
    ASSERT_NO_FATAL_FAILURE(nodes.start());
    const auto data = test::pattern(4096, 31);
    const auto control = test::pattern(4096, 32);
    for (auto* node : {&nodes.author(), &nodes.reader()}) {
      ASSERT_TRUE(node->data().put(store::object_id(data), data));
      ASSERT_TRUE(node->control().put(store::object_id(control), control));
    }
    // Enough references for a child sequence, over the two objects.
    auto item = test::make_item(1, 600);
    for (size_t i = 0; i < item.refs.size(); ++i) {
      item.refs[i].control = i % 2 == 1;
      item.refs[i].id = store::object_id(item.refs[i].control ? control : data);
    }
    MemoryTreeNodeStore alone;
    const auto tree = test::neutral_tree();
    const auto lone = tree.build({{"k1500", item}}, alone);
    std::vector<ObjectId> beneath;
    tree.collect_nodes(lone, alone, beneath);
    std::erase(beneath, lone);
    ASSERT_FALSE(beneath.empty());

    ASSERT_TRUE(nodes.writes(nodes.a(), "k1500", item)) << nodes.refused;
    const auto first = nodes.a().replica().committed();
    ASSERT_TRUE(nodes.read_until_heard(first.hash));
    ASSERT_TRUE(wait_until(
        [&] {
          nodes.read();
          return nodes.b().replica().committed().hash == first.hash;
        },
        10s));

    // Written again with the same objects; b hears of it and cannot take it yet.
    nodes.refuse([](const ObjectId&) { return true; });
    ASSERT_TRUE(nodes.writes(nodes.a(), "k1500", item)) << nodes.refused;
    const auto head = nodes.a().replica().committed();
    ASSERT_NE(head.hash, first.hash);
    ASSERT_TRUE(nodes.read_until_heard(head.hash));
    ASSERT_EQ(nodes.b().replica().committed().hash, first.hash);
    wall.advance(2h);
    auto& b = nodes.reader();
    ASSERT_TRUE(b.data().older_than(store::object_id(data), 1h));
    ASSERT_TRUE(b.control().older_than(store::object_id(control), 1h));
    for (const auto& id : beneath) ASSERT_TRUE(b.control().older_than(id, 1h)) << "b does not hold the key's own nodes, so this case shows nothing";

    nodes.refuse({});
    if (offered) {
      ASSERT_EQ(nodes.offer(head.hash), std::optional<bool>(true));
    } else {
      ASSERT_TRUE(wait_until(
          [&] {
            nodes.read();
            return nodes.b().replica().committed().hash == head.hash;
          },
          10s));
    }
    EXPECT_FALSE(b.data().older_than(store::object_id(data), 1h));
    EXPECT_FALSE(b.control().older_than(store::object_id(control), 1h));
    for (const auto& id : beneath) EXPECT_FALSE(b.control().older_than(id, 1h));
  }
}

// One that cannot make young what the head names says no: a yes would count it as a holder of what its
// own collector may take. Once it can, it says yes.
TEST(HeadsExchange, AHeadWhoseControlCannotBeMadeYoungIsNotTaken) {
  dannan::test::SteppedWall wall{test::TestPorts{}.wall().unix_ms()};
  test::InterposedLocalStoreFiles files;
  AuthorAlone nodes(&wall, &files);
  ASSERT_NO_FATAL_FAILURE(nodes.start());
  // Past the packing size, so its age is its file's time and a tree node's is not.
  const auto control = test::pattern(store::ControlStoreOptions{}.pack_threshold + 1, 33);
  const auto id = store::object_id(control);
  for (auto* node : {&nodes.author(), &nodes.reader()}) ASSERT_TRUE(node->control().put(id, control));
  ASSERT_FALSE(nodes.reader().control().is_packed(id));
  auto item = test::make_item(1, 1);
  item.refs.front().control = true;
  item.refs.front().id = id;

  const auto before = nodes.b().replica().committed();
  nodes.refuse([](const ObjectId&) { return true; });
  ASSERT_TRUE(nodes.writes(nodes.a(), "k1500", item)) << nodes.refused;
  const auto head = nodes.a().replica().committed();
  ASSERT_TRUE(nodes.read_until_heard(head.hash));
  ASSERT_EQ(nodes.b().replica().committed().hash, before.hash);
  wall.advance(2h);
  nodes.refuse({});

  files.refuse_times(true);
  EXPECT_EQ(nodes.offer(head.hash), std::optional<bool>(false));
  EXPECT_EQ(nodes.b().replica().committed().hash, before.hash);
  EXPECT_TRUE(nodes.reader().control().older_than(id, 1h));

  files.refuse_times(false);
  EXPECT_EQ(nodes.offer(head.hash), std::optional<bool>(true));
  EXPECT_FALSE(nodes.reader().control().older_than(id, 1h));
}

// Two commits missed, and the node not to be had is of the first: the last one's own nodes are all
// here, and the tree still is not.
TEST(HeadsExchange, AReadDoesNotAdoptAHeadWhoseTreeLacksANodeOfACommitItMissed) {
  AuthorAlone nodes;
  ASSERT_NO_FATAL_FAILURE(nodes.start());
  const auto before = nodes.b().replica().committed();
  auto& a = nodes.a();
  const auto introduced = [&](const Hash256& from, const Hash256& to) {
    std::vector<ObjectId> out;
    a.spec().tree->collect_changes(nodes.root(from), nodes.root(to), *a.reader(), out);
    return std::set<ObjectId>(out.begin(), out.end());
  };
  // b hears of the first while nothing is given, and leaves it.
  nodes.refuse([](const ObjectId&) { return true; });
  ASSERT_TRUE(nodes.writes(a, "k2999x")) << nodes.refused;
  const auto first = a.replica().committed();
  ASSERT_TRUE(nodes.read_until_heard(first.hash));
  ASSERT_EQ(nodes.b().replica().committed().hash, before.hash);
  ASSERT_TRUE(nodes.writes(a, "k1000y")) << nodes.refused;
  const auto last = a.replica().committed();
  ASSERT_EQ(last.previous, first.hash);
  const auto of_first = introduced(before.hash, first.hash);
  const auto of_last = introduced(first.hash, last.hash);
  std::vector<ObjectId> tree;
  a.spec().tree->collect_nodes(nodes.root(last.hash), *a.reader(), tree);
  std::set<ObjectId> kept_back;
  for (const auto& id : tree)
    if (of_first.contains(id) && !of_last.contains(id)) kept_back.insert(id);
  ASSERT_FALSE(kept_back.empty()) << "the last tree has no node of the first commit's alone, so this case shows nothing";
  nodes.refuse([kept_back](const ObjectId& id) { return kept_back.contains(id); });

  ASSERT_TRUE(nodes.read_until_heard(last.hash));
  EXPECT_TRUE(nodes.b().hold_introduced(last.hash)) << "the last commit's own nodes are not all here, so this case shows no more than the one before";
  EXPECT_EQ(nodes.b().replica().committed().hash, before.hash);
  // Nor does b say yes to it when a offers it, which would count b among its holders.
  EXPECT_EQ(nodes.offer(last.hash), std::optional<bool>(false));
  EXPECT_EQ(nodes.b().replica().committed().hash, before.hash);

  nodes.author().stop();
  EXPECT_TRUE(wait_until([&] { return nodes.writes(nodes.b(), "k2999y"); }, 15s)) << nodes.refused;
}

}  // namespace
}  // namespace dagda::heads
