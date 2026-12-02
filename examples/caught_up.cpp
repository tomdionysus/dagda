//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The caught-up signal through Context::Heads, on a two-node in-process cluster: a watch that
// follows whether a node is caught up in a space, the cheap table answer, and the fresh answer that
// covers a write another node accepted before the call. The Caught up guide quotes it between its
// markers.

#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "dagda/context.h"
#include "dagda/test/fixtures/cluster.h"

namespace dagda {
namespace {

store::Bytes bytes(std::string_view text) { return store::Bytes(text.begin(), text.end()); }

TEST(Example, CaughtUp) {
  test::Cluster cluster;
  auto& a = cluster.add("a");
  auto& b = cluster.add("b");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto deadline = std::chrono::milliseconds(10000);
  const auto opened = a.api().registers().open("example/sessions", Context::Registers::defaults(), deadline);
  ASSERT_TRUE(opened.opened) << opened.why;
  ASSERT_TRUE(b.api().registers().open("example/sessions", Context::Registers::defaults(), deadline).opened);
  const auto space = opened.space;

  // [watch]
  // Readiness follows the watch: it is posted where the space stands once the holders have been
  // asked, then each time that changes, either way. While it stands, b keeps its peers' heads, so
  // a table query answers at once.
  std::mutex mutex;
  std::optional<bool> ready;
  const auto watch = b.api().heads().watch_caught_up(space, b.context().time().executor(), [&](CaughtUp caught_up) {
    std::lock_guard lock(mutex);
    ready = caught_up.caught_up;
  });
  ASSERT_TRUE(watch.watching) << watch.why;
  // [watch]

  // [fresh]
  // a writes, and b serves a read that must see it: a fresh query asks every holder at the call
  // and answers true once b covers what they accepted before it, or false at the deadline.
  ASSERT_TRUE(a.api().registers().commit(space, {heads::RegisterOp::put("session/1", bytes("open"))}, deadline).mutation.finished);
  auto answer = std::make_shared<std::promise<CaughtUp>>();
  auto future = answer->get_future();
  b.api().heads().caught_up(space, heads::Freshness::fresh, deadline, b.context().time().executor(),
                            [answer](CaughtUp caught_up) { answer->set_value(std::move(caught_up)); });
  ASSERT_EQ(future.wait_for(deadline * 2), std::future_status::ready);
  const auto fresh = future.get();
  ASSERT_TRUE(fresh.finished) << fresh.why;
  EXPECT_TRUE(fresh.caught_up);
  EXPECT_EQ(fresh.peers_compared, 1u);
  // So the read b makes now sees a's write.
  const auto read = b.api().registers().get(space, "session/1", deadline);
  ASSERT_TRUE(read.finished) << read.why;
  ASSERT_TRUE(read.value);
  EXPECT_EQ(read.value->value, bytes("open"));
  // [fresh]

  ASSERT_TRUE(test::wait_until([&] {
    std::lock_guard lock(mutex);
    return ready.value_or(false);
  }));
  b.api().heads().unwatch_caught_up(space, watch.token);
}

}  // namespace
}  // namespace dagda
