//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The examples the guides quote, each run as a process (the maintainer's ruling, 2026-11-23): an
// example that no longer builds fails the build, and one that no longer does what it shows fails
// here. Each exits 0 only when what it shows happened. Dannan's examples_test, for Dagda's.

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <vector>

#include "dannan/test/fixtures/child_process.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda {
namespace {

using Clock = std::chrono::steady_clock;

// The example's exit code, its output kept for the failure message.
int run(const std::string& name, std::string& output) {
  dannan::test::TempDir dir;
  dannan::test::ChildProcess child({std::string(DAGDA_EXAMPLES_DIR) + "/" + name}, dir.path() / (name + ".log"));
  output = child.read_all(Clock::now() + std::chrono::seconds(300));
  return child.wait(Clock::now() + std::chrono::seconds(30)).value_or(-1);
}

class Examples : public ::testing::TestWithParam<std::string> {};

TEST_P(Examples, EachRunsAndSucceeds) {
  std::string output;
  EXPECT_EQ(run(GetParam(), output), 0) << output;
}

INSTANTIATE_TEST_SUITE_P(Guides, Examples, ::testing::Values("registers", "leases", "fenced_write", "simulated", "caught_up", "agreement", "founding"),
                         [](const auto& example) { return example.param; });

}  // namespace
}  // namespace dagda
