//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The late claimer (TODO/ACTIVE.md, "The late claimer's code: the shape"): what a caller's delete had seen is kept
// on the member until a listing says the same, so a claim made before the delete and delivered after it is known.

#include <gtest/gtest.h>

#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <vector>

#include "dagda/ledger/delete_records.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/root.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::ledger {
namespace {

using namespace std::chrono_literals;
using contract::NodeId;
using contract::ReleaseHorizon;
using contract::RetentionClock;
using contract::SpaceCoverage;

constexpr auto grace = 1000ms;

ObjectId object(uint8_t n) {
  ObjectId out{};
  out.bytes[0] = n;
  return out;
}

NodeId author(uint32_t n) {
  NodeId out{};
  for (size_t i = 0; i < 4; ++i) out.bytes[i] = static_cast<uint8_t>(n >> (24 - 8 * i));
  return out;
}

contract::SpaceId space(uint8_t n) {
  contract::SpaceId out{};
  out.bytes[0] = n;
  return out;
}

DeleteRecords::ListingHandle listing(contract::Coverage spaces, std::vector<ObjectId> named = {}) {
  return std::make_shared<const ReleaseHorizon>(contract::Hash256{}, RetentionClock{}, contract::ReferencedSets(std::move(named), {}), std::move(spaces));
}

SpaceCoverage own(const RetentionClock& commits) {
  SpaceCoverage out;
  out.commits = commits;
  for (const auto& [writer, commit] : commits) out.own.insert(writer);
  return out;
}

class LedgerDeleteRecords : public ::testing::Test {
 protected:
  std::unique_ptr<DeleteRecords> open() {
    return std::make_unique<DeleteRecords>(_dir.path() / "deleted", test::key_of(0x4e), test::quiet_logger(), _ports.files());
  }

 private:
  dannan::test::TempDir _dir;
  test::TestPorts _ports;
};

TEST_F(LedgerDeleteRecords, AClaimTheDeleteHadSeenIsCoveredAndALaterOneIsNot) {
  const auto records = open();
  const std::vector ids{object(1), object(2)};
  records->note(ids, {{author(1), 5}, {author(3), 2}}, nullptr, 100);
  for (const auto& id : ids) {
    EXPECT_TRUE(records->covers(id, {author(1), 4}));
    EXPECT_TRUE(records->covers(id, {author(1), 5}));
    EXPECT_FALSE(records->covers(id, {author(1), 6}));
    EXPECT_TRUE(records->covers(id, {author(3), 2}));
    EXPECT_FALSE(records->covers(id, {author(2), 1}));
    EXPECT_FALSE(records->covers(id, {author(4), 1}));
    EXPECT_FALSE(records->covers(id, {author(0), 1}));
  }
  EXPECT_FALSE(records->covers(object(3), {author(1), 1}));
  EXPECT_EQ(records->size(), 2u);
}

TEST_F(LedgerDeleteRecords, ItOutlivesARestart) {
  open()->note(std::vector{object(1)}, {{author(1), 5}}, nullptr, 100);
  const auto records = open();
  EXPECT_EQ(records->size(), 1u);
  EXPECT_TRUE(records->covers(object(1), {author(1), 5}));
  records->note(std::vector{object(2)}, {{author(2), 7}}, nullptr, 200);
  EXPECT_TRUE(records->covers(object(1), {author(1), 5}));
  EXPECT_FALSE(records->covers(object(1), {author(2), 7}));
  EXPECT_TRUE(records->covers(object(2), {author(2), 7}));
}

// A member that never opened the space can leave no author out, whatever their number.
TEST_F(LedgerDeleteRecords, AClockOfEveryAuthorADeleteMayNameIsKeptWhole) {
  RetentionClock clock;
  for (uint32_t n = 1; n <= 65536; ++n) clock[author(n * 2)] = n;
  std::vector<ObjectId> ids;
  for (uint8_t n = 1; n <= 200; ++n) ids.push_back(object(n));
  open()->note(ids, clock, nullptr, 100);
  const auto records = open();
  EXPECT_EQ(records->size(), 200u);
  EXPECT_EQ(records->clocks(), 1u);
  for (const uint32_t n : {1u, 511u, 512u, 513u, 1024u, 1025u, 40000u, 65535u, 65536u}) {
    EXPECT_TRUE(records->covers(object(200), {author(n * 2), n})) << n;
    EXPECT_FALSE(records->covers(object(200), {author(n * 2), n + 1})) << n;
    EXPECT_FALSE(records->covers(object(200), {author(n * 2 + 1), 1})) << n;
  }
}

TEST_F(LedgerDeleteRecords, AClockPastTheBoundIsRefusedByNameAndNothingIsRecorded) {
  RetentionClock clock;
  for (uint32_t n = 1; n <= DeleteRecords::clock_authors_max + 1; ++n) clock[author(n)] = 1;
  const auto records = open();
  EXPECT_THROW(records->note(std::vector{object(1)}, clock, nullptr, 100), std::length_error);
  EXPECT_EQ(records->size(), 0u);
  EXPECT_FALSE(records->covers(object(1), {author(1), 1}));
}

TEST_F(LedgerDeleteRecords, ALaterDeleteKeepsTheHigherNumberOfEachAuthorAndTheFirstTime) {
  const auto records = open();
  records->note(std::vector{object(1), object(2)}, {{author(1), 5}, {author(2), 9}}, nullptr, 100);
  records->note(std::vector{object(1)}, {{author(1), 8}, {author(2), 3}, {author(3), 1}}, nullptr, 900);
  EXPECT_TRUE(records->covers(object(1), {author(1), 8}));
  EXPECT_TRUE(records->covers(object(1), {author(2), 9}));
  EXPECT_TRUE(records->covers(object(1), {author(3), 1}));
  EXPECT_FALSE(records->covers(object(2), {author(1), 8}));
  EXPECT_TRUE(records->covers(object(2), {author(1), 5}));
  EXPECT_EQ(records->size(), 2u);
  EXPECT_EQ(records->clocks(), 2u);
  (void)records->end(nullptr, 100, 900, grace);
  EXPECT_EQ(records->figures().oldest_unix_ms, 100u);
}

TEST_F(LedgerDeleteRecords, TheSameDeleteAgainAddsNothing) {
  const auto records = open();
  const std::vector ids{object(1), object(2)};
  for (int i = 0; i < 3; ++i) records->note(ids, {{author(1), 5}}, nullptr, 100);
  EXPECT_EQ(records->size(), 2u);
  EXPECT_EQ(records->clocks(), 1u);
}

TEST_F(LedgerDeleteRecords, AnAuthorTheListingCoversIsLeftOut) {
  const auto records = open();
  const auto covering = listing({{space(1), own({{author(1), 5}, {author(2), 3}})}});
  records->note(std::vector{object(1)}, {{author(1), 5}, {author(2), 3}}, covering, 100);
  EXPECT_EQ(records->size(), 0u);
  records->note(std::vector{object(1)}, {{author(1), 5}, {author(2), 4}}, covering, 100);
  EXPECT_EQ(records->size(), 1u);
  EXPECT_FALSE(records->covers(object(1), {author(1), 5}));
  EXPECT_TRUE(records->covers(object(1), {author(2), 4}));
}

// The inventory may be newer than the listing: until a listing stops naming the object, a repeat would be written.
TEST_F(LedgerDeleteRecords, ForAnObjectTheListingNamesNoAuthorIsLeftOut) {
  const auto records = open();
  const auto naming = listing({{space(1), own({{author(1), 5}})}}, {object(1)});
  records->note(std::vector{object(1), object(2)}, {{author(1), 5}}, naming, 100);
  EXPECT_TRUE(records->covers(object(1), {author(1), 5}));
  EXPECT_EQ(records->size(), 1u);
  EXPECT_EQ(records->end(naming, 100, 100, grace), 0u);
  EXPECT_EQ(records->end(listing({{space(1), own({{author(1), 5}})}}), 100, 100, grace), 1u);
  EXPECT_EQ(records->size(), 0u);
  EXPECT_EQ(records->clocks(), 0u);
}

TEST_F(LedgerDeleteRecords, AListingThatCannotSayItIsOverLeavesNoAuthorOut) {
  auto silent = own({{author(1), 5}});
  silent.says = false;
  auto unproved = own({{author(1), 5}});
  unproved.own.clear();
  const std::map<std::string, contract::Coverage> cases{
      {"no space", {}},
      {"behind the delete", {{space(1), own({{author(1), 4}})}}},
      {"heads that do not name all they reference", {{space(1), silent}}},
      {"an author not proved the space's own", {{space(1), unproved}}},
      {"an author two spaces list", {{space(1), own({{author(1), 5}})}, {space(2), unproved}}},
  };
  uint8_t n = 0;
  const auto records = open();
  for (const auto& [name, spaces] : cases) {
    const auto handle = listing(spaces);
    records->note(std::vector{object(++n)}, {{author(1), 5}}, handle, 100);
    EXPECT_TRUE(records->covers(object(n), {author(1), 5})) << name;
    EXPECT_EQ(records->end(handle, 100, 100, grace), 0u) << name;
  }
  EXPECT_EQ(records->end(nullptr, 100, 100, grace), 0u);
  EXPECT_EQ(records->size(), cases.size());
}

TEST_F(LedgerDeleteRecords, ARecordEndsOnlyWhenEveryAuthorOfItIsCoveredAndItsClockGoesWithTheLast) {
  const auto records = open();
  records->note(std::vector{object(1), object(2)}, {{author(1), 5}, {author(2), 3}}, nullptr, 100);
  records->note(std::vector{object(3)}, {{author(1), 5}}, nullptr, 100);
  EXPECT_EQ(records->end(listing({{space(1), own({{author(1), 5}})}}), 100, 100, grace), 1u);
  EXPECT_TRUE(records->covers(object(1), {author(1), 5}));
  EXPECT_FALSE(records->covers(object(3), {author(1), 5}));
  EXPECT_EQ(records->clocks(), 1u);
  const auto naming_one = listing({{space(1), own({{author(1), 5}, {author(2), 3}})}}, {object(2)});
  EXPECT_EQ(records->end(naming_one, 100, 100, grace), 1u);
  EXPECT_EQ(records->clocks(), 1u);
  EXPECT_TRUE(records->covers(object(2), {author(2), 3}));
  EXPECT_EQ(records->end(listing({{space(1), own({{author(1), 5}, {author(2), 3}})}}), 100, 100, grace), 1u);
  EXPECT_EQ(records->size(), 0u);
  EXPECT_EQ(records->clocks(), 0u);
}

TEST_F(LedgerDeleteRecords, AWalkIsBoundedAndItsFiguresAreAWholePass) {
  const auto records = open();
  for (uint8_t n = 1; n <= 5; ++n) records->note(std::vector{object(n)}, {{author(n), 1}}, nullptr, n * 1000u);
  EXPECT_EQ(records->end(nullptr, 2, 4500, grace), 0u);
  EXPECT_EQ(records->figures(), DeleteRecords::Figures{});
  (void)records->end(nullptr, 2, 4500, grace);
  EXPECT_EQ(records->figures(), DeleteRecords::Figures{});
  (void)records->end(nullptr, 2, 4500, grace);
  EXPECT_EQ(records->figures(), (DeleteRecords::Figures{5, 3, 1000}));
  // The next pass begins again, and one record a call is reached in turn.
  const auto covering = listing({{space(1), own({{author(4), 1}})}});
  size_t ended = 0;
  for (int i = 0; i < 4; ++i) ended += records->end(covering, 1, 4500, grace);
  EXPECT_EQ(ended, 1u);
  EXPECT_FALSE(records->covers(object(4), {author(4), 1}));
}

// The clocks lie before every object in the trie: a walk of the records never meets one, however many there are.
TEST_F(LedgerDeleteRecords, ManyRecordsUnderManyClocksAreAllKeptAndAllEnd) {
  std::mt19937_64 random(20261228);
  std::map<ObjectId, uint32_t> made;
  RetentionClock all;
  {
    const auto records = open();
    for (uint32_t n = 1; n <= 300; ++n) {
      std::vector<ObjectId> ids;
      for (int i = 0; i < 4; ++i) ids.push_back(test::id_of(random));
      records->note(ids, {{author(n), n}}, nullptr, 100);
      for (const auto& id : ids) made[id] = n;
      all[author(n)] = n;
    }
  }
  const auto records = open();
  EXPECT_EQ(records->size(), made.size());
  EXPECT_EQ(records->clocks(), 300u);
  for (const auto& [id, n] : made) EXPECT_TRUE(records->covers(id, {author(n), n}));
  // One delete of them all: every clock is merged with it, and the old ones go.
  std::vector<ObjectId> ids;
  for (const auto& [id, n] : made) ids.push_back(id);
  records->note(ids, all, nullptr, 200);
  EXPECT_EQ(records->size(), made.size());
  EXPECT_EQ(records->clocks(), 1u);
  for (const auto& [id, n] : made) EXPECT_TRUE(records->covers(id, {author(300), 300}));
  const auto covering = listing({{space(1), own(all)}});
  size_t ended = 0;
  for (int i = 0; i < 13; ++i) ended += records->end(covering, 100, 300, grace);
  EXPECT_EQ(ended, made.size());
  EXPECT_EQ(records->size(), 0u);
  EXPECT_EQ(records->clocks(), 0u);
}

TEST_F(LedgerDeleteRecords, AnIdNoObjectHasIsNotRecorded) {
  const auto records = open();
  ObjectId zero{};
  zero.bytes[23] = 1;
  records->note(std::vector{zero, ObjectId{}}, {{author(1), 5}}, nullptr, 100);
  EXPECT_EQ(records->size(), 0u);
  EXPECT_FALSE(records->covers(zero, {author(1), 5}));
  records->note(std::vector{object(1)}, {{author(1), 5}}, nullptr, 100);
  EXPECT_TRUE(records->covers(object(1), {author(1), 5}));
}

}  // namespace
}  // namespace dagda::ledger
