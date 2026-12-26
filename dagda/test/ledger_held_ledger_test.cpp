//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Requirement L3, at the ledger. Its other Macha cases drive a LocalStore
// and move with it (1c).
//
// Moved from Macha's tests/test_object_ledger.cpp (develop 5a06d3c):
// test_a_flush_does_not_wait_for_the_seed. The bounded future waits are a
// safety net against a hang, not a timing.

#include "dagda/test/fixtures/ledger.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dagda/ledger/held_ledger.h"
#include "dagda/test/fixtures/root.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::ledger {
namespace {

using namespace std::chrono_literals;
using test::id_of;
using test::key_of;
using test::quiet_logger;
using test::small_options;

// Each test's root: the file system the ledger is written through.
class LedgerHeldLedger : public ::testing::Test {
 protected:
  dannan::storage::FileSystem& files() { return _ports.files(); }

 private:
  test::TestPorts _ports;
};

// Macha: test_a_flush_does_not_wait_for_the_seed. A write's flush does not
// wait for a seed being built, and what it queued after the snapshot is
// applied over the seed.
TEST_F(LedgerHeldLedger, AFlushDoesNotWaitForTheSeed) {
  dannan::test::TempDir dir;
  HeldLedger ledger(dir.path(), key_of(16), small_options(), quiet_logger(), files());
  std::mt19937_64 random(21);
  const auto seeded_id = id_of(random);
  const auto later_id = id_of(random);
  std::promise<void> in_snapshot;
  std::promise<void> release;
  auto released = release.get_future().share();
  auto seeding = std::async(std::launch::async, [&] {
    ledger.seed([&] {
      ledger.drop_queued();
      in_snapshot.set_value();
      // The slow part of a seed, held open.
      released.wait();
      return std::vector<ObjectId>{seeded_id};
    });
  });
  in_snapshot.get_future().wait();
  // While the seed is held open: a write records and flushes, and returns.
  auto writing = std::async(std::launch::async, [&] {
    ledger.record(later_id, true);
    ledger.flush();
  });
  const bool flushed = writing.wait_for(5s) == std::future_status::ready;
  EXPECT_TRUE(flushed);
  EXPECT_FALSE(ledger.seeded());
  release.set_value();
  seeding.get();
  if (!flushed) writing.get();
  // Queued after the snapshot: applied over the seed by the seed itself.
  EXPECT_EQ(ledger.held(seeded_id), std::optional<bool>(true));
  EXPECT_EQ(ledger.held(later_id), std::optional<bool>(true));
  EXPECT_EQ(ledger.size(), 2u);
}

// Unseeded it answers nothing and keeps what is queued; seeded, every
// install that marks an id not held counts a removal, and a seed counts one.
TEST_F(LedgerHeldLedger, AnswersOnceSeededAndCountsRemovals) {
  dannan::test::TempDir dir;
  HeldLedger ledger(dir.path(), key_of(17), small_options(), quiet_logger(), files());
  std::mt19937_64 random(31);
  const auto a = id_of(random);
  const auto b = id_of(random);
  EXPECT_FALSE(ledger.seeded());
  EXPECT_FALSE(ledger.held(a).has_value());
  ledger.record(a, true);
  ledger.flush();
  EXPECT_EQ(ledger.size(), 0u);
  EXPECT_EQ(ledger.removals(), 0u);

  ledger.seed([&] { return std::vector<ObjectId>{}; });
  EXPECT_TRUE(ledger.seeded());
  // Queued before the seed and not dropped by its snapshot: applied over it.
  EXPECT_EQ(ledger.held(a), std::optional<bool>(true));
  EXPECT_EQ(ledger.held(b), std::optional<bool>(false));
  EXPECT_EQ(ledger.removals(), 1u);

  // The last change to an id wins, and only a not-held install counts.
  ledger.record(b, true);
  ledger.record(a, false);
  ledger.record(b, false);
  ledger.record(b, true);
  ledger.flush();
  EXPECT_EQ(ledger.held(a), std::optional<bool>(false));
  EXPECT_EQ(ledger.held(b), std::optional<bool>(true));
  EXPECT_EQ(ledger.removals(), 2u);
  const auto view = ledger.view();
  EXPECT_EQ(view.removals, 2u);
  EXPECT_EQ(view.records.ids(), std::vector<ObjectId>{b});
  // The record of a held object is 1 as eight big-endian bytes.
  EXPECT_EQ(view.records.get(b), std::optional<Bytes>(Bytes{0, 0, 0, 0, 0, 0, 0, 1}));
}

// A reopened ledger is seeded and holds what it held, with no walk; its
// removals start again from zero, and its check resumes where it stopped.
TEST_F(LedgerHeldLedger, AReopenedLedgerKnowsWhatItHeld) {
  dannan::test::TempDir dir;
  std::mt19937_64 random(32);
  std::vector<ObjectId> ids;
  for (int i = 0; i < 300; ++i) ids.push_back(id_of(random));
  {
    HeldLedger ledger(dir.path(), key_of(18), small_options(), quiet_logger(), files());
    ledger.seed([&] {
      auto sorted = ids;
      std::sort(sorted.begin(), sorted.end());
      return sorted;
    });
    ledger.record(ids[0], false);
    ledger.flush();
    ledger.set_verify_next(0x1234);
    EXPECT_EQ(ledger.verify_next(), 0x1234);
  }
  EXPECT_TRUE(std::filesystem::exists(dir.path() / "seeded"));
  std::ifstream verify(dir.path() / "verify-next");
  std::string text;
  std::getline(verify, text);
  EXPECT_EQ(text, std::to_string(0x1234));

  HeldLedger reopened(dir.path(), key_of(18), small_options(), quiet_logger(), files());
  EXPECT_TRUE(reopened.seeded());
  EXPECT_EQ(reopened.size(), ids.size() - 1);
  EXPECT_EQ(reopened.held(ids[0]), std::optional<bool>(false));
  for (size_t i = 1; i < ids.size(); ++i) EXPECT_EQ(reopened.held(ids[i]), std::optional<bool>(true));
  EXPECT_EQ(reopened.removals(), 0u);
  EXPECT_EQ(reopened.verify_next(), 0x1234);
}

// The ids under one two-byte prefix, in order, and none of its neighbours'.
TEST_F(LedgerHeldLedger, ListsTheIdsUnderATwoBytePrefix) {
  dannan::test::TempDir dir;
  HeldLedger ledger(dir.path(), key_of(19), small_options(), quiet_logger(), files());
  std::mt19937_64 random(33);
  std::vector<ObjectId> all;
  std::vector<ObjectId> wanted;
  for (int i = 0; i < 600; ++i) {
    auto id = id_of(random);
    // Around 0x1234: the one before, itself, the one after.
    id.bytes[0] = 0x12;
    id.bytes[1] = static_cast<uint8_t>(0x33 + i % 3);
    if (i % 3 == 1) wanted.push_back(id);
    all.push_back(id);
  }
  // At the ends of the id space too.
  ObjectId first{};
  ObjectId last{};
  last.bytes.fill(0xff);
  all.push_back(first);
  all.push_back(last);
  std::sort(all.begin(), all.end());
  std::sort(wanted.begin(), wanted.end());
  ledger.seed([&] { return all; });
  EXPECT_EQ(ledger.held_with_prefix(0x1234), wanted);
  EXPECT_EQ(ledger.held_with_prefix(0x0000), std::vector<ObjectId>{first});
  EXPECT_EQ(ledger.held_with_prefix(0xffff), std::vector<ObjectId>{last});
  EXPECT_TRUE(ledger.held_with_prefix(0x5555).empty());
}

// ---- Object classes (the cluster design, 2026-12-26): a holder knows the classes an object was
// written under, or knows that it does not.

HeldClasses named(std::set<std::string> names) { return {.unknown = false, .stored_kind = false, .names = std::move(names)}; }
HeldClasses of_stored_kind() { return {.unknown = false, .stored_kind = true, .names = {}}; }

TEST_F(LedgerHeldLedger, AClassIsKeptAcrossARestart) {
  dannan::test::TempDir dir;
  std::mt19937_64 random(41);
  const auto a = id_of(random);
  const auto b = id_of(random);
  const auto absent = id_of(random);
  {
    HeldLedger ledger(dir.path(), key_of(20), small_options(), quiet_logger(), files());
    EXPECT_FALSE(ledger.classes(a).has_value()) << "unseeded, it cannot say";
    ledger.seed([] { return std::vector<ObjectId>{}; });
    ledger.record_written(a, "archive");
    ledger.record_written(b, "");
    ledger.flush();
    EXPECT_EQ(ledger.classes(a), std::optional(named({"archive"})));
  }
  HeldLedger reopened(dir.path(), key_of(20), small_options(), quiet_logger(), files());
  EXPECT_EQ(reopened.held(a), std::optional<bool>(true));
  EXPECT_EQ(reopened.classes(a), std::optional(named({"archive"})));
  EXPECT_EQ(reopened.classes(b), std::optional(of_stored_kind()));
  EXPECT_FALSE(reopened.classes(absent).has_value());
}

// "An id written under two classes is held for each."
TEST_F(LedgerHeldLedger, AnObjectWrittenUnderTwoClassesIsOfBoth) {
  dannan::test::TempDir dir;
  HeldLedger ledger(dir.path(), key_of(21), small_options(), quiet_logger(), files());
  ledger.seed([] { return std::vector<ObjectId>{}; });
  std::mt19937_64 random(42);
  const auto id = id_of(random);
  // In one flush, then in another.
  ledger.record_written(id, "archive");
  ledger.record_written(id, "cache");
  ledger.flush();
  EXPECT_EQ(ledger.classes(id), std::optional(named({"archive", "cache"})));
  ledger.record_written(id, "");
  ledger.flush();
  EXPECT_EQ(ledger.classes(id), std::optional(HeldClasses{.unknown = false, .stored_kind = true, .names = {"archive", "cache"}}));
  // Found again by the check against the disk: nothing is forgotten.
  ledger.record(id, true);
  ledger.flush();
  EXPECT_EQ(ledger.classes(id), std::optional(HeldClasses{.unknown = false, .stored_kind = true, .names = {"archive", "cache"}}));
}

TEST_F(LedgerHeldLedger, ARemovedObjectsClassesGoWithIt) {
  dannan::test::TempDir dir;
  HeldLedger ledger(dir.path(), key_of(22), small_options(), quiet_logger(), files());
  ledger.seed([] { return std::vector<ObjectId>{}; });
  std::mt19937_64 random(43);
  const auto id = id_of(random);
  ledger.record_written(id, "archive");
  ledger.flush();
  ledger.record(id, false);
  ledger.record_written(id, "cache");
  ledger.flush();
  EXPECT_EQ(ledger.classes(id), std::optional(named({"cache"})));
  ledger.record(id, false);
  ledger.flush();
  EXPECT_FALSE(ledger.classes(id).has_value());
}

// The disk does not say an object's class. Where none was ever named there is none to have lost;
// after that, a record made from the disk says it does not know.
TEST_F(LedgerHeldLedger, ARecordRebuiltFromTheDiskIsOfUnknownClassOnceAnyWasNamed) {
  dannan::test::TempDir dir;
  std::mt19937_64 random(44);
  const auto old_object = id_of(random);
  const auto classed = id_of(random);
  const auto found = id_of(random);
  HeldLedger ledger(dir.path(), key_of(23), small_options(), quiet_logger(), files());
  ledger.seed([&] { return std::vector<ObjectId>{old_object}; });
  EXPECT_EQ(ledger.classes(old_object), std::optional(of_stored_kind()));
  EXPECT_FALSE(std::filesystem::exists(dir.path() / "classed"));
  ledger.record_written(classed, "archive");
  ledger.flush();
  EXPECT_TRUE(std::filesystem::exists(dir.path() / "classed"));
  EXPECT_EQ(ledger.classes(old_object), std::optional(of_stored_kind())) << "a record that stands is believed";

  ledger.record(found, true);
  ledger.flush();
  ASSERT_TRUE(ledger.classes(found).has_value());
  EXPECT_TRUE(ledger.classes(found)->unknown);

  ledger.seed([&] {
    auto all = std::vector<ObjectId>{old_object, classed, found};
    std::sort(all.begin(), all.end());
    return all;
  });
  for (const auto& id : {old_object, classed, found}) {
    ASSERT_TRUE(ledger.classes(id).has_value());
    EXPECT_TRUE(ledger.classes(id)->unknown);
  }
}

// A store that names no class writes the records it always has, and no new file.
TEST_F(LedgerHeldLedger, AStoreWithNoNamedClassIsAsItWas) {
  dannan::test::TempDir dir;
  HeldLedger ledger(dir.path(), key_of(24), small_options(), quiet_logger(), files());
  ledger.seed([] { return std::vector<ObjectId>{}; });
  std::mt19937_64 random(45);
  const auto id = id_of(random);
  ledger.record_written(id, "");
  ledger.flush();
  EXPECT_EQ(ledger.view().records.get(id), std::optional<Bytes>(Bytes{0, 0, 0, 0, 0, 0, 0, 1}));
  EXPECT_FALSE(std::filesystem::exists(dir.path() / "classed"));
}

TEST_F(LedgerHeldLedger, AnotherHolderSuppliesTheClassesThisOneLost) {
  dannan::test::TempDir dir;
  HeldLedger ledger(dir.path(), key_of(25), small_options(), quiet_logger(), files());
  ledger.seed([] { return std::vector<ObjectId>{}; });
  std::mt19937_64 random(46);
  const auto id = id_of(random);
  const auto not_held = id_of(random);
  ledger.record_written(id, "archive");
  ledger.flush();
  ledger.record(id, false);
  ledger.flush();
  ledger.record(id, true);
  ledger.flush();
  ASSERT_TRUE(ledger.classes(id).has_value());
  ASSERT_TRUE(ledger.classes(id)->unknown);
  // One that does not know either leaves it unknown, whatever it adds.
  ledger.learn(id, HeldClasses{.unknown = true, .stored_kind = false, .names = {"cache"}});
  ledger.flush();
  EXPECT_EQ(ledger.classes(id), std::optional(HeldClasses{.unknown = true, .stored_kind = false, .names = {"cache"}}));
  ledger.learn(id, named({"archive"}));
  ledger.learn(not_held, named({"archive"}));
  ledger.flush();
  EXPECT_EQ(ledger.classes(id), std::optional(named({"archive", "cache"})));
  EXPECT_EQ(ledger.held(not_held), std::optional<bool>(false)) << "what is said of an object does not make it held";
}

TEST_F(LedgerHeldLedger, AClassNameItCannotKeepIsRefused) {
  dannan::test::TempDir dir;
  HeldLedger ledger(dir.path(), key_of(26), small_options(), quiet_logger(), files());
  ledger.seed([] { return std::vector<ObjectId>{}; });
  std::mt19937_64 random(47);
  const auto id = id_of(random);
  const std::string longest(HeldLedger::max_class_name, 'c');
  EXPECT_THROW(ledger.record_written(id, longest + "c"), std::invalid_argument);
  EXPECT_THROW(ledger.learn(id, named({longest + "c"})), std::invalid_argument);
  ledger.flush();
  EXPECT_EQ(ledger.held(id), std::optional<bool>(false));
  ledger.record_written(id, longest);
  ledger.flush();
  EXPECT_EQ(ledger.classes(id), std::optional(named({longest})));
  // More classes than a record names: it says there may be others.
  for (size_t i = 0; i < HeldLedger::max_classes; ++i) ledger.record_written(id, "class-" + std::to_string(i));
  ledger.flush();
  ASSERT_TRUE(ledger.classes(id).has_value());
  EXPECT_TRUE(ledger.classes(id)->unknown);
  EXPECT_EQ(ledger.classes(id)->names.size(), HeldLedger::max_classes);
}

// A write under a named class while the first walk's seed is being built: the seed's snapshot
// has the object, and says nothing of its class.
TEST_F(LedgerHeldLedger, AClassNamedBeforeTheSeedIsKept) {
  dannan::test::TempDir dir;
  HeldLedger ledger(dir.path(), key_of(16), small_options(), quiet_logger(), files());
  std::mt19937_64 random(22);
  const auto older = id_of(random);
  const auto named = id_of(random);
  const auto both = id_of(random);
  const auto gone = id_of(random);
  ledger.record_put(named, PutClasses::written("one"), true);
  ledger.record_put(both, PutClasses::written("one"), false);
  ledger.record_put(gone, PutClasses::written("one"), true);
  ledger.record(gone, false);
  ledger.seed([&] {
    ledger.drop_queued();
    std::vector<ObjectId> present{older, named, both};
    std::sort(present.begin(), present.end());
    return present;
  });
  EXPECT_EQ(ledger.classes(older), (HeldClasses{.unknown = false, .stored_kind = true, .names = {}}));
  EXPECT_EQ(ledger.classes(named), (HeldClasses{.unknown = false, .stored_kind = false, .names = {"one"}}));
  // Held before the walk, when no class had been named, and written again under one.
  EXPECT_EQ(ledger.classes(both), (HeldClasses{.unknown = false, .stored_kind = true, .names = {"one"}}));
  EXPECT_EQ(ledger.classes(gone), std::nullopt);
}

// A copy is of the classes its holder says, and of no other.
TEST_F(LedgerHeldLedger, ACopyIsOfTheClassesItsHolderSays) {
  dannan::test::TempDir dir;
  HeldLedger ledger(dir.path(), key_of(16), small_options(), quiet_logger(), files());
  std::mt19937_64 random(23);
  const auto id = id_of(random);
  const auto lost = id_of(random);
  ledger.seed([] { return std::vector<ObjectId>{}; });
  const HeldClasses one{.unknown = false, .stored_kind = false, .names = {"one"}};
  const HeldClasses unknown{.unknown = true, .stored_kind = false, .names = {}};
  ledger.record_put(id, PutClasses::copied(one), true);
  ledger.record_put(lost, PutClasses::copied(unknown), true);
  ledger.flush();
  EXPECT_EQ(ledger.classes(id), one);
  EXPECT_EQ(ledger.classes(lost), unknown);
  // A holder that knows supplies what one that did not left unknown.
  ledger.record_put(lost, PutClasses::copied(one), false);
  ledger.flush();
  EXPECT_EQ(ledger.classes(lost), one);
}

// A put under a named class returned, and the node stopped before the first walk's seed was
// marked. The next walk finds the object with nothing to say its class: unknown, not its stored
// kind's.
TEST_F(LedgerHeldLedger, AClassNamedBeforeASeedThatNeverEndedIsUnknown) {
  dannan::test::TempDir dir;
  std::mt19937_64 random(24);
  const auto named = id_of(random);
  {
    HeldLedger ledger(dir.path(), key_of(16), small_options(), quiet_logger(), files());
    ledger.record_put(named, PutClasses::written("one"), true);
    ledger.flush();
    ASSERT_FALSE(ledger.seeded());
  }
  HeldLedger ledger(dir.path(), key_of(16), small_options(), quiet_logger(), files());
  ledger.seed([&] {
    ledger.drop_queued();
    return std::vector<ObjectId>{named};
  });
  EXPECT_EQ(ledger.classes(named), (HeldClasses{.unknown = true, .stored_kind = false, .names = {}}));
}

// The first `count` of the names class-100, class-101 and on, from `from`.
HeldClasses numbered(size_t from, size_t count, bool unknown) {
  HeldClasses out{.unknown = unknown, .stored_kind = false, .names = {}};
  for (size_t i = 0; i < count; ++i) out.names.insert("class-" + std::to_string(100 + from + i));
  return out;
}

// Two holders that learn from each other end with one record, whichever asked first, and then have
// nothing more to say.
TEST_F(LedgerHeldLedger, HoldersThatJoinTheirClassesAgree) {
  constexpr auto most = HeldLedger::max_classes;
  const HeldClasses not_known{.unknown = true, .stored_kind = false, .names = {}};
  const std::vector<HeldClasses> all{
      of_stored_kind(),
      named({"archive"}),
      named({"cache"}),
      HeldClasses{.unknown = false, .stored_kind = true, .names = {"cache"}},
      not_known,
      HeldClasses{.unknown = true, .stored_kind = false, .names = {"archive"}},
      numbered(0, most, false),
      numbered(0, most, true),
      numbered(1, most, false),
      numbered(20, most, false),
      numbered(3, most - 1, true),
  };
  for (size_t i = 0; i < all.size(); ++i)
    for (size_t j = 0; j < all.size(); ++j) {
      SCOPED_TRACE(std::to_string(i) + " and " + std::to_string(j));
      const auto joined = HeldLedger::join(all[i], all[j]);
      EXPECT_EQ(joined, HeldLedger::join(all[j], all[i]));
      EXPECT_EQ(HeldLedger::join(joined, all[i]), joined);
      EXPECT_EQ(HeldLedger::join(all[j], joined), joined);
      EXPECT_LE(joined.names.size(), most);
      const auto value = HeldLedger::join_values(HeldLedger::value_of(all[i]), HeldLedger::value_of(all[j]));
      EXPECT_EQ(value, HeldLedger::value_of(joined));
      EXPECT_EQ(HeldLedger::classes_of(value), joined);
    }
  EXPECT_EQ(HeldLedger::join(named({"archive"}), of_stored_kind()), (HeldClasses{.unknown = false, .stored_kind = true, .names = {"archive"}}));
  EXPECT_EQ(HeldLedger::join(not_known, named({"archive"})), named({"archive"}));
  EXPECT_EQ(HeldLedger::join(not_known, not_known), not_known);
  // One more than a record names: the first in order, and that there may be others.
  EXPECT_EQ(HeldLedger::join(numbered(1, most, false), numbered(0, 1, false)), numbered(0, most, true));
  // A value nobody here can read, and a record that names no class at all, say nothing.
  for (const auto& says_nothing : {Bytes{1, 2, 3}, Bytes{}, HeldLedger::value_of(HeldClasses{})}) {
    EXPECT_EQ(HeldLedger::classes_of(says_nothing), not_known);
    EXPECT_EQ(HeldLedger::join_values(says_nothing, HeldLedger::value_of(named({"archive"}))), HeldLedger::value_of(named({"archive"})));
  }
}

// A record that left a class out for want of room stays unknown when a holder that knows its own
// classes is heard: that one does not say which was left out.
TEST_F(LedgerHeldLedger, AClassLeftOutIsNotForgottenWhenAnotherHolderIsHeard) {
  dannan::test::TempDir dir;
  HeldLedger ledger(dir.path(), key_of(16), small_options(), quiet_logger(), files());
  ledger.seed([] { return std::vector<ObjectId>{}; });
  std::mt19937_64 random(26);
  const auto id = id_of(random);
  for (const auto& name : numbered(0, HeldLedger::max_classes + 1, false).names) ledger.record_written(id, name);
  ledger.flush();
  ASSERT_EQ(ledger.classes(id), std::optional(numbered(0, HeldLedger::max_classes, true)));
  ledger.learn(id, numbered(0, 1, false));
  ledger.flush();
  EXPECT_EQ(ledger.classes(id), std::optional(numbered(0, HeldLedger::max_classes, true)));
  ledger.record_put(id, PutClasses::copied(numbered(1, 1, false)), false);
  ledger.flush();
  EXPECT_EQ(ledger.classes(id), std::optional(numbered(0, HeldLedger::max_classes, true)));
}

// A put of an object held already, under a class it has, writes nothing.
TEST_F(LedgerHeldLedger, ARepeatedPutWritesNothing) {
  dannan::test::TempDir dir;
  HeldLedger ledger(dir.path(), key_of(16), small_options(), quiet_logger(), files());
  std::mt19937_64 random(25);
  const auto named = id_of(random);
  const auto plain = id_of(random);
  ledger.seed([] { return std::vector<ObjectId>{}; });
  const auto written = [&] {
    uintmax_t bytes = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dir.path()))
      if (entry.is_regular_file()) bytes += entry.file_size();
    return bytes;
  };
  // Before any class is named, and after.
  ledger.record_put(plain, PutClasses::written(""), true);
  ledger.flush();
  auto before = written();
  ledger.record_put(plain, PutClasses::written(""), false);
  ledger.flush();
  EXPECT_EQ(written(), before);
  ledger.record_put(named, PutClasses::written("one"), true);
  ledger.flush();
  EXPECT_GT(written(), before);
  before = written();
  ledger.record_put(named, PutClasses::written("one"), false);
  ledger.record_put(plain, PutClasses::copied({.unknown = false, .stored_kind = true, .names = {}}), false);
  ledger.flush();
  EXPECT_EQ(written(), before);
  EXPECT_EQ(ledger.classes(named), (HeldClasses{.unknown = false, .stored_kind = false, .names = {"one"}}));
}

}  // namespace
}  // namespace dagda::ledger
