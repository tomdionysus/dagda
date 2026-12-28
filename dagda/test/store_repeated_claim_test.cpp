//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include "dagda/ledger/delete_records.h"
#include "dagda/store/repeated_claim.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/root.h"
#include "dannan/test/fixtures/temp_dir.h"

// What a member does with a claim made again, by the deletes it recorded, its heads and its last listing alone (the late claimer,
// TODO/ACTIVE.md): made while it may be needed, not made once its commit is past and nothing names the
// object, and never called over on what this node could not read.
namespace dagda::store {
namespace {

using contract::Coverage;
using contract::NodeId;
using contract::ReleaseHorizon;
using contract::RetentionClass;
using contract::RetentionDot;
using contract::SpaceCoverage;
using contract::SpaceHeads;
using contract::SpaceId;

template <typename Id>
Id numbered(uint8_t number) {
  Id out{};
  out.bytes[0] = number;
  return out;
}

const auto space = numbered<SpaceId>(1);
const auto other = numbered<SpaceId>(2);
const auto author = numbered<NodeId>(3);
const auto object = numbered<contract::ObjectId>(4);
const RetentionDot fifth{author, 5};

// The published horizons alone.
class Published final : public contract::ObjectLedger {
 public:
  dannan::sched::Page<contract::ObjectId, contract::ObjectId> claimed(RetentionClass, dannan::sched::Cursor<contract::ObjectId>,
                                                                      dannan::sched::Budget&) const override {
    return {};
  }
  bool held(RetentionClass, const contract::ObjectId&) const override { return false; }
  contract::HeldView held_view(RetentionClass) const override { return {}; }
  InventoryHandle inventory() const override { return stated; }
  ReleaseHandle release() const override { return listing; }
  void publish(InventoryHandle handle) override { stated = std::move(handle); }
  bool publish(contract::ReleaseBuild build) override {
    listing = std::move(build.horizon);
    return true;
  }
  bool retained(RetentionClass, const contract::ObjectId&) const override { return false; }
  size_t release_unreferenced(RetentionClass, const ReleaseHorizon&, size_t) override { return 0; }
  size_t prune_unclaimed(RetentionClass, size_t) override { return 0; }
  bool compact_if_needed(size_t) override { return false; }

  // A listing of `spaces` that names `named` as DATA.
  void list(Coverage spaces, std::vector<contract::ObjectId> named = {}) {
    listing = std::make_shared<const ReleaseHorizon>(contract::Hash256{}, contract::RetentionClock{}, contract::ReferencedSets(std::move(named), {}),
                                                     std::move(spaces));
  }

  InventoryHandle stated;
  ReleaseHandle listing;
};

ReadSpaceHeads at(uint64_t sequence, bool listed = true) {
  return [=](const SpaceId&) { return std::optional<SpaceHeads>(SpaceHeads{{{author, sequence}}, listed}); };
}

struct StoreRepeatedClaim : ::testing::Test {
  ClaimJudgement judged(const ReadSpaceHeads& heads, const std::optional<SpaceId>& named = space, RetentionClass object_class = RetentionClass::data) {
    return RepeatedClaimCheck(&ledger, nullptr, ledger.release(), heads, named, fifth).judge(object_class, object);
  }
  Published ledger;
};

TEST_F(StoreRepeatedClaim, IsOverOnceHeadsAndListingAreAtItsCommitAndNothingNamesTheObject) {
  ledger.list({{space, SpaceCoverage{{{author, 5}}, {}, true}}});
  EXPECT_EQ(judged(at(5)), ClaimJudgement::over);
}

TEST_F(StoreRepeatedClaim, IsMadeWhileTheListingOrTheInventoryNamesTheObject) {
  const Coverage spaces{{space, SpaceCoverage{{{author, 9}}, {}, true}}};
  ledger.list(spaces, {object});
  EXPECT_EQ(judged(at(9)), ClaimJudgement::write);
  EXPECT_EQ(judged(at(9), space, RetentionClass::control), ClaimJudgement::over) << "named as DATA, claimed as CONTROL";
  ledger.list(spaces);
  ledger.stated =
      std::make_shared<const contract::InventoryHorizon>(1, true, std::vector{object}, std::vector<contract::ObjectId>{}, std::vector<contract::Garbage>{});
  EXPECT_EQ(judged(at(9)), ClaimJudgement::write);
}

TEST_F(StoreRepeatedClaim, IsMadeWhileItsCommitHasNotComeHere) {
  ledger.list({{space, SpaceCoverage{{{author, 4}}, {}, true}}});
  EXPECT_EQ(judged(at(4)), ClaimJudgement::write);
  // The listing read heads that have been set aside since: what was named by them counts no more.
  ledger.list({{space, SpaceCoverage{{{author, 5}}, {}, true}}});
  EXPECT_EQ(judged(at(4)), ClaimJudgement::write);
  ledger.listing = nullptr;
  EXPECT_EQ(judged(at(4)), ClaimJudgement::write);
}

TEST_F(StoreRepeatedClaim, IsMadeOnlyOnACopyHeldWhileItsSpaceIsNotListed) {
  EXPECT_EQ(judged(at(5)), ClaimJudgement::held) << "none published yet";
  ledger.list({{other, SpaceCoverage{{{author, 5}}, {}, true}}});
  EXPECT_EQ(judged(at(5)), ClaimJudgement::held) << "another space's listing says nothing of this one";
}

TEST_F(StoreRepeatedClaim, IsMadeWhileTheLastListingIsBehindTheHeads) {
  ledger.list({{space, SpaceCoverage{{{author, 4}}, {}, true}}});
  EXPECT_EQ(judged(at(5)), ClaimJudgement::write) << "no listing here has ended it";
}

TEST_F(StoreRepeatedClaim, IsUncheckedWhenItsCommitCameAfterTheHeadsWereRead) {
  ledger.list({{space, SpaceCoverage{{{author, 4}}, {}, true}}});
  const RepeatedClaimCheck check(&ledger, nullptr, ledger.release(), at(4), space, fifth);
  ledger.list({{space, SpaceCoverage{{{author, 5}}, {}, true}}});
  EXPECT_EQ(check.judge(RetentionClass::data, object), ClaimJudgement::unchecked);
}

TEST_F(StoreRepeatedClaim, IsUncheckedWhenTheHeadsCannotBeRead) {
  ledger.list({{space, SpaceCoverage{{{author, 5}}, {}, true}}});
  EXPECT_EQ(judged([](const SpaceId&) -> std::optional<SpaceHeads> { throw std::runtime_error("a head cannot be read"); }), ClaimJudgement::unchecked);
}

TEST_F(StoreRepeatedClaim, IsMadeForASpaceThatCannotSay) {
  ledger.list({{space, SpaceCoverage{{{author, 5}}, {}, false}}});
  EXPECT_EQ(judged(at(5)), ClaimJudgement::write);
  ledger.list({{space, SpaceCoverage{{{author, 5}}, {}, true}}});
  EXPECT_EQ(judged(at(5, false)), ClaimJudgement::write) << "no listing covers it";
  EXPECT_EQ(judged([](const SpaceId&) { return std::optional<SpaceHeads>(); }), ClaimJudgement::write) << "not open here";
  EXPECT_EQ(judged({}), ClaimJudgement::write) << "no heads to ask";
}

TEST_F(StoreRepeatedClaim, ThatNamesNoSpaceIsJudgedByTheOneItsAuthorBelongsTo) {
  EXPECT_EQ(judged(at(5), std::nullopt), ClaimJudgement::write) << "no listing says";
  ledger.list({{space, SpaceCoverage{{{author, 5}}, {}, true}}});
  EXPECT_EQ(judged(at(5), std::nullopt), ClaimJudgement::write) << "listed there, and not proved its own";
  const SpaceCoverage owned{{{author, 5}}, {author}, true};
  ledger.list({{space, owned}});
  EXPECT_EQ(judged(at(5), std::nullopt), ClaimJudgement::over);
  ledger.list({{space, owned}, {other, owned}});
  EXPECT_EQ(judged(at(5), std::nullopt), ClaimJudgement::write) << "two spaces list the author as their own";
}

TEST_F(StoreRepeatedClaim, ThatNamesNoSpaceIsMadeWhenAnotherComesToListItsAuthorMeanwhile) {
  const SpaceCoverage owned{{{author, 5}}, {author}, true};
  ledger.list({{space, owned}});
  const RepeatedClaimCheck check(&ledger, nullptr, ledger.release(), at(5), std::nullopt, fifth);
  ledger.list({{space, owned}, {other, owned}});
  EXPECT_EQ(check.judge(RetentionClass::data, object), ClaimJudgement::write);
}

// A delete is known here before anything is asked of a space: the sender may not have been able to tell it, its
// heads may be unreadable, and nothing may be listed yet.
TEST_F(StoreRepeatedClaim, ADeleteHereHadSeenIsOverWhateverTheHeadsSay) {
  dannan::test::TempDir dir;
  test::TestPorts ports;
  ledger::DeleteRecords deletes(dir.path() / "deleted", test::key_of(0x4e), test::quiet_logger(), ports.files());
  const std::vector ids{object};
  deletes.note(ids, {{author, 5}}, nullptr, 100);
  const ReadSpaceHeads unreadable = [](const SpaceId&) -> std::optional<SpaceHeads> { throw std::runtime_error("a head cannot be read"); };
  const auto with = [&](const contract::ObjectLedger* published, const ReadSpaceHeads& heads, const RetentionDot& dot) {
    return RepeatedClaimCheck(published, &deletes, published ? published->release() : nullptr, heads, space, dot);
  };
  EXPECT_EQ(with(&ledger, unreadable, fifth).judge(RetentionClass::data, object), ClaimJudgement::over);
  EXPECT_EQ(with(&ledger, at(4), fifth).judge(RetentionClass::data, object), ClaimJudgement::over) << "its commit has not come here";
  EXPECT_EQ(with(nullptr, {}, fifth).judge(RetentionClass::data, object), ClaimJudgement::over) << "no ledger to ask";

  // What the delete had not seen, or did not name, is judged as if there were none.
  EXPECT_EQ(with(&ledger, at(4), {author, 6}).judge(RetentionClass::data, object), ClaimJudgement::write);
  EXPECT_EQ(with(&ledger, unreadable, {author, 6}).judge(RetentionClass::data, object), ClaimJudgement::unchecked);
  EXPECT_EQ(with(nullptr, {}, {author, 6}).judge(RetentionClass::data, object), ClaimJudgement::write);
  EXPECT_EQ(with(&ledger, at(4), fifth).judge(RetentionClass::data, numbered<contract::ObjectId>(5)), ClaimJudgement::write);
  EXPECT_EQ(with(&ledger, at(4), fifth).judge(RetentionClass::control, object), ClaimJudgement::write) << "a delete names DATA";
}

}  // namespace
}  // namespace dagda::store
