//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The caught-up signal (TODO/2026-12-01-caught-up.md), on real clusters through the contract:
// Context::Heads::caught_up and watch_caught_up.

#include <gtest/gtest.h>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <chrono>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "dagda/context.h"
#include "dagda/heads/exchange.h"
#include "dagda/node.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/heads_space.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/test/fixtures/gate.h"

namespace dagda {
namespace {

using namespace std::chrono_literals;
using heads::Freshness;
using test::Cluster;
using test::ClusterNode;
using test::ClusterNodeOptions;
using test::make_group;
using test::neutral_mutation;
using test::NeutralEditing;
using test::wait_until;

const std::string space_name = "test/caught-up";

const heads::message::Numbers& numbers() {
  static const heads::ExchangeOptions options;
  return options.numbers;
}

heads::SpaceId space_of(ClusterNode& node) { return node.api().heads().id_of(space_name); }

heads::Space& space_on(ClusterNode& node) { return *node.dagda_node().spaces()->find(space_of(node)); }

heads::Exchange& exchange_on(ClusterNode& node) { return *node.dagda_node().spaces()->exchange(space_of(node)); }

ClusterNodeOptions founder(bool majority = false) {
  ClusterNodeOptions out;
  auto spec = test::founded_spec(space_name);
  spec.majority = majority;
  out.spaces = {spec};
  out.exchange.write_copies = 1;
  return out;
}

ClusterNodeOptions joiner(bool majority = false) {
  auto out = founder(majority);
  out.exchange.joiner = true;
  return out;
}

void write_key(ClusterNode& node, const std::string& key) {
  (void)space_on(node).mutate_delta(neutral_mutation([&](NeutralEditing& editing) { editing.delta.upsert_keys[key] = make_group(1); }));
}

// The answer, as a host on another thread would have it.
CaughtUp ask(ClusterNode& node, Freshness freshness, std::chrono::milliseconds deadline = 5s) {
  auto answer = std::make_shared<std::promise<CaughtUp>>();
  auto future = answer->get_future();
  node.api().heads().caught_up(space_of(node), freshness, deadline, node.context().time().executor(),
                               [answer](CaughtUp caught_up) { answer->set_value(std::move(caught_up)); });
  EXPECT_EQ(future.wait_for(deadline + 10s), std::future_status::ready);
  return future.get();
}

// Every notice a watch is posted, in order.
struct Notices {
  mutable std::mutex mutex;
  std::vector<CaughtUp> seen;

  std::function<void(CaughtUp)> sink() {
    return [this](CaughtUp caught_up) {
      std::lock_guard lock(mutex);
      seen.push_back(std::move(caught_up));
    };
  }
  size_t size() const {
    std::lock_guard lock(mutex);
    return seen.size();
  }
  std::optional<CaughtUp> last() const {
    std::lock_guard lock(mutex);
    if (seen.empty()) return std::nullopt;
    return seen.back();
  }
  bool last_is(bool caught_up, std::chrono::milliseconds within = 15s) const {
    return wait_until(
        [&] {
          const auto latest = last();
          return latest && latest->caught_up == caught_up;
        },
        within);
  }
};

// Refuses every request on `node` that would bring it a peer's commit, and, with `deaf`, its
// notices too: a node kept behind its peers.
void hold_back(ClusterNode& node, bool deaf = false) {
  node.interpose(
      [deaf](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
        const auto& n = numbers();
        if (type == n.put_history_entry || type == n.put_commit || type == n.accept_commit)
          return dannan::net::Handled::failed(503, "held_back", "held back by the test");
        if (deaf && type == n.notice) return dannan::net::Handled::processed();
        return std::nullopt;
      });
}

// Refuses, on `source`, every read that would hand `node` a head: `node` still hears that it is
// behind, and cannot fetch what it learns (Exchange::note_behind), so it stays behind.
void starve(ClusterNode& source, ClusterNode& node) {
  source.interpose([id = node.id()](dannan::net::MessageType type, const dannan::membership::NodeRecord& peer,
                                    const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
    const auto& n = numbers();
    if (peer.id == id && (type == n.get_history_entry || type == n.get_history_record || type == n.get_committed || type == n.get_current))
      return dannan::net::Handled::failed(503, "starved", "starved by the test");
    return std::nullopt;
  });
}

// Refuses `node`'s answers to a peer asking for its heads: a holder that cannot be heard.
void silence(ClusterNode& node) {
  node.interpose([](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
    if (type == numbers().get_heads) return dannan::net::Handled::failed(503, "silenced", "silenced by the test");
    return std::nullopt;
  });
}

bool holds_head_of(ClusterNode& node, ClusterNode& peer) { return space_on(node).replica().committed().hash == space_on(peer).replica().committed().hash; }

// `node` takes in its peers' heads, as a read at the newest generation does.
bool catches_up(ClusterNode& node, ClusterNode& peer) {
  return wait_until(
      [&] {
        try {
          (void)space_on(node).converged();
        } catch (const std::exception&) {
        }
        return holds_head_of(node, peer);
      },
      20s);
}

// ---- Alone ------------------------------------------------------------------

TEST(HeadsCaughtUp, ANodeWithNoPeerHoldingTheSpaceIsCaughtUpHavingComparedNone) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  a.start();
  (void)space_on(a).converged();
  for (const auto freshness : {Freshness::table, Freshness::fresh}) {
    const auto answer = ask(a, freshness);
    EXPECT_TRUE(answer.finished) << answer.why;
    EXPECT_TRUE(answer.caught_up);
    EXPECT_EQ(answer.peers_compared, 0u);
    EXPECT_TRUE(answer.behind.empty());
    EXPECT_TRUE(answer.unheard.empty());
    EXPECT_EQ(answer.at.hash, space_on(a).replica().committed().hash);
  }
}

TEST(HeadsCaughtUp, APeerWithoutTheSpaceIsNotComparedAndHoldsNothingBack) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  const auto answer = ask(a, Freshness::fresh);
  EXPECT_TRUE(answer.finished) << answer.why;
  EXPECT_TRUE(answer.caught_up);
  EXPECT_EQ(answer.peers_compared, 0u);
  EXPECT_TRUE(answer.unheard.empty());
  (void)b;
}

TEST(HeadsCaughtUp, ASpaceNotOpenHereHasNoAnswer) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  auto answer = std::make_shared<std::promise<CaughtUp>>();
  auto future = answer->get_future();
  a.api().heads().caught_up(a.api().heads().id_of("never/opened"), Freshness::table, 1s, a.context().time().executor(),
                            [answer](CaughtUp caught_up) { answer->set_value(std::move(caught_up)); });
  ASSERT_EQ(future.wait_for(10s), std::future_status::ready);
  const auto got = future.get();
  EXPECT_FALSE(got.finished);
  EXPECT_FALSE(got.caught_up);
  EXPECT_FALSE(got.why.empty());
}

// ---- Behind, and back ---------------------------------------------------------

TEST(HeadsCaughtUp, ANodeBehindItsPeerNamesItsHeadAndTheWatchPostsBothEdges) {
  Notices notices;
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& b = cluster.add("b", joiner());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  ASSERT_TRUE(catches_up(b, a));

  const auto watch = b.api().heads().watch_caught_up(space_of(b), b.context().time().executor(), notices.sink());
  ASSERT_TRUE(watch.watching) << watch.why;
  ASSERT_TRUE(notices.last_is(true));
  EXPECT_EQ(notices.last()->peers_compared, 1u);

  hold_back(b);
  write_key(a, "ahead");
  ASSERT_TRUE(notices.last_is(false));
  const auto behind = *notices.last();
  ASSERT_EQ(behind.behind.size(), 1u);
  EXPECT_EQ(behind.behind.front().peer, a.id());
  EXPECT_EQ(behind.behind.front().head.hash, space_on(a).replica().committed().hash);
  const auto table = ask(b, Freshness::table);
  EXPECT_FALSE(table.caught_up);

  b.interpose({});
  ASSERT_TRUE(catches_up(b, a));
  ASSERT_TRUE(notices.last_is(true));
  EXPECT_TRUE(notices.last()->behind.empty());
  // Withdrawn, the table is dropped: nothing more is asked or posted.
  const auto posted = notices.size();
  b.api().heads().unwatch_caught_up(space_of(b), watch.token);
  const auto asked = exchange_on(b).caught_up()->asks();
  write_key(a, "after");
  ASSERT_TRUE(catches_up(b, a));
  EXPECT_EQ(exchange_on(b).caught_up()->asks(), asked);
  EXPECT_EQ(notices.size(), posted);
}

// A notice can be dropped: the peer's generation advert moving still marks it stale.
TEST(HeadsCaughtUp, ADroppedNoticeIsCaughtByThePeersGenerationAdvert) {
  Notices notices;
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& b = cluster.add("b", joiner());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  ASSERT_TRUE(catches_up(b, a));
  (void)b.api().heads().watch_caught_up(space_of(b), b.context().time().executor(), notices.sink());
  ASSERT_TRUE(notices.last_is(true));

  hold_back(b, true);
  write_key(a, "unannounced");
  EXPECT_TRUE(notices.last_is(false, 20s));
}

// A case's sink outlives the nodes that post to it: a notice posted after its last check, the
// watch still standing, lands in a sink the case still holds. Forced: the inner scope closes as
// a case's locals do, and b then catches up, so the true edge is posted to the sink. Every case
// declares its sink before its cluster, as this one does. The witness is posted the same edge
// after it, so once the witness has it the sink has been posted it too.
TEST(HeadsCaughtUp, ANoticePostedAfterTheLastCheckLandsInALiveSink) {
  Notices witness;
  Notices notices;
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& b = cluster.add("b", joiner());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  ASSERT_TRUE(catches_up(b, a));
  {
    (void)b.api().heads().watch_caught_up(space_of(b), b.context().time().executor(), notices.sink());
    (void)b.api().heads().watch_caught_up(space_of(b), b.context().time().executor(), witness.sink());
    ASSERT_TRUE(notices.last_is(true));
    hold_back(b);
    write_key(a, "ahead");
    ASSERT_TRUE(notices.last_is(false));
    ASSERT_TRUE(witness.last_is(false));
  }
  b.interpose({});
  ASSERT_TRUE(catches_up(b, a));
  EXPECT_TRUE(witness.last_is(true));
}

// ---- Fresh: read after write across nodes --------------------------------------

// Ilmarinen's case: a commit the writer holds, its notices and the commit itself kept from x, pushed
// or fetched. A fresh answer on x is false until x holds it, then true.
TEST(HeadsCaughtUp, AFreshAnswerCoversWhatAPeerAcceptedBeforeTheCall) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& x = cluster.add("x", joiner());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  ASSERT_TRUE(catches_up(x, a));

  hold_back(x, true);
  starve(a, x);
  write_key(a, "pushed");
  const auto before = ask(x, Freshness::fresh, 1s);
  EXPECT_TRUE(before.finished) << before.why;
  EXPECT_FALSE(before.caught_up);
  ASSERT_EQ(before.behind.size(), 1u);
  EXPECT_EQ(before.behind.front().head.hash, space_on(a).replica().committed().hash);

  x.interpose({});
  a.interpose({});
  ASSERT_TRUE(catches_up(x, a));
  const auto after = ask(x, Freshness::fresh);
  EXPECT_TRUE(after.caught_up);
  EXPECT_EQ(after.peers_compared, 1u);
}

// Ilmarinen's second note (2026-12-02): after a majority commit, a fresh true on another node
// named a head its current view did not hold yet, so a read at none missed the commit. The
// view follows a true (the maintainer's decision, 2026-12-02): a read right after sees `at`.
TEST(HeadsCaughtUp, AFreshTrueMovesTheCurrentViewToWhatItCovered) {
  Cluster cluster;
  auto& a = cluster.add("a", founder(true));
  auto& b = cluster.add("b", joiner(true));
  auto& c = cluster.add("c", joiner(true));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  write_key(a, "first");
  ASSERT_TRUE(catches_up(b, a));
  ASSERT_TRUE(catches_up(c, a));

  for (const std::string key : {"second", "third"}) {
    SCOPED_TRACE(key);
    write_key(a, key);
    const auto answer = ask(c, Freshness::fresh);
    ASSERT_TRUE(answer.finished) << answer.why;
    ASSERT_TRUE(answer.caught_up);
    const auto view = space_on(c).current();
    ASSERT_TRUE(view);
    EXPECT_EQ(view->hash, answer.at.hash) << "a true named a head the current view does not show";
    EXPECT_EQ(view->generation, answer.at.generation);
  }
}

// A fresh answer waits, by its deadline, for this node to take the head a peer reported.
TEST(HeadsCaughtUp, AFreshAnswerWaitsForThisNodeToCatchUp) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& x = cluster.add("x", joiner());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  ASSERT_TRUE(catches_up(x, a));

  hold_back(x, true);
  starve(a, x);
  write_key(a, "pushed");
  auto answer = std::make_shared<std::promise<CaughtUp>>();
  auto future = answer->get_future();
  x.api().heads().caught_up(space_of(x), Freshness::fresh, 20s, x.context().time().executor(),
                            [answer](CaughtUp caught_up) { answer->set_value(std::move(caught_up)); });
  EXPECT_EQ(future.wait_for(300ms), std::future_status::timeout);
  x.interpose({});
  a.interpose({});
  ASSERT_TRUE(catches_up(x, a));
  ASSERT_EQ(future.wait_for(10s), std::future_status::ready);
  EXPECT_TRUE(future.get().caught_up);
}

// ---- Holders that cannot be heard -------------------------------------------

TEST(HeadsCaughtUp, AMajoritySpaceAnswersWithoutAnUnheardMinority) {
  Cluster cluster;
  auto& a = cluster.add("a", founder(true));
  auto& b = cluster.add("b", joiner(true));
  auto& c = cluster.add("c", joiner(true));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  ASSERT_TRUE(catches_up(b, a));
  ASSERT_TRUE(catches_up(c, a));

  silence(b);
  const auto answer = ask(c, Freshness::fresh, 2s);
  EXPECT_TRUE(answer.finished) << answer.why;
  EXPECT_TRUE(answer.caught_up);
  ASSERT_EQ(answer.unheard.size(), 1u);
  EXPECT_EQ(answer.unheard.front(), b.id());
}

// A majority commit is offered past a holder that takes the offer and never answers, as one cut
// off by a split does: whichever of the two peers it is, the other makes the majority and the
// commit returns in a stall, not the exchange's call deadline (Ilmarinen's finding, 2026-12-02:
// a shard space's commit ran to its caller's deadline when the peer cut off was asked first).
TEST(HeadsCaughtUp, AMajorityCommitIsNotHeldByAPeerThatNeverAnswers) {
  for (const std::string cut : {"b", "c"}) {
    SCOPED_TRACE("never answers: " + cut);
    // Outlives the cluster: a held offer may still be leaving the gate after it opens.
    dannan::test::Gate gate;
    Cluster cluster;
    auto& a = cluster.add("a", founder(true));
    auto& b = cluster.add("b", joiner(true));
    auto& c = cluster.add("c", joiner(true));
    cluster.start_all();
    ASSERT_TRUE(cluster.converged());
    write_key(a, "first");
    ASSERT_TRUE(catches_up(b, a));
    ASSERT_TRUE(catches_up(c, a));

    dannan::test::GateOpener opener(gate);
    auto& held = cut == "b" ? b : c;
    held.interpose(
        [&gate](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
          const auto& n = numbers();
          if (type == n.has_history_entry || type == n.put_history_entry || type == n.put_commit || type == n.accept_commit) gate.enter_and_wait();
          return std::nullopt;
        });
    const auto started = std::chrono::steady_clock::now();
    EXPECT_NO_THROW(write_key(a, "split"));
    EXPECT_LT(std::chrono::steady_clock::now() - started, 20s);
  }
}

// With every peer taking its offer and never answering, no majority can be made: the commit is
// refused once the offers' bound has passed, not after the call deadline.
TEST(HeadsCaughtUp, AMajorityCommitNoPeerAnswersIsRefusedWithinTheOfferBound) {
  dannan::test::Gate gate;
  Cluster cluster;
  auto& a = cluster.add("a", founder(true));
  auto& b = cluster.add("b", joiner(true));
  auto& c = cluster.add("c", joiner(true));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  write_key(a, "first");
  ASSERT_TRUE(catches_up(b, a));
  ASSERT_TRUE(catches_up(c, a));

  dannan::test::GateOpener opener(gate);
  for (auto* held : {&b, &c})
    held->interpose(
        [&gate](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
          const auto& n = numbers();
          if (type == n.has_history_entry || type == n.put_history_entry || type == n.put_commit || type == n.accept_commit) gate.enter_and_wait();
          return std::nullopt;
        });
  const auto started = std::chrono::steady_clock::now();
  EXPECT_THROW(write_key(a, "split"), heads::CommitNotReplicated);
  EXPECT_LT(std::chrono::steady_clock::now() - started, 20s);
}

// A peer set aside for stalling on a commit call is still offered the next majority commit: the
// offers run at once, each within majority_offer_call, so asking it costs that bound at most, and
// a peer back from a cut too short for the roster to drop it makes the majority again at once.
// 0.6.0's hosted CI (SimStore.AMajorityCommitLandsWithAnyOneNodeCutOffInTurn): a commit made
// within dead_after of a heal skipped the healed peer and was held by one node of the two needed.
TEST(HeadsCaughtUp, AMajorityCommitIsOfferedToAPeerSetAsideForAStall) {
  dannan::test::Gate gate;
  Cluster cluster;
  auto stalls_fast = [](ClusterNodeOptions options) {
    options.exchange.write_stall = 150ms;
    return options;
  };
  auto& a = cluster.add("a", stalls_fast(founder(true)));
  auto& b = cluster.add("b", joiner(true));
  auto& c = cluster.add("c", joiner(true));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  write_key(a, "first");
  ASSERT_TRUE(catches_up(b, a));
  ASSERT_TRUE(catches_up(c, a));

  dannan::test::GateOpener opener(gate);
  for (auto* held : {&b, &c})
    held->interpose(
        [&gate](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
          const auto& n = numbers();
          if (type == n.has_history_entry || type == n.put_history_entry || type == n.put_commit || type == n.accept_commit) gate.enter_and_wait();
          return std::nullopt;
        });
  EXPECT_THROW(write_key(a, "cut"), heads::CommitNotReplicated);
  ASSERT_TRUE(exchange_on(a).stalled(b.id()) || exchange_on(a).stalled(c.id())) << "no peer was set aside; the case proves nothing";

  b.interpose({});
  c.interpose({});
  gate.open();
  EXPECT_NO_THROW(write_key(a, "healed"));
}

TEST(HeadsCaughtUp, AnyOtherSpaceIsHeldBackByAnUnheardHolderUntilItLeaves) {
  Notices notices;
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& b = cluster.add("b", joiner());
  auto& c = cluster.add("c", joiner());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  ASSERT_TRUE(catches_up(b, a));
  ASSERT_TRUE(catches_up(c, a));

  silence(b);
  const auto answer = ask(c, Freshness::fresh, 1s);
  EXPECT_TRUE(answer.finished) << answer.why;
  EXPECT_FALSE(answer.caught_up);
  ASSERT_EQ(answer.unheard.size(), 1u);
  EXPECT_EQ(answer.unheard.front(), b.id());

  (void)c.api().heads().watch_caught_up(space_of(c), c.context().time().executor(), notices.sink());
  ASSERT_TRUE(notices.last_is(false));
  b.stop();
  ASSERT_TRUE(cluster.dead_to(c, b.id()));
  EXPECT_TRUE(notices.last_is(true));
}

// ---- Cost -----------------------------------------------------------------------

TEST(HeadsCaughtUp, NobodyAskingOrWatchingAsksNoPeer) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& b = cluster.add("b", joiner());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  ASSERT_TRUE(catches_up(b, a));
  for (int i = 0; i < 10; ++i) write_key(a, "key" + std::to_string(i));
  ASSERT_TRUE(catches_up(b, a));
  EXPECT_EQ(exchange_on(a).caught_up()->asks(), 0u);
  EXPECT_EQ(exchange_on(b).caught_up()->asks(), 0u);
}

TEST(HeadsCaughtUp, ABurstOfNoticesAsksAPeerAtMostTwice) {
  Notices notices;
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto options = joiner();
  // A floor no burst outlasts: every notice after the first ask waits on it.
  options.exchange.caught_up_min_interval = 1h;
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  ASSERT_TRUE(catches_up(b, a));
  (void)b.api().heads().watch_caught_up(space_of(b), b.context().time().executor(), notices.sink());
  ASSERT_TRUE(notices.last_is(true));
  for (int i = 0; i < 20; ++i) write_key(a, "burst" + std::to_string(i));
  ASSERT_TRUE(catches_up(b, a));
  EXPECT_LE(exchange_on(b).caught_up()->asks(), 2u);
}

// Lir's reconnect storm: a node dies and its clients reconnect elsewhere at once, each CONNECT a
// fresh query on one space. The calls share the next refresh of each peer: N of them made within
// one round trip cost at most two asks of that peer (the one in flight, which none joins, and the
// one after it), not N; a storm spread over k round trips, at most k + 1. The peer's answer is held
// while the storm is made, so it falls within one round trip whatever the machine's speed.
TEST(HeadsCaughtUp, AStormOfFreshQueriesAsksAPeerAtMostTwice) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& x = cluster.add("x", joiner());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  ASSERT_TRUE(catches_up(x, a));
  write_key(a, "session");
  ASSERT_TRUE(catches_up(x, a));

  // a answers no ask for its heads until the storm has been made: a latch, not a sleep.
  auto gate = std::make_shared<std::promise<void>>();
  const auto opened = gate->get_future().share();
  a.interpose(
      [opened](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
        if (type == numbers().get_heads) opened.wait();
        return std::nullopt;
      });

  constexpr size_t storm = 64;
  const auto before = exchange_on(x).caught_up()->asks();
  std::mutex mutex;
  std::vector<CaughtUp> answers;
  std::promise<void> made;
  boost::asio::post(x.context().time().executor(), [&] {
    for (size_t i = 0; i < storm; ++i)
      x.api().heads().caught_up(space_of(x), Freshness::fresh, 10s, x.context().time().executor(), [&](CaughtUp caught_up) {
        std::lock_guard lock(mutex);
        answers.push_back(std::move(caught_up));
      });
    made.set_value();
  });
  ASSERT_EQ(made.get_future().wait_for(10s), std::future_status::ready);
  gate->set_value();
  ASSERT_TRUE(wait_until(
      [&] {
        std::lock_guard lock(mutex);
        return answers.size() == storm;
      },
      20s));
  std::lock_guard lock(mutex);
  for (const auto& answer : answers) {
    EXPECT_TRUE(answer.finished) << answer.why;
    EXPECT_TRUE(answer.caught_up);
  }
  EXPECT_LE(exchange_on(x).caught_up()->asks() - before, 2u);
  a.interpose({});
}

// ---- A node that does not hold the space ------------------------------------------

// The contract's answer is defined, not left open (Lir's question): not finished, not caught
// up, and a why. Never a silent true.
TEST(HeadsCaughtUp, ANodeThatDoesNotHoldTheSpaceAnswersNotFinishedWithAWhy) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& outsider = cluster.add("outsider", ClusterNodeOptions{});
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  for (const auto freshness : {Freshness::table, Freshness::fresh}) {
    const auto answer = ask(outsider, freshness, 1s);
    EXPECT_FALSE(answer.finished);
    EXPECT_FALSE(answer.caught_up);
    EXPECT_FALSE(answer.why.empty());
  }
}

// ---- The executor rule ------------------------------------------------------------

TEST(HeadsCaughtUp, AnAnswerIsPostedNeverCalledInline) {
  // An executor nothing runs yet: an answer called inline would be here before run().
  // The guard keeps run_one_for() waiting while the answer is still on the tracker's strand.
  // Before the cluster, so it outlives the cluster's io threads: the post that runs the answer
  // here is still signalling this context when run_one_for() returns (TSan, 0.6.0's matrix).
  boost::asio::io_context io;
  auto guard = boost::asio::make_work_guard(io);
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  a.start();
  (void)space_on(a).converged();
  bool answered = false;
  a.api().heads().caught_up(space_of(a), Freshness::table, 5s, io.get_executor(), [&](CaughtUp) { answered = true; });
  EXPECT_FALSE(answered);
  (void)io.run_one_for(10s);
  EXPECT_TRUE(answered);
}

}  // namespace
}  // namespace dagda
