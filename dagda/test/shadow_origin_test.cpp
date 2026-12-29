//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The shadow claims' origin is reserved (the collection rule, draft 3, test 16): no author is given it,
// no node runs under it, and no head whose clock lists it is taken, by any way a head comes in. The
// ledger's part, a claim given under it, is in ledger_shadow_claims_test.cpp.

#include <gtest/gtest.h>

#include <algorithm>
#include <deque>
#include <span>
#include <stdexcept>
#include <string>

#include "dagda/contract/shadow_claim.h"
#include "dagda/heads/replica.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/heads.h"
#include "dannan/identity/node_identity.h"

namespace dagda {
namespace {

using contract::shadow_origin;

// Gives the ids it was handed, in order, and then the last one for ever.
class ScriptedEntropy final : public dannan::crypto::Entropy {
 public:
  explicit ScriptedEntropy(std::deque<dannan::identity::NodeId> ids) : _ids(std::move(ids)) {}
  void fill(std::span<uint8_t> out) override {
    ASSERT_EQ(out.size(), _ids.front().bytes.size());
    std::copy(_ids.front().bytes.begin(), _ids.front().bytes.end(), out.begin());
    if (_ids.size() > 1) _ids.pop_front();
    ++draws;
  }
  int draws = 0;

 private:
  std::deque<dannan::identity::NodeId> _ids;
};

TEST(ShadowOrigin, AnAuthorIsDrawnAgainWhenTheDrawIsTheReservedOne) {
  ScriptedEntropy entropy({shadow_origin, shadow_origin, test::author(7)});
  EXPECT_EQ(contract::draw_author(entropy), test::author(7));
  EXPECT_EQ(entropy.draws, 3);
}

TEST(ShadowOrigin, ANodeWhoseIdIsTheReservedOneDoesNotStart) {
  test::Cluster cluster;
  auto& a = cluster.add("a");
  ScriptedEntropy entropy({shadow_origin});
  ASSERT_EQ(dannan::identity::load_or_create_node_id(cluster.dir() / "a" / "node", cluster.ports().files(), entropy), shadow_origin);
  ASSERT_EQ(a.founding_id(), shadow_origin) << "the node would run under another id, so nothing is tested";
  try {
    a.start();
    ADD_FAILURE() << "a node runs under the reserved id";
  } catch (const std::runtime_error& refused) {
    EXPECT_NE(std::string(refused.what()).find(dannan::identity::to_string(shadow_origin)), std::string::npos) << refused.what();
  }
}

// The same head with an ordinary author in its clock is taken, so the clock is what refuses it.
TEST(ShadowOrigin, AHeadWhoseClockListsTheReservedOneIsRefused) {
  test::ReplicaBed bed;
  const auto genesis = bed.genesis();
  const auto named = test::record_with_clock(genesis.generation + 1, genesis.hash, {{test::author(1), 1}, {shadow_origin, 1}}, {"named"});
  const auto plain = test::record_with_clock(genesis.generation + 1, genesis.hash, {{test::author(1), 1}, {test::author(2), 1}}, {"plain"});

  auto stored = bed.open("stored");
  EXPECT_FALSE(stored->store_commit(named)) << "taken as a commit";
  EXPECT_FALSE(stored->history_contains(named.hash));
  EXPECT_FALSE(stored->accept_commit(test::accepted_by_two(named)));
  EXPECT_EQ(stored->committed().hash, genesis.hash);
  EXPECT_TRUE(stored->store_commit(plain));

  auto imported = bed.open("imported");
  EXPECT_FALSE(imported->import_history(test::rootless_entry(named))) << "taken as history";
  EXPECT_FALSE(imported->history_contains(named.hash));
  EXPECT_TRUE(imported->import_history(test::rootless_entry(plain)));

  // As a delta over a head this node has, the way a commit travels.
  const auto before = test::neutral_head_from(plain.payload);
  auto after = before;
  after.clock[shadow_origin] = 1;
  const auto next = test::record_after(plain, test::neutral_payload(after));
  EXPECT_FALSE(stored->store_commit(next, test::delta_between(before, after))) << "taken as a delta";
  EXPECT_FALSE(stored->history_contains(next.hash));
}

}  // namespace
}  // namespace dagda
