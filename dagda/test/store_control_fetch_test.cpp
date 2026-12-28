//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Requirement S29: pulling a CONTROL object from a peer. From Macha's
// tests/test_root_parts.cpp (808fa0f), on real Dannan nodes: a peer Macha's fake
// answered by hand is a node whose requests the case interposes on, and a peer
// Macha's fake refused to place is a node that has stopped, its record still
// active (a long dead_after keeps it so).

#include <gtest/gtest.h>

#include <cerrno>
#include <chrono>
#include <future>
#include <string>
#include <vector>

#include "dagda/ledger/retention.h"
#include "dagda/store/control_objects.h"
#include "dagda/store/messages.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/root.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/contract/names.h"
#include "dannan/test/fixtures/gate.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::store {
namespace {

using namespace std::chrono_literals;
using dannan::net::Handled;
using dannan::net::Message;
using dannan::net::MessageType;
using dannan::sched::FrameType;
using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;
using test::pattern;
using test::wait_until;

// Dagda's reply types carry no name to log: a reply of another type is logged
// by number, as Dannan writes one, where Macha's logged the name.
const auto reply_type_ok = "reply type " + dannan::contract::number_text(static_cast<uint64_t>(dannan::net::message::ok));

// The one warning a failed pull logs, or empty.
std::string unavailable_line(ClusterNode& node) {
  for (const auto& line : node.log().lines())
    if (line.find("control object unavailable") != std::string::npos) return line;
  return {};
}

Handled control_reply(const ObjectId& id, std::span<const uint8_t> bytes) {
  return Handled::processed(Message{message::control_object_reply, message::encode_control_object(id, bytes, {}), {}});
}

// Answers every get_control_object with `answer`.
test::Interpose answering(std::function<Handled()> answer) {
  return [answer = std::move(answer)](MessageType type, const dannan::membership::NodeRecord&, const Message&) -> std::optional<Handled> {
    if (type == message::get_control_object) return answer();
    return std::nullopt;
  };
}

// Macha: test_control_fetch_stores_only_the_object_it_asked_for. A peer's answer
// is stored only when it is the object asked for: the right reply, naming the
// id, with bytes that hash to it. Each other answer leaves the store without
// the object and is named as the failure. Asked once, at speculative priority.
TEST(StoreControlFetch, StoresOnlyTheObjectItAskedFor) {
  const auto bytes = pattern(4096, 7);
  const auto id = object_id(bytes);
  const auto other = pattern(4096, 8);

  {
    Cluster cluster;
    auto& alone = cluster.add("alone");
    alone.start();
    ControlObjectFetch fetch(alone.context(), alone.control(), alone.claims(), alone.data().claim_locks());
    EXPECT_FALSE(fetch.pull(id, {}));
    EXPECT_NE(unavailable_line(alone).find("peers_asked=0 last_failure=no active peer"), std::string::npos) << unavailable_line(alone);
  }

  struct Case {
    const char* what;
    std::function<Handled()> answer;
    std::string failure;
  };
  const std::vector<Case> cases{
      {"another reply type", [] { return Handled::processed(); }, ": " + reply_type_ok},
      {"another object's id", [&] { return control_reply(object_id(other), other); }, ": integrity failure"},
      {"bytes that do not hash to the id", [&] { return control_reply(id, other); }, ": integrity failure"},
      {"a truncated reply", [&] { return Handled::processed(Message{message::control_object_reply, Bytes(id.bytes.begin(), id.bytes.end()), {}}); }, ": "},
  };
  for (const auto& one : cases) {
    SCOPED_TRACE(one.what);
    Cluster cluster;
    auto& asker = cluster.add("asker");
    auto& peer = cluster.add("peer");
    cluster.start_all();
    ASSERT_TRUE(cluster.converged());
    peer.interpose(answering(one.answer));
    ControlObjectFetch fetch(asker.context(), asker.control(), asker.claims(), asker.data().claim_locks());
    size_t observed = 0;
    EXPECT_FALSE(fetch.pull(id, [&](uint64_t, std::chrono::steady_clock::duration) { ++observed; }));
    EXPECT_EQ(observed, 0u);
    EXPECT_FALSE(asker.control().valid(id));
    const auto line = unavailable_line(asker);
    EXPECT_NE(line.find("peers_asked=1 last_failure=127.0.0.1" + one.failure), std::string::npos) << line;
    EXPECT_EQ(peer.calls_of(message::get_control_object), 1u);
    EXPECT_EQ(peer.frames_of(message::get_control_object), std::set<FrameType>{FrameType::speculative});
  }
}

// Macha: test_control_fetch_passes_over_a_failing_peer. A peer that cannot be
// reached, and one that refuses, are passed over for one that answers; the
// object is then local, the observer is told its size once, and a second pull
// asks nobody. The same through the interface a replay holds, with no observer.
TEST(StoreControlFetch, PassesOverAFailingPeer) {
  const auto bytes = pattern(8192, 9);
  const auto id = object_id(bytes);

  {
    Cluster cluster(10min);
    auto& asker = cluster.add("asker");
    auto& dead = cluster.add("dead");
    cluster.start_all();
    ASSERT_TRUE(cluster.converged());
    dead.stop();
    ControlObjectFetch fetch(asker.context(), asker.control(), asker.claims(), asker.data().claim_locks());
    ControlObjectSource& source = fetch;
    EXPECT_FALSE(source.ensure_control_local(id));
    const auto line = unavailable_line(asker);
    EXPECT_NE(line.find("peers_asked=1 last_failure=127.0.0.1: "), std::string::npos) << line;
  }

  Cluster cluster(10min);
  auto& asker = cluster.add("asker");
  auto& dead = cluster.add("dead");
  auto& refusing = cluster.add("refusing");
  auto& holder = cluster.add("holder");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  // Peers are asked in roster order; here the holder is asked last, whatever
  // that order is, because only it answers and the others must be passed.
  const auto second = pattern(4096, 11);
  ASSERT_TRUE(holder.control().put(id, bytes));
  ASSERT_TRUE(holder.control().put(object_id(second), second));
  refusing.interpose(answering([] { return Handled::failed(404, "not_found", "control object not found"); }));
  dead.stop();

  ControlObjectFetch fetch(asker.context(), asker.control(), asker.claims(), asker.data().claim_locks());
  ControlObjectSource& source = fetch;
  std::vector<uint64_t> observed;
  ASSERT_TRUE(fetch.pull(id, [&](uint64_t size, std::chrono::steady_clock::duration) { observed.push_back(size); }));
  EXPECT_EQ(observed, std::vector<uint64_t>{bytes.size()});
  EXPECT_TRUE(asker.control().valid(id));
  EXPECT_EQ(asker.control().get(id), std::optional<Bytes>{bytes});
  EXPECT_EQ(holder.calls_of(message::get_control_object), 1u);
  EXPECT_LE(refusing.calls_of(message::get_control_object), 1u);

  const auto refused = refusing.calls_of(message::get_control_object);
  const auto held = holder.calls_of(message::get_control_object);
  EXPECT_TRUE(source.ensure_control_local(id));
  EXPECT_EQ(refusing.calls_of(message::get_control_object), refused);
  EXPECT_EQ(holder.calls_of(message::get_control_object), held);

  EXPECT_TRUE(source.ensure_control_local(object_id(second)));
  EXPECT_EQ(asker.control().get(object_id(second)), std::optional<Bytes>{second});
}

// The order Macha's case pinned: a failing peer ahead of the holder is asked,
// once, and passed over.
TEST(StoreControlFetch, AFailingPeerAheadOfTheHolderIsAskedOnceAndPassed) {
  const auto bytes = pattern(8192, 12);
  const auto id = object_id(bytes);
  Cluster cluster;
  auto& asker = cluster.add("asker");
  auto& one = cluster.add("one");
  auto& two = cluster.add("two");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  std::vector<dannan::identity::NodeId> order;
  for (const auto& record : asker.context().nodes().active())
    if (record.id != asker.id()) order.push_back(record.id);
  ASSERT_EQ(order.size(), 2u);
  auto& failing = order[0] == one.id() ? one : two;
  auto& holder = order[0] == one.id() ? two : one;
  ASSERT_TRUE(holder.control().put(id, bytes));
  failing.interpose(answering([] { return Handled::failed(503, "busy", "try later"); }));

  ControlObjectFetch fetch(asker.context(), asker.control(), asker.claims(), asker.data().claim_locks());
  EXPECT_TRUE(fetch.pull(id, {}));
  EXPECT_EQ(failing.calls_of(message::get_control_object), 1u);
  EXPECT_EQ(holder.calls_of(message::get_control_object), 1u);
}

// Macha: test_control_fetch_fails_when_the_store_cannot_take_the_object. A good
// answer the control store cannot take is a failure, not a success. It arrived,
// so the transfer is observed; it is not local.
TEST(StoreControlFetch, FailsWhenTheStoreCannotTakeTheObject) {
  const auto bytes = pattern(256 * 1024, 10);
  const auto id = object_id(bytes);
  Cluster cluster;
  ClusterNodeOptions small;
  small.control.limit = 64 * 1024;
  auto& asker = cluster.add("asker", small);
  auto& holder = cluster.add("holder");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  ASSERT_TRUE(holder.control().put(id, bytes));

  ControlObjectFetch fetch(asker.context(), asker.control(), asker.claims(), asker.data().claim_locks());
  size_t observed = 0;
  EXPECT_FALSE(fetch.pull(id, [&](uint64_t, std::chrono::steady_clock::duration) { ++observed; }));
  EXPECT_EQ(observed, 1u);
  EXPECT_FALSE(asker.control().valid(id));
  const auto line = unavailable_line(asker);
  EXPECT_NE(line.find("last_failure=local control store put failed"), std::string::npos) << line;
}

// `node` takes every get_control_object and never answers it while the gate is shut, as a peer
// cut off by a split does.
void never_answers(ClusterNode& node, dannan::test::Gate& gate) {
  node.interpose([&gate](MessageType type, const dannan::membership::NodeRecord&, const Message&) -> std::optional<Handled> {
    if (type == message::get_control_object) gate.enter_and_wait();
    return std::nullopt;
  });
}

// The finding (2026-12-02): a peer's history push applied in its handler fetched a missing tree
// node one peer after another, each for the call deadline, so a cut peer held the handler five
// minutes. The bounded pull asks every peer at once, at the frame it is given, and keeps the copy
// the holder sends, however long the other peer keeps its ask.
TEST(StoreControlFetch, ABoundedPullTakesTheHoldersCopyWhileAnotherPeerNeverAnswers) {
  const auto bytes = pattern(8192, 13);
  const auto id = object_id(bytes);
  // Outlives the cluster: a held ask may still be leaving the gate after it opens.
  dannan::test::Gate gate;
  Cluster cluster;
  auto& asker = cluster.add("asker");
  auto& silent = cluster.add("silent");
  auto& holder = cluster.add("holder");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  ASSERT_TRUE(holder.control().put(id, bytes));
  dannan::test::GateOpener opener(gate);
  never_answers(silent, gate);
  // The holder answers once the silent peer holds its ask. The pull withdraws what is still
  // outstanding when it ends, so on a slow build the holder's answer could otherwise come before
  // the silent ask left, and the silent peer would never be asked (coverage, 2026-12-15).
  holder.interpose([&gate](MessageType type, const dannan::membership::NodeRecord&, const Message&) -> std::optional<Handled> {
    if (type == message::get_control_object) gate.wait_for_entries(1, 2000ms);
    return std::nullopt;
  });

  ControlObjectFetch fetch(asker.context(), asker.control(), asker.claims(), asker.data().claim_locks());
  std::vector<uint64_t> observed;
  const auto started = std::chrono::steady_clock::now();
  ASSERT_TRUE(fetch.pull_within(id, 2500ms, FrameType::control, [&](uint64_t size, std::chrono::steady_clock::duration) { observed.push_back(size); }));
  EXPECT_LT(std::chrono::steady_clock::now() - started, 2500ms);
  EXPECT_EQ(observed, std::vector<uint64_t>{bytes.size()});
  EXPECT_EQ(asker.control().get(id), std::optional<Bytes>{bytes});
  EXPECT_EQ(holder.calls_of(message::get_control_object), 1u);
  EXPECT_EQ(holder.frames_of(message::get_control_object), std::set<FrameType>{FrameType::control});
  EXPECT_TRUE(wait_until([&] { return gate.entered() >= 1; }, 10s)) << "the silent peer was never asked";
}

// With no peer answering, the bounded pull fails at its bound, not at the call deadline, and says
// so once.
TEST(StoreControlFetch, ABoundedPullFailsAtItsBoundWhenNoPeerAnswers) {
  const auto id = object_id(pattern(4096, 14));
  dannan::test::Gate gate;
  Cluster cluster;
  auto& asker = cluster.add("asker");
  auto& one = cluster.add("one");
  auto& two = cluster.add("two");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  dannan::test::GateOpener opener(gate);
  never_answers(one, gate);
  never_answers(two, gate);

  ControlObjectFetch fetch(asker.context(), asker.control(), asker.claims(), asker.data().claim_locks());
  const auto started = std::chrono::steady_clock::now();
  EXPECT_FALSE(fetch.pull_within(id, 500ms, FrameType::control, {}));
  const auto took = std::chrono::steady_clock::now() - started;
  EXPECT_GE(took, 400ms);
  EXPECT_LT(took, 5s);
  EXPECT_FALSE(asker.control().valid(id));
  const auto line = unavailable_line(asker);
  EXPECT_NE(line.find("peers_asked=2 bound_ms=500"), std::string::npos) << line;
}

// Only an answer that the peer does not hold the object counts as lacking it: a refusal, a copy
// that does not check and a copy the peer cannot read say nothing of the kind.
TEST(StoreControlFetch, ABoundedPullNamesOnlyThePeersThatSaidTheyDoNotHoldIt) {
  const auto bytes = pattern(256 * 1024, 16);
  const auto id = object_id(bytes);
  Cluster cluster;
  ClusterNodeOptions loose;
  loose.control.pack_threshold = 4096;
  auto& asker = cluster.add("asker");
  auto& without = cluster.add("without");
  auto& busy = cluster.add("busy");
  auto& wrong = cluster.add("wrong");
  auto& unreadable = cluster.add("unreadable", loose);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  busy.interpose(answering([] { return Handled::failed(503, "busy", "try later"); }));
  wrong.interpose(answering([&] { return control_reply(id, pattern(4096, 17)); }));
  ASSERT_TRUE(unreadable.control().put(id, bytes));
  test::corrupt_object(unreadable.state() / "metadata-objects", id);

  ControlObjectFetch fetch(asker.context(), asker.control(), asker.claims(), asker.data().claim_locks());
  const auto local = fetch.fetch_within(id, 5s, FrameType::control, {});
  EXPECT_FALSE(local.held);
  EXPECT_EQ(local.asked.size(), 4u);
  EXPECT_TRUE(local.given_up.empty());
  EXPECT_EQ(local.lacking, std::vector<dannan::identity::NodeId>{without.id()});
}

// Repair's form asks in turn, so a member that lacks many objects takes one copy of each over the link and
// not one from every holder, and is told the bytes it is to pay for.
TEST(StoreControlFetch, APullInTurnTakesOneCopyThoughEveryPeerHoldsIt) {
  const auto bytes = pattern(8192, 21);
  const auto id = object_id(bytes);
  Cluster cluster;
  auto& asker = cluster.add("asker");
  auto& one = cluster.add("one");
  auto& two = cluster.add("two");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  ASSERT_TRUE(one.control().put(id, bytes));
  ASSERT_TRUE(two.control().put(id, bytes));

  ControlObjectFetch fetch(asker.context(), asker.control(), asker.claims(), asker.data().claim_locks());
  const auto local = fetch.pull_in_turn(id, 10s, {});
  EXPECT_TRUE(local.held) << local.why;
  EXPECT_EQ(local.bytes, bytes.size());
  EXPECT_EQ(asker.control().get(id), std::optional<Bytes>{bytes});
  EXPECT_EQ(one.calls_of(message::get_control_object) + two.calls_of(message::get_control_object), 1u);
}

// One bound over the whole of it, whatever each peer does: a silent peer asked first leaves time for the
// one after it.
TEST(StoreControlFetch, APullInTurnGivesASilentPeerOnlyItsPartOfTheBound) {
  const auto bytes = pattern(8192, 22);
  const auto id = object_id(bytes);
  dannan::test::Gate gate;
  Cluster cluster;
  auto& asker = cluster.add("asker");
  auto& one = cluster.add("one");
  auto& two = cluster.add("two");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  std::vector<dannan::identity::NodeId> order;
  for (const auto& record : asker.context().nodes().active())
    if (record.id != asker.id()) order.push_back(record.id);
  ASSERT_EQ(order.size(), 2u);
  auto& silent = order[0] == one.id() ? one : two;
  auto& holder = order[0] == one.id() ? two : one;
  ASSERT_TRUE(holder.control().put(id, bytes));
  dannan::test::GateOpener opener(gate);
  never_answers(silent, gate);

  ControlObjectFetch fetch(asker.context(), asker.control(), asker.claims(), asker.data().claim_locks());
  const auto local = fetch.pull_in_turn(id, 4s, {});
  EXPECT_TRUE(local.held) << local.why;
  EXPECT_EQ(local.asked.size(), 2u);
  EXPECT_EQ(silent.calls_of(message::get_control_object), 1u);
}

// Nobody answers: it ends at the bound, not at each peer's own, and names both. What cannot be had is the
// caller's to report, since repair asks for many.
TEST(StoreControlFetch, APullInTurnEndsAtItsBoundAndNamesTheSilent) {
  const auto id = object_id(pattern(4096, 23));
  dannan::test::Gate gate;
  Cluster cluster;
  auto& asker = cluster.add("asker");
  auto& one = cluster.add("one");
  auto& two = cluster.add("two");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  dannan::test::GateOpener opener(gate);
  never_answers(one, gate);
  never_answers(two, gate);

  ControlObjectFetch fetch(asker.context(), asker.control(), asker.claims(), asker.data().claim_locks());
  const auto started = std::chrono::steady_clock::now();
  const auto local = fetch.pull_in_turn(id, 600ms, {});
  EXPECT_LT(std::chrono::steady_clock::now() - started, 10s);
  EXPECT_FALSE(local.held);
  EXPECT_EQ(local.bytes, 0u);
  EXPECT_EQ(local.given_up.size(), 2u);
  EXPECT_TRUE(local.lacking.empty());
  EXPECT_EQ(asker.log().count(dannan::status::LogLevel::warn, "control object unavailable"), 0u);
}

// What nothing refers to leaves every holder (the maintainer, 2026-12-21), and a node frees only what was
// claimed there and released, so a copy brought here has the claims of the node that sent it: those of its
// own class, and by either form of the fetch.
TEST(StoreControlFetch, AFetchedCopyTakesItsSendersClaims) {
  Cluster cluster;
  auto& asker = cluster.add("asker");
  auto& holder = cluster.add("holder");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  dannan::identity::NodeId third;
  third.bytes.fill(0x33);
  for (const bool bounded : {false, true}) {
    SCOPED_TRACE(bounded ? "asked of every peer at once" : "asked in turn");
    const auto bytes = pattern(4096, bounded ? 18 : 19);
    const auto id = object_id(bytes);
    ASSERT_TRUE(holder.control().put(id, bytes));
    holder.claims().retain_batch(contract::RetentionClass::control, {id}, {holder.id(), 7});
    holder.claims().retain_batch(contract::RetentionClass::control, {id}, {third, 9});
    holder.claims().retain_batch(contract::RetentionClass::data, {id}, {asker.id(), 11});
    ASSERT_TRUE(bounded ? asker.store().ensure_control_local(id, 10s).held : asker.store().ensure_control_local(id));
    EXPECT_EQ(asker.control().get(id), std::optional<Bytes>{bytes});
    const std::map<dannan::identity::NodeId, uint64_t> claimed{{holder.id(), 7}, {third, 9}};
    EXPECT_EQ(asker.claims().claims(contract::RetentionClass::control, id).adds, claimed);
    EXPECT_FALSE(asker.claims().retained(contract::RetentionClass::data, id)) << "claimed as another class";
  }
}

// The form before the reply said its claims, the object alone: kept, it would be a copy no claim speaks for.
// Refused, saying what it lacks.
TEST(StoreControlFetch, AReplyThatDoesNotSayItsClaimsIsRefusedByName) {
  const auto bytes = pattern(4096, 20);
  const auto id = object_id(bytes);
  Cluster cluster;
  auto& asker = cluster.add("asker");
  auto& peer = cluster.add("peer");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  peer.interpose(answering([&] { return Handled::processed(Message{message::control_object_reply, message::encode_object(id, bytes), {}}); }));
  EXPECT_FALSE(asker.store().ensure_control_local(id));
  EXPECT_FALSE(asker.control().valid(id));
  EXPECT_NE(unavailable_line(asker).find("claims"), std::string::npos) << unavailable_line(asker);
  const auto local = asker.store().ensure_control_local(id, 5s);
  EXPECT_FALSE(local.held);
  EXPECT_NE(local.why.find("claims"), std::string::npos) << local.why;
}

// Bytes kept with their claims unrecorded would be a copy nothing here may ever free. Not kept, and why is said.
TEST(StoreControlFetch, ACopyWhoseClaimsCannotBeRecordedIsNotKept) {
  const auto bytes = pattern(4096, 21);
  const auto id = object_id(bytes);
  Cluster cluster;
  auto& asker = cluster.add("asker");
  auto& holder = cluster.add("holder");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  ASSERT_TRUE(holder.control().put(id, bytes));
  holder.claims().retain_batch(contract::RetentionClass::control, {id}, {holder.id(), 7});

  dannan::test::TempDir dir;
  test::TestPorts ports;
  constexpr size_t cache_bytes = 8ULL * 1024 * 1024;
  ledger::RetentionStore failing(dir.path(), test::known_answer_key(), test::quiet_logger(), ports.files(), cache_bytes, ledger::read_journal_file, [](int) {
    errno = EIO;
    return -1;
  });
  ControlObjectFetch fetch(asker.context(), asker.control(), failing, asker.data().claim_locks());
  EXPECT_FALSE(fetch.pull(id, {}));
  EXPECT_NE(unavailable_line(asker).find("claims could not be recorded"), std::string::npos) << unavailable_line(asker);
  const auto local = fetch.fetch_within(id, 5s, FrameType::control, {});
  EXPECT_FALSE(local.held);
  EXPECT_NE(local.why.find("claims could not be recorded"), std::string::npos) << local.why;
  EXPECT_FALSE(asker.control().valid(id));
}

// The stop ends a bounded pull at once too (law 4): a silent peer never holds the owner's stop for
// the pull's bound.
TEST(StoreControlFetch, AStopEndsABoundedPullWhosePeerNeverAnswers) {
  const auto id = object_id(pattern(4096, 15));
  dannan::test::Gate gate;
  Cluster cluster;
  auto& asker = cluster.add("asker");
  auto& silent = cluster.add("silent");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  dannan::test::GateOpener opener(gate);
  never_answers(silent, gate);

  ControlObjectFetch fetch(asker.context(), asker.control(), asker.claims(), asker.data().claim_locks());
  auto pulled = std::async(std::launch::async, [&] { return fetch.fetch_within(id, 20s, FrameType::control, {}); });
  EXPECT_TRUE(wait_until([&] { return gate.entered() >= 1; }, 10s)) << "the silent peer was never asked";
  const auto stopped = std::chrono::steady_clock::now();
  fetch.begin_stop();
  const auto local = pulled.get();
  EXPECT_LT(std::chrono::steady_clock::now() - stopped, 5s) << "the pull held the stop";
  EXPECT_FALSE(local.held);
  EXPECT_EQ(local.why, "the store is stopping");
  EXPECT_EQ(local.given_up, std::vector<dannan::identity::NodeId>{silent.id()});
}

}  // namespace
}  // namespace dagda::store
