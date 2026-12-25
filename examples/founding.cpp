//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Founding a space kept on disk whose stores are all empty, through Node::space_founding(), on a
// two-node in-process cluster: both nodes serve the space, neither store may vote, and one act on
// one node opens them. The Agreement guide quotes it between its markers.

#include <gtest/gtest.h>

#include <boost/asio/thread_pool.hpp>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "dagda/agree/durable_store.h"
#include "dagda/agree/space_founding.h"
#include "dagda/node.h"
#include "dagda/test/fixtures/cluster.h"
#include "dannan/agree/agreement.h"

namespace dagda {
namespace {

TEST(Example, Founding) {
  const std::string space = "example/owners";
  // The stores' reads, writes and syncs block, so they have a thread of their own. It outlives the
  // nodes, whose agreements hold the stores.
  boost::asio::thread_pool disk(1);
  test::Cluster cluster;
  test::ClusterNodeOptions options;
  // Short here so the example ends soon; a host keeps the defaults.
  options.founding = {.settle = std::chrono::milliseconds(200), .ask = std::chrono::milliseconds(5000), .look_every = std::chrono::milliseconds(100)};
  auto& a = cluster.add("a", options);
  auto& b = cluster.add("b", options);
  cluster.found_agreement();
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  std::vector<std::shared_ptr<agree::DurableStore>> stores;
  for (auto* each : {&a, &b}) {
    auto& context = each->context();
    auto& node = each->dagda_node();
    const auto store = std::make_shared<agree::DurableStore>(agree::DurableStore::Parts{
        cluster.ports().files(), each->state() / "agree" / "owners", std::make_shared<const domain::StorageKey>(each->node_local_key()), domain::domain_v1,
        space, disk.get_executor(), context.time().executor(), context.logger("agree"), cluster.crypto().dannan()});
    // [serve]
    // On every node, the same store to both.
    context.agreement().serve(space, space, store);
    node.space_founding().serve(space, store);
    // [serve]
    context.nodes().advertise(space, {});
    stores.push_back(store);
  }
  // Nothing on either disk shows that the space is new, so neither store votes.
  EXPECT_FALSE(stores[0]->ready());
  EXPECT_FALSE(stores[1]->ready());

  auto& node = a.dagda_node();
  const auto executor = a.context().time().executor();
  // [found]
  // Once, on any one node, at an operator's word.
  const auto told = std::make_shared<std::promise<agree::FoundingReport>>();
  auto future = told->get_future();
  node.space_founding().found(space, std::chrono::seconds(30), executor, [told](agree::FoundingReport report) { told->set_value(std::move(report)); });
  const auto report = future.get();
  EXPECT_EQ(report.result, agree::FoundingReport::Result::founded) << report.why;
  // Every member is named, with what its store showed.
  for (const auto& member : report.members) EXPECT_EQ(member.state, agree::FoundingMember::State::opened) << member.why;
  // [found]
  EXPECT_EQ(report.members.size(), 2u);
  EXPECT_TRUE(stores[0]->ready());
  EXPECT_TRUE(stores[1]->ready());
}

}  // namespace
}  // namespace dagda
