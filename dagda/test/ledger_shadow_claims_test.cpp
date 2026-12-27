//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The shadow claim (the collection rule, draft 3, section 1; red tests 2, 3,
// 4 and 6 and the ledger's part of 1, 16 and 17). An object with a standing
// claim that names its space has one ordinary claim in the ledger every
// released build reads, under one fixed origin that is no author's, so a
// reader that knows nothing of named claims still answers "claimed", and no
// clock it holds releases that claim. What the released builds read (the
// marker, the journal, the records) holds nothing they did not write.
//
// Every case reads the shadow through claims(), which reads the old ledger
// alone.

#include <gtest/gtest.h>

#include <cerrno>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "dagda/contract/id_lookup.h"
#include "dagda/ledger/object_trie.h"
#include "dagda/ledger/retention.h"
#include "dagda/ledger/sealed_journal.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/root.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::ledger {
namespace {

using contract::ClaimKind;
using contract::NamedClaim;
using contract::SpaceId;
using contract::SpaceMark;

constexpr auto data = RetentionClass::data;
constexpr auto control = RetentionClass::control;
constexpr auto every = std::numeric_limits<uint64_t>::max();
// No author's clock comes near where a shadow's sequence begins.
constexpr uint64_t shadow_floor = uint64_t{1} << 63;

ObjectId object(uint8_t n) {
  ObjectId out{};
  out.bytes[0] = n;
  return out;
}

SpaceId space(uint16_t n) {
  SpaceId out{};
  out.bytes[0] = static_cast<uint8_t>(n >> 8);
  out.bytes[1] = static_cast<uint8_t>(n & 0xff);
  out.bytes[2] = 1;
  return out;
}

NodeId author(uint16_t n) {
  NodeId out{};
  out.bytes[0] = static_cast<uint8_t>(n >> 8);
  out.bytes[1] = static_cast<uint8_t>(n & 0xff);
  out.bytes[2] = 1;
  return out;
}

NamedClaim commit(uint16_t of, uint16_t by, uint64_t sequence) { return {space(of), ClaimKind::commit, author(by), sequence}; }
NamedClaim put(uint16_t of, uint16_t by, uint64_t number) { return {space(of), ClaimKind::put, author(by), number}; }

// The one claim the old ledger holds on an object claimed by name alone; none when it holds another number.
std::optional<RetentionDot> shadow_of(const RetentionStore& store, RetentionClass type, const ObjectId& id) {
  const auto adds = store.claims(type, id).adds;
  if (adds.size() != 1) return std::nullopt;
  return RetentionDot{adds.begin()->first, adds.begin()->second};
}

bool named_claim_stands(const RetentionStore& store, RetentionClass type, const ObjectId& id) {
  for (const auto& claim : store.named_claims(type, id)) {
    if (claim.claimed != 0) return true;
  }
  return false;
}

std::string read_text(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Every record of the trie a released build reads for a class, as it would be once opened.
std::map<ObjectId, Bytes> old_records(const std::filesystem::path& root, const char* trie) {
  std::map<ObjectId, Bytes> out;
  (void)ObjectTrie::read_only(root / trie, *test::known_answer_key(),
                              [&](const ObjectId& id, std::span<const uint8_t> record) { out[id] = Bytes(record.begin(), record.end()); });
  return out;
}

class LedgerShadowClaims : public ::testing::Test {
 protected:
  RetentionStore open() { return open_in(_dir.path()); }
  RetentionStore open_in(const std::filesystem::path& state) { return RetentionStore(state, test::known_answer_key(), test::quiet_logger(), _ports.files()); }
  // A store whose `fail_at`th sync fails, counted from its opening; none fails for zero.
  RetentionStore open_failing_at(const std::filesystem::path& state, uint64_t fail_at) {
    _syncs = 0;
    return RetentionStore(state, test::known_answer_key(), test::quiet_logger(), _ports.files(), 8ULL * 1024 * 1024, read_journal_file,
                          [this, fail_at](int fd) {
                            if (++_syncs != fail_at) return sync_journal_file(fd);
                            errno = EIO;
                            return -1;
                          });
  }
  std::filesystem::path root() const { return _dir.path() / "retention"; }

 private:
  dannan::test::TempDir _dir;
  test::TestPorts _ports;
  uint64_t _syncs = 0;
};

// Test 4: the question "is it claimed" is one read of the ledger every build reads.
TEST_F(LedgerShadowClaims, ANamedClaimPutsOneClaimInTheLedgerEveryBuildReads) {
  auto store = open();
  EXPECT_TRUE(store.retain_named(data, {{commit(1, 1, 5), {object(1)}}, {put(2, 3, 1), {object(1)}}}).empty());
  const auto shadow = shadow_of(store, data, object(1));
  ASSERT_TRUE(shadow) << "the old ledger holds " << store.claims(data, object(1)).adds.size() << " claims on it";
  EXPECT_GE(shadow->sequence, shadow_floor) << "an author's clock could reach it";
  EXPECT_TRUE(store.claims(control, object(1)).adds.empty()) << "a claim is of one class";
  EXPECT_TRUE(store.claims(data, object(2)).adds.empty()) << "nothing claims it";
}

TEST_F(LedgerShadowClaims, TheShadowsOriginIsOneAndNoAuthors) {
  dannan::test::TempDir other;
  auto store = open();
  auto second = open_in(other.path());
  (void)store.retain_named(data, {{commit(1, 1, 5), {object(1)}}, {put(2, 2, 9), {object(2)}}});
  (void)store.retain_named(control, {{commit(3, 3, 1), {object(3)}}});
  (void)second.retain_named(data, {{put(4, 4, 2), {object(4)}}});

  const auto first = shadow_of(store, data, object(1));
  ASSERT_TRUE(first);
  for (uint16_t n = 1; n <= 4; ++n) EXPECT_NE(first->origin, author(n)) << "author " << n << " would release it with its own clock";
  const auto of_a_put = shadow_of(store, data, object(2));
  const auto of_control = shadow_of(store, control, object(3));
  const auto of_another_store = shadow_of(second, data, object(4));
  ASSERT_TRUE(of_a_put);
  ASSERT_TRUE(of_control);
  ASSERT_TRUE(of_another_store);
  EXPECT_EQ(of_a_put->origin, first->origin);
  EXPECT_EQ(of_control->origin, first->origin);
  EXPECT_EQ(of_another_store->origin, first->origin) << "each store drew its own";
}

// Test 2: the shadow stands exactly when a named claim does.
TEST_F(LedgerShadowClaims, TheShadowStandsWhileAnyNamedClaimDoesAndGoesWithTheLast) {
  auto store = open();
  (void)store.retain_named(data, {{commit(1, 1, 5), {object(1)}}, {commit(2, 2, 5), {object(1)}}, {put(1, 1, 3), {object(1)}}});
  const auto shadow = shadow_of(store, data, object(1));
  ASSERT_TRUE(shadow);

  (void)store.release_named(data, {object(1)}, {space(1), {{author(1), 5}}, {}});
  EXPECT_EQ(shadow_of(store, data, object(1)), shadow) << "another space's commit and a put still claim it";
  (void)store.release_named(data, {object(1)}, {space(2), {{author(2), 5}}, {}});
  EXPECT_EQ(shadow_of(store, data, object(1)), shadow) << "the put is open";
  (void)store.release_named(data, {object(1)}, {space(1), {}, {{author(1), 3}}});
  EXPECT_TRUE(store.claims(data, object(1)).adds.empty()) << "no named claim stands and the shadow does";
  EXPECT_FALSE(store.retained(data, object(1)));
  EXPECT_TRUE(store.released(data, object(1)));
}

// The old ledger refuses an add at or below what a release has seen, so each new shadow takes a later number.
TEST_F(LedgerShadowClaims, AnObjectClaimedAgainAfterItsReleaseIsShadowedAgain) {
  auto store = open();
  uint64_t last = 0;
  for (uint64_t round = 1; round <= 3; ++round) {
    ASSERT_TRUE(store.retain_named(data, {{commit(1, 1, round), {object(1)}}}).empty());
    const auto shadow = shadow_of(store, data, object(1));
    ASSERT_TRUE(shadow) << "round " << round;
    EXPECT_GT(shadow->sequence, last) << "round " << round;
    last = shadow->sequence;
    (void)store.release_named(data, {object(1)}, {space(1), {{author(1), round}}, {}});
    ASSERT_TRUE(store.claims(data, object(1)).adds.empty()) << "round " << round;
  }
}

// Test 2, the stop forced between the two writes: whichever sync of a claim or a release is the last to
// happen, the state opens with a shadow exactly where a named claim stands.
TEST_F(LedgerShadowClaims, AStopAtAnySyncLeavesAShadowExactlyWhereANamedClaimStands) {
  for (const bool releasing : {false, true}) {
    for (uint64_t fail_at = 0; fail_at <= 4; ++fail_at) {
      SCOPED_TRACE(std::string(releasing ? "a release" : "a claim") + " whose sync " + std::to_string(fail_at) + " fails");
      dannan::test::TempDir state;
      if (releasing) {
        auto store = open_in(state.path());
        ASSERT_TRUE(store.retain_named(data, {{commit(1, 1, 5), {object(1), object(2)}}, {commit(2, 1, 5), {object(2)}}}).empty());
      }
      {
        auto store = open_failing_at(state.path(), fail_at);
        try {
          if (releasing) {
            (void)store.release_named(data, {object(1), object(2)}, {space(1), {{author(1), 5}}, {}});
          } else {
            (void)store.retain_named(data, {{commit(1, 1, 5), {object(1), object(2)}}});
          }
        } catch (const std::exception&) {
        }
      }
      auto store = open_in(state.path());
      for (uint8_t n = 1; n <= 2; ++n) {
        const bool named = named_claim_stands(store, data, object(n));
        EXPECT_EQ(shadow_of(store, data, object(n)).has_value(), named) << "object " << int{n};
        EXPECT_EQ(store.retained(data, object(n)), named) << "object " << int{n};
      }
      if (fail_at == 0) {
        EXPECT_EQ(named_claim_stands(store, data, object(1)), !releasing);
        EXPECT_TRUE(named_claim_stands(store, data, object(2)));
      }
    }
  }
}

// Test 3: the marker of the ledger a released build reads does not move.
TEST_F(LedgerShadowClaims, TheLedgersMarkerStaysTheReleasedBuilds) {
  {
    auto store = open();
    store.retain(data, object(1), {author(1), 1});
    EXPECT_EQ(read_text(root() / "ledger"), "1\n") << "a new state";
    (void)store.retain_named(data, {{commit(1, 1, 5), {object(2)}}});
    (void)store.release_named(data, {object(2)}, {space(1), {{author(1), 5}}, {}});
    (void)store.retain_named(control, {{put(1, 1, 1), {object(3)}}});
    (void)store.put_again(data, object(1), 1234);
    EXPECT_EQ(read_text(root() / "ledger"), "1\n") << "after claims that name a space";
    ASSERT_TRUE(store.compact_if_needed(1));
    EXPECT_EQ(read_text(root() / "ledger"), "1\n") << "after a checkpoint";
  }
  (void)open();
  EXPECT_EQ(read_text(root() / "ledger"), "1\n") << "after a restart";
}

// Test 3: a released build refuses a journal operation it does not know (0.8.6 retention.cpp, the
// replay), so the journal it reads holds only its three: add, release and prune.
TEST_F(LedgerShadowClaims, TheJournalAReleasedBuildReadsHoldsOnlyItsOperations) {
  {
    auto store = open();
    store.retain(data, object(1), {author(1), 1});
    (void)store.retain_named(data, {{commit(1, 1, 5), {object(1), object(2)}}, {put(1, 2, 1), {object(3)}}});
    (void)store.retain_named(control, {{commit(1, 1, 5), {object(4)}}});
    (void)store.release_named(data, {object(2)}, {space(1), {{author(1), 5}}, {}});
    (void)store.put_again(data, object(1), 1234);
    (void)store.put_again(data, object(3), 1234);
    (void)store.release_observed(data, {object(1)}, {{author(1), 1}});
    (void)store.prune_unclaimed(data, [](const ObjectId&) { return false; }, 16);
  }
  std::multiset<int> operations;
  const auto scan = SealedJournal::read_only(root() / "claims.log", *test::known_answer_key(), retention_format::journal_aad, retention_format::max_read_frame,
                                             [&](std::span<const uint8_t> frame) { operations.insert(frame.empty() ? -1 : int{frame[0]}); });
  EXPECT_FALSE(scan.stopped_at_a_whole_frame);
  EXPECT_GE(operations.count(retention_format::op_add), 3u) << "the plain claim and each class's shadows";
  for (const int operation : operations) {
    EXPECT_TRUE(operation == retention_format::op_add || operation == retention_format::op_release || operation == retention_format::op_prune)
        << "operation " << operation << " stops a released build at its start";
  }
}

// Tests 3 and 4: a released build's record is the adds and the removes and nothing after them, and it
// calls an object claimed by the adds' count alone.
TEST_F(LedgerShadowClaims, TheRecordsAReleasedBuildReadsHoldOnlyClaims) {
  {
    auto store = open();
    store.retain(data, object(1), {author(1), 1});
    (void)store.retain_named(data, {{commit(1, 1, 5), {object(2)}}, {put(1, 2, 1), {object(3)}}});
    (void)store.release_named(data, {object(3)}, {space(1), {}, {{author(2), 1}}});
    for (uint8_t n = 1; n <= 3; ++n) EXPECT_TRUE(store.put_again(data, object(n), 1234)) << "object " << int{n};
    ASSERT_TRUE(store.compact_if_needed(1));
  }
  const auto records = old_records(root(), "ledger-data");
  for (const auto& [id, record] : records) {
    ASSERT_GE(record.size(), 4u);
    const auto state = retention_format::decode_state(record);
    EXPECT_EQ(record.size(), 4u + 24u * (state.adds.size() + state.removed.size())) << "object " << int{id.bytes[0]} << " carries more than its claims";
  }
  ASSERT_TRUE(records.contains(object(2))) << "claimed by name alone, and the ledger a released build reads knows nothing of it";
  EXPECT_TRUE(retention_format::claimed(records.at(object(2))));
  if (records.contains(object(3))) {
    EXPECT_FALSE(retention_format::claimed(records.at(object(3)))) << "its put is closed";
  }

  auto store = open();
  for (uint8_t n = 1; n <= 3; ++n) EXPECT_EQ(store.claims(data, object(n)).put_again_ms, 1234u) << "object " << int{n};
}

// Test 1, the released rule as a unit: a release takes an add only where its clock lists the add's origin
// at or past its sequence, and no clock of authors does.
TEST_F(LedgerShadowClaims, AReleaseByEveryAuthorsClockTakesNoShadow) {
  auto store = open();
  (void)store.retain_named(data, {{commit(1, 1, 5), {object(1)}}, {put(1, 2, 3), {object(2)}}});
  store.retain(data, object(3), {author(1), 5});
  const auto shadow = shadow_of(store, data, object(1));
  ASSERT_TRUE(shadow);
  const RetentionClock all{{author(1), every}, {author(2), every}, {author(3), every}};

  EXPECT_EQ(store.release_observed(data, {object(1), object(2), object(3)}, all), 1u);
  const contract::IdLookup none([](const ObjectId&) { return false; });
  for (int pass = 0; pass < 4; ++pass) EXPECT_EQ(store.release_unreferenced(data, none, all, 16), 0u) << "pass " << pass;
  EXPECT_EQ(shadow_of(store, data, object(1)), shadow);
  EXPECT_TRUE(shadow_of(store, data, object(2)));
  EXPECT_TRUE(store.claims(data, object(3)).adds.empty()) << "a claim with no space goes by the clock";
  EXPECT_TRUE(store.retained(data, object(1)));
  EXPECT_TRUE(store.retained(data, object(2)));
  EXPECT_FALSE(store.retained(data, object(3)));
}

// Test 17: nothing treats the shadow as an author, a clock that lists its origin included.
TEST_F(LedgerShadowClaims, AClockThatNamesTheShadowsOriginTakesNoShadow) {
  auto store = open();
  (void)store.retain_named(data, {{commit(1, 1, 5), {object(1)}}});
  const auto shadow = shadow_of(store, data, object(1));
  ASSERT_TRUE(shadow);
  const RetentionClock naming{{author(1), every}, {shadow->origin, every}};

  EXPECT_EQ(store.release_observed(data, {object(1)}, naming), 0u);
  const contract::IdLookup none([](const ObjectId&) { return false; });
  EXPECT_EQ(store.release_unreferenced(data, none, naming, 16), 0u);
  EXPECT_EQ(shadow_of(store, data, object(1)), shadow);
  EXPECT_TRUE(named_claim_stands(store, data, object(1)));
  EXPECT_TRUE(store.retained(data, object(1)));
}

// Test 16: no host and no peer claims under the shadow's origin.
TEST_F(LedgerShadowClaims, AClaimGivenUnderTheShadowsOriginIsRefused) {
  auto store = open();
  (void)store.retain_named(data, {{commit(1, 1, 5), {object(1)}}});
  const auto shadow = shadow_of(store, data, object(1));
  ASSERT_TRUE(shadow);
  const auto origin = shadow->origin;

  EXPECT_THROW(store.retain(data, object(2), {origin, 1}), std::invalid_argument);
  EXPECT_THROW(store.retain(data, object(2), {origin, every}), std::invalid_argument);
  EXPECT_THROW(store.retain_batch(data, {object(2), object(3)}, {origin, 7}), std::invalid_argument);
  EXPECT_THROW(store.retain_dots(data, {{RetentionDot{author(1), 1}, {object(2)}}, {RetentionDot{origin, 7}, {object(3)}}}), std::invalid_argument);
  EXPECT_THROW((void)store.retain_named(data, {{NamedClaim{space(1), ClaimKind::commit, origin, 1}, {object(2)}}}), std::invalid_argument);
  EXPECT_THROW((void)store.retain_named(data, {{NamedClaim{space(1), ClaimKind::put, origin, 1}, {object(3)}}}), std::invalid_argument);
  for (uint8_t n = 2; n <= 3; ++n) {
    EXPECT_FALSE(store.retained(data, object(n))) << "object " << int{n};
    EXPECT_TRUE(store.claims(data, object(n)).adds.empty()) << "object " << int{n};
  }
  EXPECT_EQ(shadow_of(store, data, object(1)), shadow);
}

// Test 17: the walk that forgets records, a checkpoint and a restart leave the shadow as it was.
TEST_F(LedgerShadowClaims, TheShadowOutlivesThePruneACheckpointAndARestart) {
  std::optional<RetentionDot> shadow;
  {
    auto store = open();
    (void)store.retain_named(data, {{commit(1, 1, 5), {object(1)}}, {put(1, 1, 1), {object(2)}}});
    (void)store.release_named(data, {object(2)}, {space(1), {}, {{author(1), 1}}});
    shadow = shadow_of(store, data, object(1));
    ASSERT_TRUE(shadow);
    size_t pruned = 0;
    for (int pass = 0; pass < 8; ++pass) pruned += store.prune_unclaimed(data, [](const ObjectId&) { return false; }, 16);
    EXPECT_EQ(pruned, 1u) << "only the object whose put closed is forgotten";
    EXPECT_EQ(shadow_of(store, data, object(1)), shadow);
    ASSERT_TRUE(store.compact_if_needed(1));
    EXPECT_EQ(shadow_of(store, data, object(1)), shadow);
  }
  auto store = open();
  EXPECT_EQ(shadow_of(store, data, object(1)), shadow);
  EXPECT_TRUE(named_claim_stands(store, data, object(1)));
  EXPECT_TRUE(store.claims(data, object(2)).adds.empty());
}

// Test 6: one author, one object, one sequence, two spaces: the first space's end leaves the second's claim
// where every build sees it.
TEST_F(LedgerShadowClaims, TwoSpacesOfOneAuthorEachKeepTheShadow) {
  auto store = open();
  (void)store.retain_named(data, {{commit(1, 1, 5), {object(1)}}, {commit(2, 1, 5), {object(1)}}});
  const auto shadow = shadow_of(store, data, object(1));
  ASSERT_TRUE(shadow);

  (void)store.release_named(data, {object(1)}, {space(1), {{author(1), every}}, {}});
  (void)store.release_observed(data, {object(1)}, {{author(1), every}});
  EXPECT_EQ(shadow_of(store, data, object(1)), shadow);
  EXPECT_TRUE(store.retained(data, object(1)));
  (void)store.release_named(data, {object(1)}, {space(2), {{author(1), 5}}, {}});
  EXPECT_TRUE(store.claims(data, object(1)).adds.empty());
  EXPECT_FALSE(store.retained(data, object(1)));
}

// Test 6: two open puts of one author on one object, and one of them closed.
TEST_F(LedgerShadowClaims, TwoOpenPutsAndOneClosedKeepTheShadow) {
  auto store = open();
  (void)store.retain_named(data, {{put(1, 1, 3), {object(1)}}});
  (void)store.retain_named(data, {{put(1, 1, 4), {object(1)}}});
  const auto shadow = shadow_of(store, data, object(1));
  ASSERT_TRUE(shadow);

  (void)store.release_named(data, {object(1)}, {space(1), {}, {{author(1), 3}}});
  EXPECT_EQ(shadow_of(store, data, object(1)), shadow) << "the later put is open";
  EXPECT_TRUE(store.retained(data, object(1)));
  (void)store.release_named(data, {object(1)}, {space(1), {}, {{author(1), 4}}});
  EXPECT_TRUE(store.claims(data, object(1)).adds.empty());
  EXPECT_FALSE(store.retained(data, object(1)));
}

// A shadow whose named claims cannot be read would never be released: refused by name, never read as
// "no named claim". The marker is the released builds' all the while.
TEST_F(LedgerShadowClaims, AStateWithShadowsAndNoNamedLedgerIsRefused) {
  {
    auto store = open();
    (void)store.retain_named(data, {{put(1, 1, 1), {object(1)}}});
    ASSERT_TRUE(store.compact_if_needed(1));
  }
  ASSERT_EQ(read_text(root() / "ledger"), "1\n");
  std::filesystem::remove_all(root() / "ledger-data-named");
  EXPECT_THROW((void)open(), std::runtime_error);
}

// Test 20: the shadow needs room in a record the released builds bound. A named claim whose shadow has none
// is refused before the journal is written, with every claim made beside it: taken without its shadow, a
// released build would free the object.
TEST_F(LedgerShadowClaims, ANamedClaimWhoseShadowHasNoRoomIsRefusedBeforeItIsJournalled) {
  constexpr size_t fits = (ObjectTrie::value_max - 4) / 24;
  RetentionClock full;
  std::map<RetentionDot, std::vector<ObjectId>> by_dot;
  for (uint16_t n = 1; n <= fits; ++n) {
    full[author(n)] = 2;
    by_dot[{author(n), 2}] = {object(1)};
  }
  {
    auto store = open();
    store.retain_dots(data, by_dot);
    ASSERT_EQ(store.claims(data, object(1)).adds, full);
    EXPECT_THROW((void)store.retain_named(data, {{put(1, 1, 1), {object(1), object(2)}}}), std::runtime_error);
    EXPECT_TRUE(store.named_claims(data, object(1)).empty()) << "claimed by name with no shadow";
    EXPECT_FALSE(store.retained(data, object(2))) << "one call's claims are made together or not at all";
  }
  {
    auto store = open();
    EXPECT_EQ(store.claims(data, object(1)).adds, full);
    EXPECT_TRUE(store.named_claims(data, object(1)).empty()) << "it was journalled";
    (void)store.compact_if_needed(1);
  }
  auto store = open();
  EXPECT_EQ(store.release_observed(data, {object(1)}, full), 1u) << "a full record is still released";
  EXPECT_FALSE(store.retained(data, object(1)));
}

// Section 2: what a released build wrote opens with no act and is not rewritten, and its claims keep the
// released rule.
TEST_F(LedgerShadowClaims, AReleasedBuildsLedgerOpensAsItIsAndNothingInItIsRewritten) {
  {
    auto store = open();
    store.retain(data, object(1), {author(1), 1});
    store.retain(data, object(2), {author(2), 4});
    store.retain(control, object(3), {author(1), 2});
    (void)store.release_observed(data, {object(2)}, {{author(2), 9}});
    ASSERT_TRUE(store.compact_if_needed(1));
  }
  // As a released build leaves it: its marker, and no ledger of named claims.
  std::filesystem::remove_all(root() / "ledger-data-named");
  std::filesystem::remove_all(root() / "ledger-control-named");
  std::ofstream(root() / "ledger", std::ios::binary | std::ios::trunc) << "1\n";
  const auto data_before = old_records(root(), "ledger-data");
  const auto control_before = old_records(root(), "ledger-control");
  ASSERT_EQ(data_before.size(), 2u);
  ASSERT_EQ(control_before.size(), 1u);

  {
    auto store = open();
    EXPECT_TRUE(store.retained(data, object(1)));
    EXPECT_FALSE(store.retained(data, object(2)));
    EXPECT_TRUE(store.retained(control, object(3)));
    EXPECT_TRUE(store.named_claims(data, object(1)).empty()) << "a claim was converted";
    EXPECT_EQ(store.claims(data, object(1)).adds, (RetentionClock{{author(1), 1}}));
    (void)store.compact_if_needed(1);
  }
  EXPECT_EQ(read_text(root() / "ledger"), "1\n") << "the marker moved, and a released build refuses it";
  EXPECT_EQ(old_records(root(), "ledger-data"), data_before);
  EXPECT_EQ(old_records(root(), "ledger-control"), control_before);

  auto store = open();
  EXPECT_EQ(store.release_observed(data, {object(1)}, {{author(1), 1}}), 1u) << "the released rule";
  EXPECT_FALSE(store.retained(data, object(1)));
}

}  // namespace
}  // namespace dagda::ledger
