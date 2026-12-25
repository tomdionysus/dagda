//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The caught-up signal (TODO/2026-12-01-caught-up.md), on real clusters through the contract:
// Context::Heads::caught_up and watch_caught_up.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <boost/asio/execution.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/require.hpp>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "dagda/context.h"
#include "dagda/heads/caught_up.h"
#include "dagda/heads/exchange.h"
#include "dagda/heads/register_map.h"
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

// A tracker of its own over `node`'s space, as the exchange builds one; this node alone asks no peer.
heads::CaughtUpTracker::Services services_of(ClusterNode& node, std::function<void()> noticed = {}) {
  return heads::CaughtUpTracker::Services{.context = node.context(),
                                          .space = space_on(node),
                                          .time = node.context().time().source(),
                                          .ask = [](const dannan::membership::NodeRecord&, std::chrono::milliseconds, boost::asio::any_io_executor,
                                                    std::function<void(dannan::net::CallOutcome)>) -> std::shared_ptr<dannan::net::CallHandle> {
                                            throw std::runtime_error("this case has no peer to ask");
                                          },
                                          .heads_of = [](const dannan::net::Message&) { return std::vector<heads::Acceptance>{}; },
                                          .not_open = [](const dannan::net::Message&) { return false; },
                                          .generation_advert = "test/caught-up/generation",
                                          .behind = [](const heads::Acceptance&) {},
                                          .noticed = std::move(noticed)};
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

// Lugh's finding (2026-12-25): the view follows a true to what it covered, and in a space nobody has
// founded that is the genesis record, which no write made. The answer stands, and no view comes of it.
TEST(HeadsCaughtUp, ATrueInASpaceNobodyHasFoundedLeavesNoView) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  auto registers = Context::Registers::defaults();
  registers.unread = [stranger = heads::NodeId::random()] { return std::vector<heads::NodeId>{stranger}; };
  const auto opened = a.api().registers().open("test/unfounded", registers, 10s);
  ASSERT_TRUE(opened.opened) << opened.why;
  for (const auto freshness : {Freshness::table, Freshness::fresh}) {
    auto answer = std::make_shared<std::promise<CaughtUp>>();
    auto future = answer->get_future();
    a.api().heads().caught_up(opened.space, freshness, 5s, a.context().time().executor(),
                              [answer](CaughtUp caught_up) { answer->set_value(std::move(caught_up)); });
    ASSERT_EQ(future.wait_for(15s), std::future_status::ready);
    const auto got = future.get();
    ASSERT_TRUE(got.finished) << got.why;
    ASSERT_TRUE(got.caught_up) << "nothing was followed, so nothing is tested";
    EXPECT_EQ(got.at.generation, 1u);
    const auto read = a.api().heads().current(opened.space);
    EXPECT_TRUE(read.finished) << read.why;
    EXPECT_FALSE(read.view) << "generation " << read.view->generation;
  }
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

// ---- What a majority space counts -------------------------------------------

// `gone` stops in an orderly way: `observer` no longer has it active, and holds that it gave up its vote.
bool stops_cleanly(Cluster& cluster, ClusterNode& observer, ClusterNode& gone) {
  gone.stop();
  if (!cluster.dead_to(observer, gone.id())) return false;
  return wait_until(
      [&] {
        const auto departed = observer.context().nodes().partition().departed;
        return std::find(departed.begin(), departed.end(), gone.id()) != departed.end();
      },
      20s);
}

std::set<heads::NodeId> named(const std::vector<heads::NodeId>& ids) { return {ids.begin(), ids.end()}; }

// Louhi's finding (2026-12-25): a write needs a majority of the agreed members, those that stopped in
// an orderly way included, so an answer that leaves them out can be true on a node no write could
// finish on. Caught up counts what the write counts, and names those it cannot hear.
TEST(HeadsCaughtUp, AMajoritySpaceIsNotCaughtUpOnceTheOthersStoppedCleanlyAndNamesThem) {
  Cluster cluster;
  auto& a = cluster.add("a", founder(true));
  auto& b = cluster.add("b", joiner(true));
  auto& c = cluster.add("c", joiner(true));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  write_key(a, "first");
  ASSERT_TRUE(catches_up(b, a));
  ASSERT_TRUE(catches_up(c, a));
  ASSERT_TRUE(ask(a, Freshness::fresh).caught_up);

  ASSERT_TRUE(stops_cleanly(cluster, a, c));
  ASSERT_TRUE(stops_cleanly(cluster, a, b));
  for (const auto freshness : {Freshness::table, Freshness::fresh}) {
    const auto answer = ask(a, freshness, 1s);
    EXPECT_TRUE(answer.finished) << answer.why;
    EXPECT_FALSE(answer.caught_up) << "whole by itself, with both peers stopped";
    EXPECT_EQ(named(answer.unheard), (std::set<heads::NodeId>{b.id(), c.id()}));
  }
  EXPECT_THROW(write_key(a, "alone"), heads::CommitNotReplicated) << "the write rule counts another set";
}

// What the case above can cost: a write the two others acknowledged, which this node never had.
TEST(HeadsCaughtUp, AMajorityWriteOnlyTheStoppedMembersHoldIsNotReportedWhole) {
  Cluster cluster;
  auto& a = cluster.add("a", founder(true));
  auto& b = cluster.add("b", joiner(true));
  auto& c = cluster.add("c", joiner(true));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  write_key(a, "first");
  ASSERT_TRUE(catches_up(b, a));
  ASSERT_TRUE(catches_up(c, a));

  hold_back(a, true);
  starve(b, a);
  starve(c, a);
  ASSERT_NO_THROW(write_key(b, "acknowledged"));
  ASSERT_TRUE(catches_up(c, b));
  const auto written = space_on(b).replica().committed().hash;
  ASSERT_NE(space_on(a).replica().committed().hash, written) << "a has the write; the case proves nothing";

  ASSERT_TRUE(stops_cleanly(cluster, a, c));
  ASSERT_TRUE(stops_cleanly(cluster, a, b));
  const auto answer = ask(a, Freshness::fresh, 1s);
  EXPECT_TRUE(answer.finished) << answer.why;
  ASSERT_NE(answer.at.hash, written) << "a has the write; the case proves nothing";
  EXPECT_FALSE(answer.caught_up) << "whole without a write a majority acknowledged";
  EXPECT_EQ(named(answer.unheard), (std::set<heads::NodeId>{b.id(), c.id()}));
}

// Retiring a member that is already away moves no active roster, so nothing but the agreed members
// says so. A survivor whose others are retired is the whole majority: its watch, standing at false,
// is told, with no commit, question or peer to wake it.
TEST(HeadsCaughtUp, RetiringMembersAlreadyAwayTellsAStandingWatch) {
  Notices notices;
  Cluster cluster;
  auto& a = cluster.add("a", founder(true));
  auto& b = cluster.add("b", joiner(true));
  auto& c = cluster.add("c", joiner(true));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  write_key(a, "first");
  ASSERT_TRUE(catches_up(b, a));
  ASSERT_TRUE(catches_up(c, a));
  (void)a.api().heads().watch_caught_up(space_of(a), a.context().time().executor(), notices.sink());
  ASSERT_TRUE(notices.last_is(true));

  ASSERT_TRUE(stops_cleanly(cluster, a, c));
  ASSERT_TRUE(stops_cleanly(cluster, a, b));
  ASSERT_TRUE(notices.last_is(false));
  // Both leavings told and settled: one still on its way would settle after the retirement, and hide the fault.
  ASSERT_TRUE(wait_until([&] { return named(ask(a, Freshness::table, 1s).unheard) == std::set<heads::NodeId>{b.id(), c.id()}; }, 20s));
  const auto before = notices.size();

  ASSERT_TRUE(a.context().nodes().retire(b.id()));
  ASSERT_TRUE(a.context().nodes().retire(c.id()));
  ASSERT_EQ(a.context().nodes().members(), std::set<heads::NodeId>{a.id()});
  EXPECT_TRUE(notices.last_is(true)) << "the watch still says false, with every other member retired";
  EXPECT_EQ(notices.size(), before + 1) << "told more than the one change";
  EXPECT_TRUE(ask(a, Freshness::table, 1s).caught_up);
}

// The same, for a fresh question standing as they are retired: answered then, not at its deadline.
TEST(HeadsCaughtUp, RetiringMembersAlreadyAwayAnswersAStandingFreshQuestion) {
  Cluster cluster;
  auto& a = cluster.add("a", founder(true));
  auto& b = cluster.add("b", joiner(true));
  auto& c = cluster.add("c", joiner(true));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  write_key(a, "first");
  ASSERT_TRUE(catches_up(b, a));
  ASSERT_TRUE(catches_up(c, a));
  ASSERT_TRUE(stops_cleanly(cluster, a, c));
  ASSERT_TRUE(stops_cleanly(cluster, a, b));
  auto& exchange = exchange_on(a);
  exchange.keep_holders_table();
  ASSERT_TRUE(wait_until([&] { return exchange.sweep_holding().members.size() == 2; }, 20s)) << "a leaving is still to be told";

  auto promise = std::make_shared<std::promise<CaughtUp>>();
  auto answer = promise->get_future();
  a.api().heads().caught_up(space_of(a), Freshness::fresh, 60s, a.context().time().executor(),
                            [promise](CaughtUp caught_up) { promise->set_value(std::move(caught_up)); });
  ASSERT_EQ(answer.wait_for(500ms), std::future_status::timeout) << "answered with both members away";
  ASSERT_TRUE(a.context().nodes().retire(b.id()));
  ASSERT_TRUE(a.context().nodes().retire(c.id()));
  ASSERT_EQ(answer.wait_for(15s), std::future_status::ready) << "held to its deadline with every other member retired";
  EXPECT_TRUE(answer.get().caught_up);
}

// A peer that is active and not in the agreed roster is in no write's majority, so covering it says
// nothing of what a majority holds.
TEST(HeadsCaughtUp, APeerOutsideTheAgreedRosterIsNoPartOfAMajority) {
  Cluster cluster;
  auto& a = cluster.add("a", founder(true));
  auto& b = cluster.add("b", joiner(true));
  auto& d = cluster.add("d", joiner(true));
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  write_key(a, "first");
  ASSERT_TRUE(catches_up(b, a));
  ASSERT_TRUE(catches_up(d, a));

  ASSERT_TRUE(a.context().nodes().retire(d.id()));
  silence(b);
  const auto answer = ask(a, Freshness::fresh, 1s);
  const auto active = a.context().nodes().active();
  ASSERT_TRUE(std::any_of(active.begin(), active.end(), [&](const auto& node) { return node.id == d.id(); })) << "d has left; the case proves nothing";
  ASSERT_EQ(a.context().nodes().members(), (std::set<heads::NodeId>{a.id(), b.id()})) << "d is a member again; the case proves nothing";
  EXPECT_TRUE(answer.finished) << answer.why;
  EXPECT_FALSE(answer.caught_up) << "a majority made with a peer that is no member";
  EXPECT_EQ(named(answer.unheard), std::set<heads::NodeId>{b.id()});
}

// A member that answers that the space is not open there may hold it on disk and be starting, and a
// write counts it either way: it stays in the count, not covered.
TEST(HeadsCaughtUp, AMajoritySpaceOpenOnAMinorityOfTheMembersIsNotCaughtUp) {
  Cluster cluster;
  auto& a = cluster.add("a", founder(true));
  cluster.add("b");
  cluster.add("c");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto answer = ask(a, Freshness::fresh, 1s);
  EXPECT_TRUE(answer.finished) << answer.why;
  EXPECT_FALSE(answer.caught_up) << "whole on one member of three";
}

// A space without a majority goes on through a planned stop, and says who is away: a host that needs
// every holder checks that `unheard` is empty.
TEST(HeadsCaughtUp, AnyOtherSpaceStaysCaughtUpThroughACleanStopAndNamesTheMember) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& b = cluster.add("b", joiner());
  auto& c = cluster.add("c", joiner());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  ASSERT_TRUE(catches_up(b, a));
  ASSERT_TRUE(catches_up(c, a));

  ASSERT_TRUE(stops_cleanly(cluster, a, b));
  const auto answer = ask(a, Freshness::fresh);
  EXPECT_TRUE(answer.finished) << answer.why;
  EXPECT_TRUE(answer.caught_up) << "a planned stop holds the rest back";
  EXPECT_EQ(named(answer.unheard), std::set<heads::NodeId>{b.id()});
}

// Keep-both's test 12, the holders' clock: a keep-both space sweeps a tombstone only under what
// every holder is known to have. Not known while nobody keeps the table, nor while a member is
// unheard, however long it is away; known again, without it, once it is retired for good.
TEST(HeadsCaughtUp, TheHoldersClockIsNotKnownWhileAMemberIsAwayAndRetiringItReleasesIt) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& b = cluster.add("b", joiner());
  auto& c = cluster.add("c", joiner());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  write_key(a, "first");
  ASSERT_TRUE(catches_up(b, a));
  ASSERT_TRUE(catches_up(c, a));

  auto& exchange = exchange_on(c);
  EXPECT_FALSE(exchange.held_by_all()) << "known with no table kept";
  exchange.keep_holders_table();
  ASSERT_TRUE(wait_until([&] { return exchange.held_by_all().has_value(); }, 20s)) << "never known with every holder heard";
  const auto all = *exchange.held_by_all();
  EXPECT_FALSE(all.empty()) << "a's commit, held by all three, is in no author's count";

  b.stop();
  ASSERT_TRUE(cluster.dead_to(c, b.id()));
  // The roster read drops a silent member on time alone; the exchange is told on the node's next health pass.
  ASSERT_TRUE(wait_until([&] { return !exchange.held_by_all(); }, 20s)) << "known while a member is away";
  write_key(a, "second");
  ASSERT_TRUE(catches_up(c, a));
  EXPECT_FALSE(exchange.held_by_all()) << "known while a member is away";

  ASSERT_TRUE(c.context().nodes().retire(b.id()));
  ASSERT_TRUE(wait_until([&] { return exchange.held_by_all().has_value(); }, 20s)) << "a retired member still holds the sweep";
}

// Keep-both's status (design section 5, case 20 (g) and case 12): the members holding the
// tombstone and marks' sweep are named, with how long it has been held, on the exchange and in
// Status; none once the member away is retired.
TEST(HeadsCaughtUp, TheMembersHoldingTheSweepAreNamedWithHowLongAndInStatus) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& b = cluster.add("b", joiner());
  auto& c = cluster.add("c", joiner());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  write_key(a, "first");
  ASSERT_TRUE(catches_up(b, a));
  ASSERT_TRUE(catches_up(c, a));

  auto& exchange = exchange_on(c);
  EXPECT_TRUE(exchange.sweep_holding().members.empty()) << "named with no table kept";
  exchange.keep_holders_table();
  ASSERT_TRUE(wait_until([&] { return exchange.held_by_all().has_value(); }, 20s)) << "never known with every holder heard";
  EXPECT_TRUE(exchange.sweep_holding().members.empty()) << "a member named with every holder heard";
  EXPECT_FALSE(exchange.sweep_holding().since);

  const auto figure = [&](const std::string& name) {
    c.dagda_node().publish_status();
    return c.context().status().snapshot().values.at("dagda.heads." + space_name + "." + name);
  };
  EXPECT_EQ(std::get<std::string>(figure("sweep_held_by")), "");
  EXPECT_EQ(std::get<uint64_t>(figure("sweep_held_ms")), 0u);

  b.stop();
  ASSERT_TRUE(cluster.dead_to(c, b.id()));
  // Told on the node's next health pass, not as the roster read drops the member.
  ASSERT_TRUE(wait_until([&] { return !exchange.sweep_holding().members.empty(); }, 20s)) << "the member away is not named";
  const auto held = exchange.sweep_holding();
  ASSERT_EQ(held.members, std::vector<heads::NodeId>{b.id()}) << "the member away is not named";
  EXPECT_TRUE(held.since) << "no time the sweep has been held since";
  EXPECT_EQ(std::get<std::string>(figure("sweep_held_by")), dannan::identity::to_string(b.id()));

  ASSERT_TRUE(c.context().nodes().retire(b.id()));
  ASSERT_TRUE(wait_until([&] { return exchange.sweep_holding().members.empty(); }, 20s)) << "a retired member still named";
  EXPECT_FALSE(exchange.sweep_holding().since);
  EXPECT_EQ(std::get<std::string>(figure("sweep_held_by")), "");
}

// The time between a member's falling silent and this node's being told, held open: the tracker has
// no roster but what the case hands it. The clock known then is what that member itself answered, so
// a sweep under it drops nothing the member had not already covered; told, it is not known.
TEST(HeadsCaughtUp, AMemberGoneSilentCountsAsItLastAnsweredUntilItsLeavingIsTold) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& b = cluster.add("b", joiner());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  write_key(a, "first");
  ASSERT_TRUE(catches_up(b, a));

  std::optional<dannan::membership::NodeRecord> member;
  for (const auto& record : a.context().nodes().active())
    if (record.id == b.id()) member = record;
  ASSERT_TRUE(member);
  auto services = services_of(a);
  services.ask = [](const dannan::membership::NodeRecord&, std::chrono::milliseconds, boost::asio::any_io_executor executor,
                    std::function<void(dannan::net::CallOutcome)> done) -> std::shared_ptr<dannan::net::CallHandle> {
    boost::asio::post(executor, [done = std::move(done)] {
      dannan::net::CallOutcome outcome;
      outcome.reply = dannan::net::Message{};
      done(std::move(outcome));
    });
    return nullptr;
  };
  services.heads_of = [answered = exchange_on(b).certificates()](const dannan::net::Message&) { return answered; };
  heads::CaughtUpTracker tracker(std::move(services));
  (void)tracker.watch(a.context().time().executor(), [](heads::CaughtUpReport) {});
  ASSERT_TRUE(wait_until([&] { return tracker.held_by_all().has_value(); }, 20s));
  const auto answered = tracker.held_by_all();

  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b.id()));
  write_key(a, "second");
  EXPECT_EQ(tracker.held_by_all(), answered) << "a member not heard since counts past what it answered";

  tracker.roster({dannan::RosterChange::Kind::left, *member});
  EXPECT_FALSE(tracker.held_by_all()) << "known once told that a member is away";
}

// A member that holds the space in its state and has not opened it yet is a holder: what it holds is
// not known until it opens it. It answers this node meanwhile, and that answer never lets the sweep
// go, then or once it is away again.
TEST(HeadsCaughtUp, AStartingMemberThatHoldsTheSpaceHoldsTheSweepUntilItOpensIt) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& b = cluster.add("b", joiner());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  write_key(a, "first");
  ASSERT_TRUE(catches_up(b, a));
  auto& exchange = exchange_on(a);
  exchange.keep_holders_table();
  ASSERT_TRUE(wait_until([&] { return exchange.held_by_all().has_value(); }, 20s)) << "never known with every holder heard";

  const auto spaces = b.options().spaces;
  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b.id()));
  b.options().spaces.clear();
  const auto before = b.calls_of(numbers().get_heads);
  b.start();
  ASSERT_TRUE(cluster.converged());
  ASSERT_TRUE(wait_until([&] { return b.calls_of(numbers().get_heads) > before; }, 20s)) << "the starting member was never asked";
  // Asks it once more, and answers when that ask has ended or at the deadline.
  const auto answer = ask(a, Freshness::fresh, 2s);
  EXPECT_TRUE(answer.finished) << answer.why;
  EXPECT_EQ(named(answer.unheard), std::set<heads::NodeId>{b.id()}) << "what the starting member holds is not known";
  EXPECT_FALSE(exchange.held_by_all()) << "known while a member that holds the space has not opened it";
  EXPECT_EQ(exchange.sweep_holding().members, std::vector<heads::NodeId>{b.id()});

  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b.id()));
  EXPECT_FALSE(exchange.held_by_all()) << "known while that member is away";
  EXPECT_EQ(exchange.sweep_holding().members, std::vector<heads::NodeId>{b.id()});

  b.options().spaces = spaces;
  b.start();
  ASSERT_TRUE(wait_until([&] { return exchange.held_by_all().has_value(); }, 20s)) << "it opened the space, and still holds the sweep";
  EXPECT_TRUE(exchange.sweep_holding().members.empty());
}

// A member that runs Dannan alone can hold no space, so it holds no sweep, up or away.
TEST(HeadsCaughtUp, AMemberThatRunsDannanAloneDoesNotHoldTheSweep) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  ClusterNodeOptions alone;
  alone.dagda = false;
  alone.hosts_extents = false;
  auto& b = cluster.add("b", alone);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  write_key(a, "first");
  auto& exchange = exchange_on(a);
  exchange.keep_holders_table();
  ASSERT_TRUE(wait_until([&] { return exchange.held_by_all().has_value(); }, 10s)) << "a member with no Dagda holds the sweep";
  EXPECT_TRUE(exchange.sweep_holding().members.empty());

  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b.id()));
  EXPECT_TRUE(exchange.held_by_all()) << "it holds the sweep once it is away";
  EXPECT_TRUE(exchange.sweep_holding().members.empty());
}

// A member with heads off and no head space in its state holds none, and says so.
TEST(HeadsCaughtUp, AMemberWithHeadsOffAndNoSpaceInItsStateDoesNotHoldTheSweep) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  ClusterNodeOptions off;
  off.heads = false;
  auto& b = cluster.add("b", off);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  write_key(a, "first");
  auto& exchange = exchange_on(a);
  exchange.keep_holders_table();
  ASSERT_TRUE(wait_until([&] { return exchange.held_by_all().has_value(); }, 10s)) << "a member that holds no head space holds the sweep";
  EXPECT_TRUE(exchange.sweep_holding().members.empty());

  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b.id()));
  EXPECT_TRUE(exchange.held_by_all()) << "it holds the sweep once it is away";
}

// One with heads off over a state that has the space still holds what is in it, and is named.
TEST(HeadsCaughtUp, AMemberWithHeadsOffOverAStateThatHasTheSpaceHoldsTheSweepAndIsNamed) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& b = cluster.add("b", joiner());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  write_key(a, "first");
  ASSERT_TRUE(catches_up(b, a));
  auto& exchange = exchange_on(a);
  exchange.keep_holders_table();
  ASSERT_TRUE(wait_until([&] { return exchange.held_by_all().has_value(); }, 20s)) << "never known with every holder heard";

  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b.id()));
  b.options().heads = false;
  b.options().spaces.clear();
  b.start();
  ASSERT_TRUE(cluster.converged());
  (void)ask(a, Freshness::fresh, 2s);
  EXPECT_FALSE(exchange.held_by_all()) << "known while a member's state has the space";
  EXPECT_EQ(exchange.sweep_holding().members, std::vector<heads::NodeId>{b.id()});
}

// An older Dagda answers "not open" for a space its state holds, so its answer proves nothing: a
// record that shows Dagda without the word that it reads the keep-both form holds the sweep
// whatever it answers. A member rolled back to one holds it from the moment its record says so.
TEST(HeadsCaughtUp, AMemberOnAnOlderDagdaHoldsTheSweepWhateverItAnswers) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  a.start();
  (void)space_on(a).converged();
  write_key(a, "first");

  dannan::membership::NodeRecord older;
  older.id = heads::NodeId::random();
  older.incarnation = heads::NodeId::random();
  older.host = "older";
  older.adverts["dagda/extents"] = {1};
  auto current = older;
  current.adverts[heads::forms_advert] = dannan::membership::u64_advert(heads::forms_keep_both);

  auto services = services_of(a);
  services.ask = [](const dannan::membership::NodeRecord&, std::chrono::milliseconds, boost::asio::any_io_executor executor,
                    std::function<void(dannan::net::CallOutcome)> done) -> std::shared_ptr<dannan::net::CallHandle> {
    boost::asio::post(executor, [done = std::move(done)] {
      dannan::net::CallOutcome outcome;
      outcome.reply = dannan::net::Message{};
      done(std::move(outcome));
    });
    return nullptr;
  };
  services.not_open = [](const dannan::net::Message&) { return true; };
  heads::CaughtUpTracker tracker(std::move(services));
  (void)tracker.watch(a.context().time().executor(), [](heads::CaughtUpReport) {});
  const auto asked = [&] {
    auto told = std::make_shared<std::promise<void>>();
    auto future = told->get_future();
    tracker.query(Freshness::fresh, 5s, a.context().time().executor(), [told](heads::CaughtUpReport) { told->set_value(); });
    return future.wait_for(15s) == std::future_status::ready;
  };

  tracker.roster({dannan::RosterChange::Kind::joined, current});
  ASSERT_TRUE(asked());
  EXPECT_TRUE(tracker.held_by_all()) << "a member that reads the form and has not the space holds the sweep";
  EXPECT_TRUE(tracker.holding().members.empty());

  tracker.roster({dannan::RosterChange::Kind::changed, older});
  EXPECT_FALSE(tracker.held_by_all()) << "known with a member on an older Dagda";
  EXPECT_EQ(tracker.holding().members, std::vector<heads::NodeId>{older.id});
  EXPECT_TRUE(tracker.holding().since);
  ASSERT_TRUE(asked());
  EXPECT_FALSE(tracker.held_by_all()) << "its answer that the space is not open let the sweep go";
  EXPECT_EQ(tracker.holding().members, std::vector<heads::NodeId>{older.id});

  tracker.roster({dannan::RosterChange::Kind::changed, current});
  ASSERT_TRUE(asked());
  EXPECT_TRUE(tracker.held_by_all()) << "upgraded, and still holds the sweep";
  EXPECT_TRUE(tracker.holding().members.empty());
}

// The old copy that returns after a reform. b writes on the old form while it is cut off, so its head
// is no ancestor of the reformed one and still has a register the reformed side removed, with no dot
// to tell the merge it was seen: only the removal's mark does. b starts again and is asked before it
// opens the space; the window passes; the register does not come back when b does.
TEST(HeadsCaughtUp, ARegisterRemovedAfterAReformDoesNotReturnFromAMemberThatWasStarting) {
  dannan::test::SteppedWall wall;
  Cluster cluster;
  ClusterNodeOptions options;
  // Both the store's wall and the network's, which the stamps are taken from.
  options.wall = &wall;
  options.network_wall = &wall;
  options.exchange.write_copies = 1;
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto text = [](std::string_view value) { return store::Bytes(value.begin(), value.end()); };
  const auto puts = [&](ClusterNode& node, const std::string& key) {
    const auto put = node.api().registers().commit(space_of(node), {heads::RegisterOp::put(key, text("v"))}, 10s);
    EXPECT_TRUE(put.mutation.finished) << put.mutation.why;
    return put.mutation.finished;
  };
  const auto has = [&](ClusterNode& node, const std::string& key) {
    const auto read = node.api().registers().get(space_of(node), key, 10s);
    EXPECT_TRUE(read.finished) << read.why;
    return read.value && !(read.value->tombstone && read.value->siblings.empty());
  };
  const auto converges = [&](ClusterNode& node) { return node.api().heads().read(space_of(node), HeadRead::converged, 10s).finished; };

  auto old = Context::Registers::defaults();
  old.form.concurrent = heads::ConcurrentRule::later_write_wins;
  ASSERT_TRUE(b.api().registers().open(space_name, old, 10s).opened);
  ASSERT_TRUE(puts(b, "k"));
  ASSERT_TRUE(a.api().registers().open(space_name, Context::Registers::defaults(), 10s).opened);
  ASSERT_TRUE(wait_until([&] { return converges(a) && holds_head_of(a, b); }, 20s));
  ASSERT_TRUE(has(a, "k"));
  ASSERT_TRUE(exchange_on(a).keeps_holders_table());

  // Cut off from each other in this space, each still showing the other its record.
  for (auto* node : {&a, &b})
    node->interpose(
        [](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message&) -> std::optional<dannan::net::Handled> {
          const auto& n = numbers();
          for (const auto cut : {n.put_history_entry, n.put_commit, n.accept_commit, n.get_history_entry, n.has_history_entry, n.get_heads,
                                 n.get_history_record, n.get_committed, n.get_current, n.notice})
            if (type == cut) return dannan::net::Handled::failed(503, "cut", "cut off by the test");
          return std::nullopt;
        });
  ASSERT_TRUE(puts(b, "other"));
  const auto reformed = a.api().registers().reform(space_of(a), 10s);
  ASSERT_TRUE(reformed.mutation.finished) << reformed.mutation.why;
  const auto removed = a.api().registers().commit(space_of(a), {heads::RegisterOp::remove("k")}, 10s);
  ASSERT_TRUE(removed.mutation.finished) << removed.mutation.why;
  ASSERT_FALSE(has(a, "k"));
  ASSERT_FALSE(has(a, "other")) << "the two were not cut off: the case proves nothing";

  b.stop();
  ASSERT_TRUE(cluster.dead_to(a, b.id()));
  a.interpose({});
  b.interpose({});
  const auto before = b.calls_of(numbers().get_heads);
  b.start();
  ASSERT_TRUE(cluster.converged());
  ASSERT_TRUE(wait_until([&] { return b.calls_of(numbers().get_heads) > before; }, 20s)) << "the starting member was never asked";
  (void)ask(a, Freshness::fresh, 2s);
  wall.advance(24h * 31);
  ASSERT_TRUE(puts(a, "kk"));

  ASSERT_TRUE(b.api().registers().open(space_name, Context::Registers::defaults(), 10s).opened);
  ASSERT_TRUE(wait_until([&] { return converges(a) && converges(b) && has(a, "other") && holds_head_of(a, b); }, 30s)) << "b's head never came";
  EXPECT_FALSE(has(a, "k")) << "the removed register came back from the member that was starting";
  EXPECT_FALSE(has(b, "k"));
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

// ---- unwatch fences delivery (0.8.6) -------------------------------------------
// Once unwatch returns nothing more is delivered for the token. The tracker's own space watch
// is withdrawn with none of its locks held, since that watch's notice takes them.

// An executor that runs what it is given on its io context, as any would, and counts the posts:
// a notice is known to be queued, not yet run.
struct Posts {
  std::mutex mutex;
  std::condition_variable changed;
  int count = 0;
  bool reached(int n) {
    std::unique_lock lock(mutex);
    return changed.wait_for(lock, 10s, [&] { return count >= n; });
  }
};

struct CountingExecutor {
  boost::asio::io_context::executor_type inner;
  Posts* posts;

  boost::asio::execution_context& query(boost::asio::execution::context_t) const noexcept { return inner.context(); }
  CountingExecutor require(boost::asio::execution::blocking_t::never_t) const { return *this; }
  template <typename Function>
  void execute(Function function) const {
    boost::asio::require(inner, boost::asio::execution::blocking.never).execute(std::move(function));
    {
      std::lock_guard lock(posts->mutex);
      ++posts->count;
    }
    posts->changed.notify_all();
  }
  friend bool operator==(const CountingExecutor& a, const CountingExecutor& b) noexcept { return a.inner == b.inner && a.posts == b.posts; }
};

// What a tracker's report says, as the public notice gives it.
CaughtUp caught_up_of(const heads::CaughtUpReport& report) {
  CaughtUp out;
  out.caught_up = report.caught_up;
  return out;
}

TEST(HeadsCaughtUp, ANoticeHeldWhenTheWatchIsWithdrawnIsNotDelivered) {
  Notices notices;
  boost::asio::io_context held;
  Posts posts;
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  a.start();
  (void)space_on(a).converged();
  heads::CaughtUpTracker tracker(services_of(a));
  const auto token = tracker.watch(CountingExecutor{held.get_executor(), &posts}, [&](heads::CaughtUpReport) { notices.sink()(CaughtUp{}); });
  ASSERT_TRUE(posts.reached(1));
  tracker.unwatch(token);
  held.run();
  EXPECT_EQ(notices.size(), 0u);
}

TEST(HeadsCaughtUp, UnwatchFromInsideTheNoticeReturnsAndTheNoticeRunsOnce) {
  Notices notices;
  boost::asio::io_context held;
  Posts posts;
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  auto& b = cluster.add("b", joiner());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  ASSERT_TRUE(catches_up(b, a));
  uint64_t token = 0;
  const auto sink = notices.sink();
  const auto watch = b.api().heads().watch_caught_up(space_of(b), CountingExecutor{held.get_executor(), &posts}, [&](CaughtUp caught_up) {
    sink(std::move(caught_up));
    b.api().heads().unwatch_caught_up(space_of(b), token);
  });
  ASSERT_TRUE(watch.watching) << watch.why;
  token = watch.token;
  ASSERT_TRUE(posts.reached(1));
  // A second notice queued behind the first: b falls behind.
  hold_back(b);
  write_key(a, "ahead");
  ASSERT_TRUE(posts.reached(2));
  held.run();
  EXPECT_EQ(notices.size(), 1u);
}

TEST(HeadsCaughtUp, UnwatchWaitsForTheNoticeRunningOnAnotherThread) {
  dannan::test::Gate latch;
  dannan::test::GateOpener opener(latch);
  boost::asio::io_context io;
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  a.start();
  (void)space_on(a).converged();
  auto& space = space_on(a);
  const auto base = space.watches();
  std::atomic<bool> finished{false};
  heads::CaughtUpTracker tracker(services_of(a));
  const auto token = tracker.watch(io.get_executor(), [&](heads::CaughtUpReport) {
    latch.enter_and_wait();
    finished = true;
  });
  std::thread runner([&] { io.run(); });
  ASSERT_TRUE(latch.wait_for_entries(1));
  auto unwatched = std::async(std::launch::async, [&] {
    tracker.unwatch(token);
    return finished.load();
  });
  // The tracker went idle and withdrew its space watch: unwatch is closing the watch's gate now.
  ASSERT_TRUE(wait_until([&] { return space.watches() == base; }, 10s));
  latch.open();
  ASSERT_EQ(unwatched.wait_for(10s), std::future_status::ready);
  EXPECT_TRUE(unwatched.get()) << "unwatch returned while the notice still ran";
  runner.join();
}

TEST(HeadsCaughtUp, ATrackerStoppedWithNoticesQueuedDeliversNothing) {
  Notices notices;
  boost::asio::io_context held;
  Posts posts;
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  a.start();
  (void)space_on(a).converged();
  heads::CaughtUpTracker tracker(services_of(a));
  tracker.watch(CountingExecutor{held.get_executor(), &posts}, [&](heads::CaughtUpReport) { notices.sink()(CaughtUp{}); });
  ASSERT_TRUE(posts.reached(1));
  tracker.stop();
  held.run();
  EXPECT_EQ(notices.size(), 0u);
}

// The tracker goes idle while its own space watch's notice runs on its strand. Its space watch is
// withdrawn with the tracker's lock released, so the notice, which takes that lock, finishes and
// unwatch returns. Before, unwatch held the lock while it waited for the notice. The tracker is
// made active again while the old notice is still latched: a new space watch, and the old notice
// then runs as a local move, which settles again and changes nothing.
TEST(HeadsCaughtUp, ATrackerGoingIdleWhileItsSpaceNoticeRunsFinishes) {
  Notices first;
  Notices second;
  dannan::test::Gate latch;
  dannan::test::GateOpener opener(latch);
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  a.start();
  (void)space_on(a).converged();
  auto& space = space_on(a);
  const auto base = space.watches();
  std::atomic<bool> latching{false};
  heads::CaughtUpTracker tracker(services_of(a, [&] {
    if (latching.exchange(false)) latch.enter_and_wait();
  }));
  const auto executor = a.context().time().executor();
  const auto token = tracker.watch(executor, [&](heads::CaughtUpReport report) { first.sink()(caught_up_of(report)); });
  ASSERT_EQ(space.watches(), base + 1);
  latching = true;
  write_key(a, "moved");
  ASSERT_TRUE(latch.wait_for_entries(1));

  auto unwatched = std::async(std::launch::async, [&] { tracker.unwatch(token); });
  ASSERT_TRUE(wait_until([&] { return space.watches() == base; }, 10s));
  // Active again before the old notice is let go.
  auto rewatched =
      std::async(std::launch::async, [&] { return tracker.watch(executor, [&](heads::CaughtUpReport report) { second.sink()(caught_up_of(report)); }); });
  ASSERT_EQ(rewatched.wait_for(10s), std::future_status::ready) << "the tracker's lock was held while its space notice ran";
  EXPECT_EQ(space.watches(), base + 1);
  latch.open();
  ASSERT_EQ(unwatched.wait_for(10s), std::future_status::ready) << "unwatch deadlocked against the tracker's space notice";
  EXPECT_EQ(space.watches(), base + 1);
  EXPECT_TRUE(second.last_is(true));
  tracker.unwatch(rewatched.get());
  EXPECT_EQ(space.watches(), base);
}

// The tracker's hold is taken before its space watch's gate, never after: an answer that leaves the
// tracker idle withdraws the watch under the hold, so the watch's notice may not take the hold inside
// the gate. Both happen here to one watch. What fails is ThreadSanitizer's lock order; without it the
// case shows the calls alone.
TEST(HeadsCaughtUp, ATrackerLeftIdleByAnAnswerAfterItsSpaceNoticeKeepsOneLockOrder) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  cluster.add("b", joiner());
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  (void)space_on(a).converged();
  auto& space = space_on(a);
  const auto base = space.watches();
  std::atomic<int> noticed{0};
  std::function<void()> answer_ask;
  auto services = services_of(a, [&] { ++noticed; });
  services.ask = [&](const dannan::membership::NodeRecord&, std::chrono::milliseconds, boost::asio::any_io_executor strand,
                     std::function<void(dannan::net::CallOutcome)> done) -> std::shared_ptr<dannan::net::CallHandle> {
    answer_ask = [strand, done] { boost::asio::post(strand, [done] { done(dannan::net::CallOutcome{}); }); };
    return nullptr;
  };
  heads::CaughtUpTracker tracker(std::move(services));
  std::promise<heads::CaughtUpReport> answer;
  auto answered = answer.get_future();
  tracker.query(Freshness::table, 60s, a.context().time().executor(), [&](heads::CaughtUpReport report) { answer.set_value(std::move(report)); });
  ASSERT_EQ(space.watches(), base + 1);
  ASSERT_TRUE(answer_ask) << "the peer was not asked";
  write_key(a, "moved");
  ASSERT_TRUE(wait_until([&] { return noticed > 0; }, 10s));
  answer_ask();
  ASSERT_EQ(answered.wait_for(10s), std::future_status::ready);
  EXPECT_TRUE(wait_until([&] { return space.watches() == base; }, 10s)) << "the space watch stayed after the last answer";
  tracker.stop();
}

// Driven idle, active and idle again, by watches and by queries, the tracker leaves exactly the
// space watches it should: one while active, none once idle, before each call returns.
TEST(HeadsCaughtUp, ATrackerIdleAndActiveAgainLeavesNoSpaceWatchBehind) {
  Cluster cluster;
  auto& a = cluster.add("a", founder());
  a.start();
  (void)space_on(a).converged();
  auto& space = space_on(a);
  const auto base = space.watches();
  heads::CaughtUpTracker tracker(services_of(a));
  const auto executor = a.context().time().executor();
  for (int round = 0; round < 3; ++round) {
    const auto token = tracker.watch(executor, [](heads::CaughtUpReport) {});
    EXPECT_EQ(space.watches(), base + 1);
    const auto other = tracker.watch(executor, [](heads::CaughtUpReport) {});
    EXPECT_EQ(space.watches(), base + 1);
    tracker.unwatch(token);
    EXPECT_EQ(space.watches(), base + 1);
    tracker.unwatch(other);
    EXPECT_EQ(space.watches(), base);
    // A query this node answers at once goes idle again before it returns.
    auto answer = std::make_shared<std::promise<heads::CaughtUpReport>>();
    auto future = answer->get_future();
    tracker.query(Freshness::table, 5s, executor, [answer](heads::CaughtUpReport report) { answer->set_value(std::move(report)); });
    EXPECT_EQ(space.watches(), base);
    ASSERT_EQ(future.wait_for(10s), std::future_status::ready);
    write_key(a, "round" + std::to_string(round));
    EXPECT_EQ(space.watches(), base);
  }
  tracker.stop();
  EXPECT_EQ(space.watches(), base);
}

}  // namespace
}  // namespace dagda
