//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Two release lines over one state: a store a released build wrote, moved to this one, and the way
// back. Each step is a program of its own line, tools/crossline/, run as a child process. The
// released lines' programs are built in their own trees and named by the environment,
// DAGDA_CROSSLINE_070 and DAGDA_CROSSLINE_086; a case whose program is not given skips and says so.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

#include "dannan/test/fixtures/child_process.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda {
namespace {

using namespace std::chrono_literals;

constexpr uint64_t day_ms = 24ULL * 60 * 60 * 1000;

struct ReleasedLine {
  const char* name;
  const char* variable;
};
void PrintTo(const ReleasedLine& line, std::ostream* out) { *out << line.name; }

// What a program printed, and how it ended.
struct Said {
  int code = -1;
  std::string text;
  bool has(const std::string& line) const { return ("\n" + text).find("\n" + line + "\n") != std::string::npos; }
};

class CrossLine : public testing::TestWithParam<ReleasedLine> {
 protected:
  void SetUp() override {
    const char* given = std::getenv(GetParam().variable);
    if (!given) GTEST_SKIP() << GetParam().variable << " does not name the " << GetParam().name << " program";
    _released = given;
    ASSERT_TRUE(std::filesystem::exists(_released)) << _released;
    ASSERT_TRUE(std::filesystem::exists(_today)) << _today;
  }

  Said released(std::vector<std::string> steps) { return run(_released, GetParam().name, std::move(steps)); }
  Said today(std::vector<std::string> steps) { return run(_today, "today", std::move(steps)); }

  // The move's custody step, what it replaces copied aside first, and the way back's.
  void keep_custody() {
    for (const auto& node : nodes) std::filesystem::copy(custody(node), kept(node), std::filesystem::copy_options::recursive);
  }
  void put_custody_back() {
    for (const auto& node : nodes) {
      std::filesystem::remove_all(custody(node));
      std::filesystem::copy(kept(node), custody(node), std::filesystem::copy_options::recursive);
    }
  }

  std::vector<std::string> nodes{"a"};
  // The stores' wall. A register's stamp goes by the machine's own clock, and a commit is refused where
  // one is ahead of the wall, so the wall starts past any time a case can end at.
  uint64_t wall_ms =
      static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch() + 1h).count());

 private:
  std::filesystem::path custody(const std::string& node) const { return store() / node / "node"; }
  std::filesystem::path kept(const std::string& node) const { return _dir.path() / ("custody-" + node); }
  std::filesystem::path store() const { return _dir.path() / "store"; }

  // One program over the store, at the wall the last one ended on.
  Said run(const std::string& program, const std::string& line, std::vector<std::string> steps) {
    std::string names;
    for (const auto& node : nodes) names += (names.empty() ? "" : ",") + node;
    std::vector<std::string> words{program,  store().string(),       "--line", line, "--nodes", names, "--copies", std::to_string(nodes.size()),
                                   "--wall", std::to_string(wall_ms)};
    words.insert(words.end(), steps.begin(), steps.end());
    const auto deadline = std::chrono::steady_clock::now() + 180s;
    dannan::test::ChildProcess child(words, _dir.path() / ("log-" + std::to_string(_runs++)));
    Said out;
    out.text = child.read_all(deadline);
    std::erase(out.text, '\r');
    out.code = child.wait(deadline).value_or(-1);
    std::istringstream in(out.text);
    for (std::string said; std::getline(in, said);)
      if (said.starts_with("wall ")) wall_ms = std::stoull(said.substr(5));
    return out;
  }

  dannan::test::TempDir _dir;
  std::string _released;
  std::string _today = std::string(DAGDA_BINARY_DIR) + "/crossline";
  int _runs = 0;
};

// Test 1 of the collection rule: a state this build has written, opened by a released one, which
// lets go and sweeps past its own grace. What only a named claim holds is still there.
TEST_P(CrossLine, WhatANamedClaimHoldsOutlivesAReleasedBuildsGrace) {
  ASSERT_EQ(released({"write", "1", "commit", "kept", "1"}).code, 0);
  keep_custody();
  const auto here = today({"upgrade", "write", "3", "commit", "loose", "3", "remove", "loose", "hold", "2", "commit", "held", "2", "remove", "held"});
  ASSERT_EQ(here.code, 0) << here.text;
  put_custody_back();

  const auto back = released({"collect", "report", "1", "report", "2", "report", "3"});
  ASSERT_EQ(back.code, 0) << "the way back is refused: " << back.text;
  EXPECT_TRUE(back.has("object 1 a held claimed")) << back.text;
  EXPECT_TRUE(back.has("object 3 a gone unclaimed")) << "nothing was collected, so nothing is tested: " << back.text;
  EXPECT_TRUE(back.has("object 2 a held claimed")) << "freed while a named claim held it: " << back.text;
}

// Test 11: the times this build wrote for what nothing claims are read by a released one, so its
// wait goes on from them and does not start again.
TEST_P(CrossLine, TheTimesOfWhatNothingClaimsAreReadByAReleasedBuild) {
  ASSERT_EQ(released({"write", "1", "commit", "kept", "1"}).code, 0);
  keep_custody();
  const auto here = today({"upgrade", "write", "2", "commit", "gone", "2", "sweep", "remove", "gone", "sweep", "report", "2"});
  ASSERT_EQ(here.code, 0) << here.text;
  ASSERT_TRUE(here.has("object 2 a held unclaimed")) << here.text;
  put_custody_back();

  wall_ms += 22 * day_ms;
  const auto back = released({"sweep", "report", "2", "days", "11", "sweep", "report", "2", "report", "1"});
  ASSERT_EQ(back.code, 0) << "the way back is refused: " << back.text;
  EXPECT_TRUE(back.has("object 2 a held unclaimed")) << "gone inside the grace: " << back.text;
  EXPECT_TRUE(back.has("object 2 a gone unclaimed")) << "the wait started again: " << back.text;
  EXPECT_TRUE(back.has("object 1 a held claimed")) << back.text;
}

// Test 13: a store of a released line's data shrinks in ordinary running. What is replaced after the
// move goes within the grace on every member, with no operator's act, and what is named stays.
TEST_P(CrossLine, WhatIsReplacedAfterTheMoveGoesOnEveryMember) {
  nodes = {"a", "b"};
  const auto before = released({"write", "1", "commit", "kept", "1", "write", "2", "commit", "replaced", "2", "sweep", "report", "2"});
  ASSERT_EQ(before.code, 0) << before.text;
  ASSERT_TRUE(before.has("object 2 a held claimed") && before.has("object 2 b held claimed")) << before.text;

  const auto after = today({"upgrade", "sweep", "remove", "replaced", "collect", "report", "1", "report", "2"});
  ASSERT_EQ(after.code, 0) << after.text;
  for (const auto& node : nodes) {
    EXPECT_TRUE(after.has("object 1 " + node + " held claimed")) << after.text;
    EXPECT_TRUE(after.has("object 2 " + node + " gone unclaimed")) << after.text;
  }
}

INSTANTIATE_TEST_SUITE_P(Released, CrossLine, testing::Values(ReleasedLine{"0.7.0", "DAGDA_CROSSLINE_070"}, ReleasedLine{"0.8.6", "DAGDA_CROSSLINE_086"}),
                         [](const auto& given) { return std::string(given.param.name) == "0.7.0" ? "v070" : "v086"; });

}  // namespace
}  // namespace dagda
