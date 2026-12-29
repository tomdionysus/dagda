//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// A local copy that fails its check is never mended silently (the coordinator, 2026-12-27; the
// collection rethink's test 23): a put or a fetch that replaces one says so once, at WARN and by
// name, and counts it. A disk that spoils its bytes would otherwise look sound for as long as the
// other copies last.

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "dagda/store/control_objects.h"
#include "dagda/store/local_store.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/store.h"

namespace dagda::store {
namespace {

using dannan::status::LogLevel;
using test::pattern;

constexpr uint64_t store_limit = 64ull << 20;

std::string mended(const ObjectId& id) { return "replaced a local copy that failed its check object=" + to_string(id); }

// Flips the last byte of the store's only pack: the one record's payload or tag.
void corrupt_only_pack(const std::filesystem::path& root) {
  std::filesystem::path pack;
  for (const auto& entry : std::filesystem::directory_iterator(root / "packs")) {
    if (entry.path().extension() != ".pack") continue;
    ASSERT_TRUE(pack.empty()) << "more than one pack";
    pack = entry.path();
  }
  ASSERT_FALSE(pack.empty()) << "no pack";
  std::fstream file(pack, std::ios::in | std::ios::out | std::ios::binary);
  file.seekg(-1, std::ios::end);
  char byte{};
  file.read(&byte, 1);
  ASSERT_TRUE(file.good());
  file.seekp(-1, std::ios::end);
  byte = static_cast<char>(byte ^ 0x5a);
  file.write(&byte, 1);
  file.flush();
  ASSERT_TRUE(file.good());
}

TEST(StoreMendedCopy, APutThatReplacesABadLooseCopySaysSoAndCountsIt) {
  test::StoreBed bed;
  const auto root = bed.dir.path() / "store";
  auto local = bed.open(root, LocalStoreOptions::loose_only(store_limit));
  const auto bytes = pattern(64 * 1024, 31);
  const auto id = object_id(bytes);
  ASSERT_TRUE(local->put(id, bytes));
  // A put of a sound copy says nothing.
  ASSERT_TRUE(local->put(id, bytes));
  EXPECT_FALSE(test::saw(*bed.sink, LogLevel::warn, mended(id)));
  EXPECT_EQ(local->diagnostics().bad_copies_replaced, 0u);

  test::corrupt_object(root, id);
  ASSERT_TRUE(local->put(id, bytes));
  EXPECT_EQ(local->get(id), std::optional<Bytes>{bytes});
  EXPECT_TRUE(test::saw(*bed.sink, LogLevel::warn, mended(id)));
  EXPECT_EQ(local->diagnostics().bad_copies_replaced, 1u);
}

TEST(StoreMendedCopy, APutThatReplacesABadPackedCopySaysSoAndCountsIt) {
  test::StoreBed bed;
  const auto root = bed.dir.path() / "store";
  LocalStoreOptions options;
  options.limit = store_limit;
  auto local = bed.open(root, options);
  const auto bytes = pattern(4096, 32);
  const auto id = object_id(bytes);
  ASSERT_TRUE(local->put(id, bytes));
  ASSERT_NO_FATAL_FAILURE(corrupt_only_pack(root));
  ASSERT_TRUE(local->put(id, bytes));
  EXPECT_EQ(local->get(id), std::optional<Bytes>{bytes});
  EXPECT_TRUE(test::saw(*bed.sink, LogLevel::warn, mended(id)));
  EXPECT_EQ(local->diagnostics().bad_copies_replaced, 1u);
}

// The CONTROL store's own mend: its copy fails its check and a peer's is fetched in its place.
TEST(StoreMendedCopy, AControlCopyFetchedAgainBecauseItWasBadSaysSo) {
  test::Cluster cluster;
  test::ClusterNodeOptions loose;
  loose.control.pack_threshold = 4096;
  auto& asker = cluster.add("asker", loose);
  auto& holder = cluster.add("holder");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto bytes = pattern(256 * 1024, 33);
  const auto id = object_id(bytes);
  ASSERT_TRUE(asker.control().put(id, bytes));
  ASSERT_TRUE(holder.control().put(id, bytes));
  test::corrupt_object(asker.state() / "metadata-objects", id);

  ControlObjectFetch fetch(asker.context(), asker.control(), asker.claims(), asker.data().claim_locks());
  ASSERT_TRUE(fetch.pull(id, {}));
  EXPECT_EQ(asker.control().get(id), std::optional<Bytes>{bytes});
  EXPECT_TRUE(test::saw(asker.log(), LogLevel::warn, mended(id)));
}

// The mend that fails: the copy here is bad and no peer sends a good one. The node's ledger still
// lists the object, so without a word here nothing tells the operator that it cannot be served.
// However often it is asked for, one line; and the figure ends when a good copy comes.
class StoreUnmendedCopy : public ::testing::TestWithParam<const char*> {};

TEST_P(StoreUnmendedCopy, ABadControlCopyThatNoPeerCanReplaceIsNamedOnceAndCountedUntilItIsMended) {
  test::Cluster cluster;
  test::ClusterNodeOptions loose;
  loose.control.pack_threshold = 4096;
  auto& asker = cluster.add("asker", loose);
  auto& holder = cluster.add("holder");
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());
  const auto bytes = pattern(256 * 1024, 34);
  const auto id = object_id(bytes);
  const auto absent = object_id(pattern(256 * 1024, 35));
  const auto line = [](const ObjectId& object) { return "a local copy failed its check and no peer sent a good one object=" + to_string(object); };

  ControlObjectFetch fetch(asker.context(), asker.control(), asker.claims(), asker.data().claim_locks());
  const auto ask = [&](const ObjectId& object) {
    const std::string form = GetParam();
    if (form == "pull") return fetch.pull(object, {});
    if (form == "in_turn") return fetch.pull_in_turn(object, std::chrono::seconds(5), {}).held;
    return fetch.fetch_within(object, std::chrono::seconds(5), dannan::sched::FrameType::speculative, {}).held;
  };

  // An object that is not here at all is another matter, and is not called a bad copy.
  EXPECT_FALSE(ask(absent));
  EXPECT_EQ(asker.log().count(LogLevel::warn, line(absent)), 0u);
  EXPECT_EQ(asker.control().diagnostics().bad_copies_held, 0u);

  ASSERT_TRUE(asker.control().put(id, bytes));
  test::corrupt_object(asker.state() / "metadata-objects", id);
  EXPECT_FALSE(ask(id));
  EXPECT_FALSE(ask(id));
  EXPECT_EQ(asker.log().count(LogLevel::warn, line(id)), 1u);
  EXPECT_EQ(asker.control().diagnostics().bad_copies_held, 1u);

  ASSERT_TRUE(holder.control().put(id, bytes));
  EXPECT_TRUE(ask(id));
  EXPECT_EQ(asker.control().get(id), std::optional<Bytes>{bytes});
  EXPECT_EQ(asker.control().diagnostics().bad_copies_held, 0u);
}

INSTANTIATE_TEST_SUITE_P(Forms, StoreUnmendedCopy, ::testing::Values("pull", "in_turn", "within"),
                         [](const ::testing::TestParamInfo<const char*>& form) { return std::string(form.param); });

}  // namespace
}  // namespace dagda::store
