//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// dagda-restamp on stopped nodes (TODO/2026-12-13-future-stamp.md, design tests 2, 4, 7 and 12):
// two holders of an hlc register space, stamped ahead of the tool's wall, are each rewritten alike
// and take the one commit back up together; a running node, a wrong head and an --at past the
// wall are refused with nothing written; the clock ceiling's report.
//
// The nodes commit on the real clock and the tool is given a wall an hour behind it, so every
// stamp is an hour ahead of the machine the tool runs on: the case of a clock put right.

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "dagda/context.h"
#include "dagda/heads/offline_restamp.h"
#include "dagda/heads/register_map.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/root.h"
#include "dagda/test/fixtures/store.h"
#include "dannan/test/fixtures/child_process.h"
#include "dannan/test/fixtures/stepped_time.h"

namespace dagda {
namespace {

using namespace std::chrono_literals;
using heads::Hash256;
using test::Cluster;
using test::ClusterNode;

const std::string space_name = "test/restamp";
constexpr auto deadline = std::chrono::milliseconds(10000);
constexpr uint64_t hour_ms = 3'600'000;

store::Bytes bytes(std::string_view text) { return store::Bytes(text.begin(), text.end()); }

uint64_t real_ms() {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

// The ports a composition root lends the tool, from the tests' root, with a wall the test sets.
struct Offline {
  explicit Offline(uint64_t wall_ms) : wall(wall_ms) {}
  heads::OfflineRestampPorts ports() {
    return {root.files(), root.store_files(), wall, time, threads, observations, progress, dannan::status::ScopedLogger(sink, "restamp")};
  }

  test::TestPorts root;
  dannan::test::SteppedWall wall;
  dannan::test::SteppedTime time;
  std::shared_ptr<test::RecordingSink> sink = std::make_shared<test::RecordingSink>();
  dannan::supervise::SupervisedThreads threads{&root.wall(), &root.steady(), sink};
  dannan::status::Observations observations;
  dannan::supervise::StartupProgress progress;
};

// A holder, as the tool is pointed at it once it is stopped: its keys taken while it ran.
struct Holder {
  ClusterNode& node;
  heads::OfflineRestampKeys keys;
  heads::OfflineRestampTarget target;
};

Holder holder_of(ClusterNode& node) {
  Holder out{node, {}, {}};
  out.keys.content = test::known_answer_key();
  out.keys.node_local = std::make_shared<const domain::StorageKey>(node.node_local_key());
  out.target.state = node.state();
  out.target.space = space_name;
  out.target.self = node.id();
  return out;
}

heads::SpaceId open_registers(ClusterNode& node) {
  const auto opened = node.api().registers().open(space_name, Context::Registers::defaults(), deadline);
  EXPECT_TRUE(opened.opened) << opened.why;
  return opened.space;
}

// The head a node reads its space at once it has converged.
std::optional<Hash256> head_of(ClusterNode& node, const heads::SpaceId& space) {
  const auto read = node.api().heads().read(space, HeadRead::converged, deadline);
  if (!read.view) return std::nullopt;
  return read.view->hash;
}

// Both read the space at the same head.
bool agree(ClusterNode& a, ClusterNode& b, const heads::SpaceId& space) {
  return test::wait_until(
      [&] {
        const auto left = head_of(a, space);
        return left && left == head_of(b, space);
      },
      20s);
}

// Two holders of the space with three registers committed on `a`, both on its head; stopped.
struct TwoHolders {
  TwoHolders() : a(cluster.add("a")), b(cluster.add("b")) {
    cluster.start_all();
    EXPECT_TRUE(cluster.converged());
    space = open_registers(a);
    EXPECT_EQ(open_registers(b), space);
    for (const auto* key : {"k1", "k2", "k3"}) {
      const auto put = a.api().registers().commit(space, {heads::RegisterOp::put(key, bytes(std::string("v-") + key))}, deadline);
      EXPECT_TRUE(put.mutation.finished) << put.mutation.why;
    }
    EXPECT_TRUE(agree(a, b, space));
    committed = head_of(a, space).value_or(Hash256{});
    on_a = std::make_unique<Holder>(holder_of(a));
    on_b = std::make_unique<Holder>(holder_of(b));
    a.stop();
    b.stop();
  }

  Cluster cluster;
  ClusterNode& a;
  ClusterNode& b;
  heads::SpaceId space{};
  Hash256 committed{};
  std::unique_ptr<Holder> on_a;
  std::unique_ptr<Holder> on_b;
};

// Design test 2. Every holder restamped with the same head and --at writes the same commit, a
// second run writes nothing, and started again the two hold it, read their registers as they
// were, and take each other's next commit.
TEST(HeadsOfflineRestamp, HoldersRestampedAlikeWriteOneCommitAndRunOnIt) {
  TwoHolders holders;
  Offline offline(real_ms() - hour_ms);
  const auto wall_ms = offline.wall.unix_ms();

  const auto view_a = heads::offline_restamp_view(holders.on_a->target, holders.on_a->keys, offline.ports());
  const auto view_b = heads::offline_restamp_view(holders.on_b->target, holders.on_b->keys, offline.ports());
  EXPECT_EQ(view_a.head, holders.committed);
  EXPECT_EQ(view_b.head, view_a.head);
  EXPECT_EQ(view_b.generation, view_a.generation);
  EXPECT_EQ(view_a.ahead, 3u);
  EXPECT_GT(view_a.highest_ms, wall_ms);
  EXPECT_NE(view_a.line().find("registers_ahead 3"), std::string::npos) << view_a.line();

  const uint64_t at = wall_ms - 1000;
  const auto on_a = heads::offline_restamp(holders.on_a->target, holders.on_a->keys, offline.ports(), view_a.head, at);
  const auto on_b = heads::offline_restamp(holders.on_b->target, holders.on_b->keys, offline.ports(), view_b.head, at);
  EXPECT_TRUE(on_a.written);
  EXPECT_TRUE(on_b.written);
  EXPECT_EQ(on_a.head, on_b.head) << "the same head and --at give the same commit on every holder";
  EXPECT_EQ(on_a.generation, view_a.generation);
  EXPECT_EQ(on_a.restamped, 3u);
  EXPECT_LE(on_a.highest_ms, wall_ms);

  const auto again = heads::offline_restamp(holders.on_a->target, holders.on_a->keys, offline.ports(), view_a.head, at);
  EXPECT_FALSE(again.written) << again.line();
  EXPECT_EQ(again.head, on_a.head);
  const auto after = heads::offline_restamp_view(holders.on_a->target, holders.on_a->keys, offline.ports());
  EXPECT_EQ(after.head, on_a.head);
  EXPECT_EQ(after.ahead, 0u);

  holders.a.start();
  holders.b.start();
  ASSERT_TRUE(holders.cluster.converged());
  ASSERT_EQ(open_registers(holders.a), holders.space);
  ASSERT_EQ(open_registers(holders.b), holders.space);
  EXPECT_EQ(head_of(holders.a, holders.space), std::optional<Hash256>(on_a.head));
  EXPECT_EQ(head_of(holders.b, holders.space), std::optional<Hash256>(on_a.head));
  for (const auto* key : {"k1", "k2", "k3"}) {
    const auto read = holders.b.api().registers().get(holders.space, key, deadline);
    ASSERT_TRUE(read.finished && read.value) << key << ": " << read.why;
    EXPECT_EQ(read.value->value, bytes(std::string("v-") + key));
    EXPECT_LE(dannan::contract::HlcStamp{read.value->stamp}.unix_ms(), wall_ms) << key;
  }
  const auto next = holders.a.api().registers().commit(holders.space, {heads::RegisterOp::put("k4", bytes("v-k4"))}, deadline);
  ASSERT_TRUE(next.mutation.finished) << next.mutation.why;
  EXPECT_TRUE(test::wait_until([&] {
    (void)holders.b.api().heads().read(holders.space, HeadRead::converged, deadline);
    const auto there = holders.b.api().registers().get(holders.space, "k4", deadline);
    return there.finished && there.value;
  })) << "the holders refuse each other after a restamp alike";
}

// Design test 4. While the node runs it holds the state's lock: the tool refuses, saying so,
// and the space is as it was.
TEST(HeadsOfflineRestamp, ARunningNodeIsRefusedAndNothingIsWritten) {
  Cluster cluster;
  auto& a = cluster.add("a");
  a.start();
  const auto space = open_registers(a);
  const auto put = a.api().registers().commit(space, {heads::RegisterOp::put("k", bytes("v"))}, deadline);
  ASSERT_TRUE(put.mutation.finished) << put.mutation.why;
  const auto head = head_of(a, space).value_or(Hash256{});
  auto holder = holder_of(a);
  Offline offline(real_ms() - hour_ms);
  try {
    (void)heads::offline_restamp(holder.target, holder.keys, offline.ports(), head, offline.wall.unix_ms() - 1000);
    ADD_FAILURE() << "a running node's space was opened";
  } catch (const heads::OfflineRestampRefused& refused) {
    EXPECT_NE(std::string(refused.what()).find("in use"), std::string::npos) << refused.what();
  }
  EXPECT_THROW((void)heads::offline_restamp_view(holder.target, holder.keys, offline.ports()), heads::OfflineRestampRefused);
  EXPECT_EQ(head_of(a, space), std::optional<Hash256>(head));
}

// Design test 7. A head that is not the one stored, an --at past the wall and a space this state
// does not hold are each refused, and the head stays as it was.
TEST(HeadsOfflineRestamp, AWrongHeadAnAtPastTheWallAndAnUnknownSpaceAreRefused) {
  TwoHolders holders;
  Offline offline(real_ms() - hour_ms);
  auto& on_a = *holders.on_a;
  const auto wall_ms = offline.wall.unix_ms();

  Hash256 wrong = holders.committed;
  wrong.bytes[0] ^= 0xFF;
  try {
    (void)heads::offline_restamp(on_a.target, on_a.keys, offline.ports(), wrong, wall_ms - 1000);
    ADD_FAILURE() << "a head not stored here was rewritten";
  } catch (const heads::OfflineRestampRefused& refused) {
    EXPECT_NE(std::string(refused.what()).find("is not the head stored here"), std::string::npos) << refused.what();
  }
  try {
    (void)heads::offline_restamp(on_a.target, on_a.keys, offline.ports(), holders.committed, wall_ms + 1);
    ADD_FAILURE() << "an --at past the wall was taken";
  } catch (const heads::OfflineRestampRefused& refused) {
    EXPECT_NE(std::string(refused.what()).find("ahead of this machine's wall"), std::string::npos) << refused.what();
  }
  auto elsewhere = on_a.target;
  elsewhere.space = "test/never-opened";
  try {
    (void)heads::offline_restamp_view(elsewhere, on_a.keys, offline.ports());
    ADD_FAILURE() << "a space this state does not hold was opened";
  } catch (const heads::OfflineRestampRefused& refused) {
    EXPECT_NE(std::string(refused.what()).find("holds no space"), std::string::npos) << refused.what();
  }
  auto missing = on_a.target;
  missing.state = holders.cluster.dir() / "no-such-state";
  EXPECT_THROW((void)heads::offline_restamp_view(missing, on_a.keys, offline.ports()), heads::OfflineRestampRefused);
  EXPECT_FALSE(std::filesystem::exists(missing.state)) << "a refusal makes nothing";

  const auto view = heads::offline_restamp_view(on_a.target, on_a.keys, offline.ports());
  EXPECT_EQ(view.head, holders.committed) << "nothing was committed by a refusal";
  EXPECT_EQ(view.ahead, 3u);
}

// Design test 12. The ceiling's report: within the bound it says so; past it, it names when the
// wall reaches it and the new-identity rejoin, never that the space is clear; sealed in custody,
// it names the command that reads it.
TEST(HeadsOfflineRestamp, TheCeilingReportNamesTheWaitOrTheRejoin) {
  const uint64_t wall = 1'800'000'000'000ull;
  const auto within = heads::offline_restamp_ceiling_report(wall + 4000, false, wall, 5000ms);
  EXPECT_NE(within.find("is within 5000 ms"), std::string::npos) << within;

  const auto past = heads::offline_restamp_ceiling_report(wall + hour_ms, false, wall, 5000ms);
  EXPECT_NE(past.find("until the wall reaches " + std::to_string(wall + hour_ms - 5000)), std::string::npos) << past;
  EXPECT_NE(past.find("rejoins under a new identity"), std::string::npos) << past;
  EXPECT_EQ(past.find("clear"), std::string::npos) << past;

  const auto sealed = heads::offline_restamp_ceiling_report(std::nullopt, true, wall, 5000ms);
  EXPECT_NE(sealed.find("dannan-custody ceiling"), std::string::npos) << sealed;
  EXPECT_EQ(sealed.find("clear"), std::string::npos) << sealed;
  const auto none = heads::offline_restamp_ceiling_report(std::nullopt, false, wall, 5000ms);
  EXPECT_NE(none.find("no clock ceiling"), std::string::npos) << none;
}

// The tool: --version, usage errors with exit 2, and a refusal on stderr with exit 1.
TEST(HeadsOfflineRestamp, TheToolsUsageVersionAndRefusal) {
  dannan::test::TempDir dir;
  const std::string tool = std::string(DAGDA_BINARY_DIR) + "/dagda-restamp";
  ASSERT_TRUE(std::filesystem::exists(tool));
  const auto run = [&](std::vector<std::string> arguments, const std::string& log) {
    arguments.insert(arguments.begin(), tool);
    dannan::test::ChildProcess child(arguments, dir.path() / log);
    const auto output = child.read_all(std::chrono::steady_clock::now() + 60s);
    const auto code = child.wait(std::chrono::steady_clock::now() + 60s);
    return std::make_pair(code, output);
  };
  {
    const auto [code, output] = run({"--version"}, "version.log");
    EXPECT_EQ(code, std::optional<int>(0));
    const std::string version = DAGDA_PROJECT_VERSION " ";
    EXPECT_EQ(output.substr(0, version.size()), version);
  }
  EXPECT_EQ(run({}, "none.log").first, std::optional<int>(2));
  const std::vector<std::string> common{"--state",          (dir.path() / "state").string(),
                                        "--node-state",     (dir.path() / "node").string(),
                                        "--cluster-key",    (dir.path() / "cluster.key").string(),
                                        "--passphrase-env", "DAGDA_TEST_PASSPHRASE",
                                        "--space",          space_name};
  auto both = common;
  both.insert(both.end(), {"--print", "--head", std::string(64, '0'), "--at", "1"});
  EXPECT_EQ(run(both, "both.log").first, std::optional<int>(2)) << "--print and --head together";
  auto short_head = common;
  short_head.insert(short_head.end(), {"--head", "abcd", "--at", "1"});
  EXPECT_EQ(run(short_head, "short.log").first, std::optional<int>(2)) << "a head that is not 64 hex digits";
  ::setenv("DAGDA_TEST_PASSPHRASE", "dagda", 1);
  auto print = common;
  print.push_back("--print");
  const auto [code, output] = run(print, "print.log");
  std::ifstream log(dir.path() / "print.log");
  const std::string errors((std::istreambuf_iterator<char>(log)), std::istreambuf_iterator<char>());
  EXPECT_EQ(code, std::optional<int>(1)) << errors;
  EXPECT_NE(errors.find("dagda-restamp: "), std::string::npos) << "the refusal goes to stderr: " << errors;
}

}  // namespace
}  // namespace dagda
