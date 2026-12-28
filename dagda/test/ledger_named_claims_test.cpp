//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The claims that name their space (the collection rule, stage 2: "The
// ledger's form"): each space's claims end by that space's head alone, a
// commit's by its clock and a put's by its closed puts, and nothing bounds
// how many spaces or authors claim one object.

#include <gtest/gtest.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <stdexcept>
#include <vector>

#include "dagda/ledger/retention.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/root.h"
#include "dannan/storage/faulting_file_system.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::ledger {
namespace {

using contract::ClaimKind;
using contract::NamedClaim;
using contract::NamedClaimState;
using contract::SpaceId;
using contract::SpaceMark;

constexpr auto data = RetentionClass::data;
constexpr auto control = RetentionClass::control;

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

using Ids = std::vector<ObjectId>;

class LedgerNamedClaims : public ::testing::Test {
 protected:
  RetentionStore open() { return RetentionStore(_dir.path(), test::known_answer_key(), test::quiet_logger(), _ports.files()); }
  // A store whose log fails to sync while `_failing`.
  RetentionStore open_failing() {
    constexpr size_t cache_bytes = 8ULL * 1024 * 1024;
    return RetentionStore(_dir.path(), test::known_answer_key(), test::quiet_logger(), _device, cache_bytes, read_journal_file, [this](int fd) {
      if (!_failing) return sync_journal_file(fd);
      errno = EIO;
      return -1;
    });
  }
  // Nothing under the ledger is made, replaced or removed until recover(): with `_failing`, the whole device is down.
  void fail_files() { _device.arm({root(), dannan::storage::writing}); }
  void recover() {
    _device.clear_all();
    _failing = false;
  }
  bool _failing = false;
  std::filesystem::path root() const { return _dir.path() / "retention"; }

 private:
  dannan::test::TempDir _dir;
  test::TestPorts _ports;
  dannan::storage::FaultingFileSystem _device{_ports.files()};
};

TEST_F(LedgerNamedClaims, AReleaseForOneSpaceLeavesAnothersClaim) {
  auto store = open();
  EXPECT_TRUE(store.retain_named(data, {{commit(1, 1, 5), {object(1)}}, {commit(2, 1, 5), {object(1)}}}).empty());
  store.retain(data, object(1), {author(1), 5});

  EXPECT_EQ(store.release_named(data, {object(1)}, {space(1), {{author(1), 9}}, {}}), 1u);
  EXPECT_EQ(store.named_claims(data, object(1)),
            (std::vector<NamedClaimState>{{space(1), ClaimKind::commit, author(1), 0, 9}, {space(2), ClaimKind::commit, author(1), 5, 0}}));
  EXPECT_EQ(store.claims(data, object(1)).adds, (RetentionClock{{author(1), 5}})) << "the claim with no space went too";
  EXPECT_TRUE(store.retained(data, object(1)));

  EXPECT_EQ(store.release_observed(data, {object(1)}, {{author(1), 9}}), 1u);
  EXPECT_TRUE(store.retained(data, object(1))) << "the second space still names it";
  EXPECT_EQ(store.release_named(data, {object(1)}, {space(2), {{author(1), 5}}, {}}), 1u);
  EXPECT_FALSE(store.retained(data, object(1)));
}

TEST_F(LedgerNamedClaims, AnObjectIsReleasedOnceNoClaimOfEitherKindStands) {
  auto store = open();
  EXPECT_FALSE(store.released(data, object(1))) << "never claimed here";
  store.retain(data, object(1), {author(1), 5});
  (void)store.retain_named(data, {{commit(1, 1, 5), {object(1)}}, {put(1, 2, 3), {object(1), object(2)}}});
  EXPECT_FALSE(store.released(data, object(1)));

  EXPECT_EQ(store.release_observed(data, {object(1)}, {{author(1), 5}}), 1u);
  EXPECT_FALSE(store.released(data, object(1))) << "the claims that name a space stand";
  EXPECT_EQ(store.release_named(data, {object(1)}, {space(1), {{author(1), 5}}, {}}), 1u);
  EXPECT_FALSE(store.released(data, object(1))) << "the put is open";
  EXPECT_EQ(store.release_named(data, {object(1), object(2)}, {space(1), {}, {{author(2), 3}}}), 2u);
  EXPECT_TRUE(store.released(data, object(1)));
  EXPECT_TRUE(store.released(data, object(2))) << "claimed by name alone";
  EXPECT_FALSE(store.released(control, object(1))) << "the other class";

  (void)store.retain_named(data, {{commit(2, 1, 1), {object(2)}}});
  EXPECT_FALSE(store.released(data, object(2))) << "claimed again";
}

TEST_F(LedgerNamedClaims, ACommitsClockEndsNoPutAndAClosedPutEndsNoCommit) {
  auto store = open();
  (void)store.retain_named(data, {{commit(1, 1, 3), {object(1)}}, {put(1, 1, 3), {object(1)}}});

  EXPECT_EQ(store.release_named(data, {object(1)}, {space(1), {{author(1), 100}}, {}}), 1u);
  EXPECT_TRUE(store.retained(data, object(1))) << "the put is still open";
  EXPECT_EQ(store.release_named(data, {object(1)}, {space(1), {}, {{author(1), 2}}}), 0u);
  EXPECT_TRUE(store.retained(data, object(1))) << "only an earlier put is closed";
  EXPECT_EQ(store.release_named(data, {object(1)}, {space(1), {}, {{author(1), 3}}}), 1u);
  EXPECT_FALSE(store.retained(data, object(1)));

  (void)store.retain_named(data, {{commit(1, 1, 200), {object(1)}}});
  (void)store.release_named(data, {object(1)}, {space(1), {}, {{author(1), 900}}});
  EXPECT_TRUE(store.retained(data, object(1))) << "closed puts say nothing of a commit";
}

TEST_F(LedgerNamedClaims, AnAuthorTheMarkDoesNotNameKeepsItsClaim) {
  auto store = open();
  (void)store.retain_named(data, {{put(1, 1, 1), {object(1)}}, {put(1, 2, 1), {object(1)}}});
  EXPECT_EQ(store.release_named(data, {object(1)}, {space(1), {}, {{author(1), 9}}}), 1u);
  EXPECT_TRUE(store.retained(data, object(1)));
}

TEST_F(LedgerNamedClaims, ALateClaimOfAReleasedNumberIsRefusedAndNamed) {
  auto store = open();
  (void)store.retain_named(data, {{put(1, 1, 4), {object(1)}}});
  (void)store.release_named(data, {object(1)}, {space(1), {}, {{author(1), 6}}});

  EXPECT_EQ(store.retain_named(data, {{put(1, 1, 6), {object(2), object(1)}}}), Ids{object(1)});
  EXPECT_FALSE(store.retained(data, object(1)));
  EXPECT_TRUE(store.retained(data, object(2)));
  EXPECT_TRUE(store.retain_named(data, {{put(1, 1, 7), {object(1)}}}).empty());
  EXPECT_TRUE(store.retained(data, object(1)));
  // Held already is not refused.
  EXPECT_TRUE(store.retain_named(data, {{put(1, 1, 7), {object(1)}}}).empty());
}

// Forks of one repository name the same objects, each from its own space.
TEST_F(LedgerNamedClaims, NeitherTheSpacesNorTheAuthorsOfAnObjectAreBounded) {
  constexpr uint16_t many = 1500;
  std::map<NamedClaim, Ids> claims;
  for (uint16_t n = 1; n <= many; ++n) {
    claims[commit(n, 1, 1)] = {object(1)};
    claims[put(1, n, 1)] = {object(1)};
  }
  {
    auto store = open();
    ASSERT_NO_THROW((void)store.retain_named(data, claims));
    EXPECT_EQ(store.named_claims(data, object(1)).size(), claims.size());
  }
  auto store = open();
  EXPECT_EQ(store.named_claims(data, object(1)).size(), claims.size());
  RetentionClock closed;
  for (uint16_t n = 1; n <= many; ++n) closed[author(n)] = 1;
  EXPECT_EQ(store.release_named(data, {object(1)}, {space(1), {{author(1), 1}}, closed}), 1u);
  for (uint16_t n = 2; n < many; ++n) (void)store.release_named(data, {object(1)}, {space(n), {{author(1), 1}}, {}});
  EXPECT_TRUE(store.retained(data, object(1))) << "one space is left";
  (void)store.release_named(data, {object(1)}, {space(many), {{author(1), 1}}, {}});
  EXPECT_FALSE(store.retained(data, object(1)));
}

// A head's clock and the closed puts name every author the space ever had: a release under them is replayed
// at the next start, and the ledger opens from its journal and from its checkpoint.
TEST_F(LedgerNamedClaims, AReleaseUnderALongMarkTakesTheClaimsAndReopens) {
  RetentionClock commits{{author(1), 1}};
  RetentionClock closed{{author(2), 3}};
  for (uint16_t n = 3; n <= 5000; ++n) commits[author(n)] = closed[author(n)] = 9;
  const auto check = [&](const RetentionStore& store) {
    EXPECT_FALSE(store.retained(data, object(1)));
    EXPECT_FALSE(store.retained(data, object(2)));
    EXPECT_TRUE(store.retained(data, object(3))) << "a put past the mark is open";
  };
  {
    auto store = open();
    (void)store.retain_named(data, {{commit(1, 1, 1), {object(1)}}, {put(1, 2, 3), {object(2)}}, {put(1, 2, 4), {object(3)}}});
    EXPECT_EQ(store.release_named(data, {object(1), object(2), object(3)}, {space(1), commits, closed}), 2u);
    check(store);
  }
  {
    auto store = open();
    check(store);
    EXPECT_TRUE(store.compact_if_needed(1));
  }
  check(open());
}

TEST_F(LedgerNamedClaims, AClaimAndAReleaseOutliveARestartAndACheckpoint) {
  const auto check = [&](RetentionStore& store) {
    EXPECT_TRUE(store.retained(data, object(1)));
    EXPECT_FALSE(store.retained(data, object(2)));
    EXPECT_TRUE(store.retained(control, object(3)));
    EXPECT_FALSE(store.retained(data, object(3))) << "a claim is of one class";
    EXPECT_EQ(store.named_claims(data, object(2)), (std::vector<NamedClaimState>{{space(1), ClaimKind::put, author(1), 0, 8}}));
  };
  {
    auto store = open();
    (void)store.retain_named(data, {{put(1, 1, 2), {object(1), object(2)}}});
    (void)store.retain_named(control, {{commit(1, 1, 2), {object(3)}}});
    (void)store.release_named(data, {object(2)}, {space(1), {}, {{author(1), 8}}});
    check(store);
  }
  {
    auto store = open();
    check(store);
    EXPECT_TRUE(store.compact_if_needed(1));
    check(store);
  }
  auto store = open();
  check(store);
  EXPECT_EQ(store.retain_named(data, {{put(1, 1, 8), {object(2)}}}), Ids{object(2)});
}

TEST_F(LedgerNamedClaims, EveryWalkMeetsBothKindsOfClaimOnceAndInOrder) {
  auto store = open();
  store.retain(data, object(2), {author(1), 1});
  store.retain(data, object(4), {author(1), 1});
  (void)store.retain_named(
      data, {{commit(1, 1, 1), {object(1), object(2)}}, {commit(2, 1, 1), {object(1), object(3)}}, {put(1, 1, 1), {object(1), object(5), object(6)}}});
  (void)store.release_named(data, {object(5)}, {space(1), {}, {{author(1), 1}}});

  const Ids all{object(1), object(2), object(3), object(4), object(6)};
  EXPECT_EQ(store.retained_ids(data), all);
  EXPECT_EQ(store.claim_objects(data), all.size());
  Ids walked;
  std::optional<ObjectId> cursor;
  for (bool complete = false; walked.size() <= all.size();) {
    const auto next = store.next_retained(data, cursor, complete);
    if (!next) {
      EXPECT_TRUE(complete);
      break;
    }
    walked.push_back(*next);
  }
  EXPECT_EQ(walked, all);
  EXPECT_FALSE(cursor);
}

// Two ids alike in what orders them, whatever their claims' order: neither hides the other.
TEST_F(LedgerNamedClaims, ObjectsWhoseIdsBeginAlikeAreToldApart) {
  auto store = open();
  Ids alike;
  for (uint8_t n = 0; n < 6; ++n) {
    auto id = object(7);
    id.bytes.back() = n;
    alike.push_back(id);
    (void)store.retain_named(data, {{commit(static_cast<uint16_t>(n + 1), 1, 1), {id}}, {commit(9, 1, 1), {id}}});
  }
  EXPECT_EQ(store.retained_ids(data), alike);
  (void)store.release_named(data, {alike[2]}, {space(9), {{author(1), 1}}, {}});
  EXPECT_TRUE(store.retained(data, alike[2]));
  (void)store.release_named(data, {alike[2]}, {space(3), {{author(1), 1}}, {}});
  EXPECT_FALSE(store.retained(data, alike[2]));
  EXPECT_EQ(store.named_claims(data, alike[3]).size(), 2u);
  alike.erase(alike.begin() + 2);
  EXPECT_EQ(store.retained_ids(data), alike);
}

TEST_F(LedgerNamedClaims, WhatIsReleasedIsForgottenOnceTheObjectIsGone) {
  auto store = open();
  (void)store.retain_named(data, {{put(1, 1, 1), {object(1), object(2), object(3)}}, {put(2, 1, 1), {object(3)}}});
  (void)store.release_named(data, {object(1), object(2), object(3)}, {space(1), {}, {{author(1), 1}}});

  const auto exists = [](const ObjectId& id) { return id == object(2); };
  size_t pruned = 0;
  for (int pass = 0; pass < 8; ++pass) pruned += store.prune_unclaimed(data, exists, 16);
  EXPECT_EQ(pruned, 1u);
  EXPECT_TRUE(store.named_claims(data, object(1)).empty());
  EXPECT_EQ(store.named_claims(data, object(2)).size(), 1u) << "the object is here";
  EXPECT_EQ(store.named_claims(data, object(3)).size(), 2u) << "another space still claims it";
}

TEST_F(LedgerNamedClaims, AnObjectOnlyNamedClaimsKnowIsPutAgain) {
  {
    auto store = open();
    (void)store.retain_named(data, {{put(1, 1, 1), {object(1)}}});
    EXPECT_TRUE(store.put_again(data, object(1), 1234));
    EXPECT_FALSE(store.put_again(data, object(2), 1234)) << "nothing is known of it";
  }
  auto store = open();
  EXPECT_EQ(store.claims(data, object(1)).put_again_ms, 1234u);
  EXPECT_TRUE(store.retained(data, object(1)));
}

TEST_F(LedgerNamedClaims, AClaimThatNamesTooLittleIsRefusedWhole) {
  auto store = open();
  for (const auto& bad : {NamedClaim{{}, ClaimKind::put, author(1), 1}, NamedClaim{space(1), ClaimKind::put, {}, 1}, put(1, 1, 0)}) {
    EXPECT_THROW((void)store.retain_named(data, {{bad, {object(2)}}, {put(0x7fff, 1, 1), {object(1)}}}), std::invalid_argument);
    EXPECT_FALSE(store.retained(data, object(1)));
  }
  EXPECT_THROW((void)store.release_named(data, {object(1)}, SpaceMark{}), std::invalid_argument);
}

// Claims read as none would let a sweep delete what they keep.
TEST_F(LedgerNamedClaims, AStoreWhoseNamedClaimsAreMissingIsRefused) {
  {
    auto store = open();
    (void)store.retain_named(data, {{put(1, 1, 1), {object(1)}}});
    ASSERT_TRUE(store.compact_if_needed(1));
  }
  std::filesystem::remove_all(root() / "ledger-data-named");
  EXPECT_THROW((void)open(), std::runtime_error);
}

// Written before claims named a space: they are claims with none.
TEST_F(LedgerNamedClaims, AnOlderLedgerIsReadAsClaimsWithNoSpace) {
  {
    auto store = open();
    store.retain(data, object(1), {author(1), 1});
    (void)store.compact_if_needed(1);
  }
  std::filesystem::remove_all(root() / "ledger-data-named");
  std::filesystem::remove_all(root() / "ledger-control-named");
  std::ofstream(root() / "ledger", std::ios::binary | std::ios::trunc) << "1\n";
  auto store = open();
  EXPECT_TRUE(store.retained(data, object(1)));
  EXPECT_TRUE(store.named_claims(data, object(1)).empty());
  (void)store.retain_named(data, {{put(1, 1, 1), {object(2)}}});
  EXPECT_TRUE(store.retained(data, object(2)));
}

// A stop between the tries' save and the journal's end replays the whole journal over them.
TEST_F(LedgerNamedClaims, ReplayOverASavedTrieLosesNoClaim) {
  const auto journal = root() / "claims.log";
  const auto kept = root() / "claims.kept";
  {
    auto store = open();
    (void)store.retain_named(data, {{put(1, 1, 5), {object(1), object(2)}}});
    (void)store.release_named(data, {object(1), object(2)}, {space(1), {}, {{author(1), 9}}});
    EXPECT_EQ(store.prune_unclaimed(data, [](const ObjectId& id) { return id == object(2); }, 16), 1u);
    // Taken because the release of 9 is forgotten with the object.
    EXPECT_TRUE(store.retain_named(data, {{put(1, 1, 7), {object(1)}}, {commit(2, 1, 1), {object(2)}}}).empty());
    std::filesystem::copy_file(journal, kept);
    ASSERT_TRUE(store.compact_if_needed(1));
  }
  std::filesystem::copy_file(kept, journal, std::filesystem::copy_options::overwrite_existing);
  auto store = open();
  EXPECT_EQ(store.named_claims(data, object(1)), (std::vector<NamedClaimState>{{space(1), ClaimKind::put, author(1), 7, 0}}));
  EXPECT_EQ(store.named_claims(data, object(2)),
            (std::vector<NamedClaimState>{{space(1), ClaimKind::put, author(1), 0, 9}, {space(2), ClaimKind::commit, author(1), 1, 0}}));
}

// A deferred put's claim stands at once and is durable when its barrier has synced it.
TEST_F(LedgerNamedClaims, ADeferredClaimIsDurableOnceSynced) {
  auto store = open();
  EXPECT_TRUE(store.claims_synced());
  EXPECT_TRUE(store.retain_named_deferred(data, {{put(1, 1, 1), {object(1)}}}).empty());
  EXPECT_TRUE(store.retained(data, object(1)));
  EXPECT_FALSE(store.claims_synced());
  store.sync_claims();
  EXPECT_TRUE(store.claims_synced());
}

// A put at once answers for a claim a deferred one left in memory.
TEST_F(LedgerNamedClaims, AClaimHeldOnlyInMemoryIsMadeDurableByAPutAtOnce) {
  auto store = open();
  (void)store.retain_named_deferred(data, {{put(1, 1, 1), {object(1)}}});
  EXPECT_TRUE(store.retain_named(data, {{put(1, 1, 1), {object(1)}}}).empty());
  EXPECT_TRUE(store.claims_synced());
}

// The failed sync drops the claim's frame from the log, and a later sync would succeed without it. The tries are what
// saves it then, so while they cannot be written either the claim is still owed.
TEST_F(LedgerNamedClaims, AClaimWhoseSyncFailedIsNeverCalledDurableUntilItIs) {
  {
    auto store = open_failing();
    (void)store.retain_named_deferred(data, {{put(1, 1, 1), {object(1)}}});
    _failing = true;
    fail_files();
    EXPECT_THROW(store.sync_claims(), std::runtime_error);
    EXPECT_FALSE(store.claims_synced());
    EXPECT_THROW(store.sync_claims(), std::runtime_error) << "called durable with its frame gone and nothing saved";
    EXPECT_FALSE(store.claims_synced());
    recover();
    store.sync_claims();
    EXPECT_TRUE(store.claims_synced());
  }
  EXPECT_TRUE(open().retained(data, object(1)));
}

// A checkpoint saves what memory holds, so a claim still owed its sync is owed none after it.
TEST_F(LedgerNamedClaims, ACheckpointThatFallsDueSettlesAnUnsyncedClaim) {
  // As many changed objects as make a checkpoint due (checkpoint_changed, retention.cpp).
  Ids many;
  for (uint32_t n = 0; n < 8192; ++n) {
    ObjectId id{};
    id.bytes[0] = 0xff;
    id.bytes[1] = static_cast<uint8_t>(n >> 8);
    id.bytes[2] = static_cast<uint8_t>(n & 0xff);
    many.push_back(id);
  }
  {
    auto store = open();
    (void)store.retain_named_deferred(data, {{put(1, 1, 1), {object(1)}}});
    ASSERT_FALSE(store.claims_synced()) << "owed nothing, so nothing is tested";
    (void)store.retain_named_deferred(data, {{put(1, 1, 2), many}});
    EXPECT_TRUE(store.claims_synced());
  }
  auto store = open();
  EXPECT_TRUE(store.claims_synced());
  EXPECT_TRUE(store.retained(data, object(1)));
}

// Another claim's failed write takes the unsynced one with it, and a deferred claim after it hides nothing.
TEST_F(LedgerNamedClaims, AClaimDroppedByAnothersFailedWriteIsStillOwed) {
  {
    auto store = open_failing();
    (void)store.retain_named_deferred(data, {{put(1, 1, 1), {object(1)}}});
    _failing = true;
    EXPECT_THROW(store.retain(data, object(2), {author(1), 1}), std::runtime_error);
    _failing = false;
    EXPECT_FALSE(store.claims_synced());
    (void)store.retain_named_deferred(data, {{put(1, 1, 1), {object(3)}}});
    store.sync_claims();
    EXPECT_TRUE(store.claims_synced());
  }
  auto store = open();
  EXPECT_TRUE(store.retained(data, object(1)));
  EXPECT_TRUE(store.retained(data, object(3)));
}

}  // namespace
}  // namespace dagda::ledger
