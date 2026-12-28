//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The provider a node's collector always runs on (the maintainer's ruling: Dagda always runs
// the collector; register spaces feed it through Dagda's own provider, unioned with an owner's
// when one is registered). With one contributor active it passes everything through unchanged;
// with both it unions what they refer to and keeps every gate as strict as the stricter one.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

#include "dagda/ledger/union_reachability.h"
#include "dagda/test/fixtures/reachability.h"

namespace dagda::ledger {
namespace {

using contract::Hash256;
using contract::Reachability;
using contract::RetentionClock;
using test::TestProvider;

constexpr uint64_t behind = std::numeric_limits<uint64_t>::max();

ObjectId id(uint8_t n) {
  ObjectId out{};
  out.bytes[0] = n;
  return out;
}

Hash256 hash(uint8_t n) {
  Hash256 out{};
  out.bytes[0] = n;
  return out;
}

contract::NodeId author(uint8_t n) {
  contract::NodeId out{};
  out.bytes[0] = n;
  return out;
}

std::vector<ObjectId> sorted(std::vector<ObjectId> ids) {
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  return ids;
}

// The owner's side: generation 5, its sole head 0x50, an epoch, a retirement.
void as_owner(TestProvider& owner) {
  owner.current_generation = 5;
  owner.known = 5;
  owner.answer.data = {id(1), id(2)};
  owner.answer.control = {id(10)};
  owner.answer.garbage = {contract::Garbage{id(3), 7, {}}};
  owner.answer.batches = {contract::GarbageBatch{id(11), 7, 1}};
  owner.answer.complete = true;
  owner.answer.entries = 4;
  owner.head = hash(0x50);
  owner.heads[hash(0x50)] = Reachability{};
  owner.heads[hash(0x50)].data = {id(1)};
  owner.heads[hash(0x50)].control = {id(10)};
  owner.heads[hash(0x50)].complete = true;
  owner.heads[hash(0x50)].head = hash(0x50);
  owner.heads[hash(0x50)].clock = {{author(1), 5}, {author(2), 3}};
  owner.epoch = contract::ControlEpoch{4, {}};
}

// The register spaces' side: generation 9, head 0x90.
void as_spaces(TestProvider& spaces) {
  spaces.current_generation = 9;
  spaces.known = 9;
  spaces.answer.data = {id(2), id(4)};
  spaces.answer.control = {id(12)};
  spaces.answer.complete = true;
  spaces.head = hash(0x90);
  spaces.heads[hash(0x90)] = Reachability{};
  spaces.heads[hash(0x90)].data = {id(4)};
  spaces.heads[hash(0x90)].control = {id(12)};
  spaces.heads[hash(0x90)].complete = true;
  spaces.heads[hash(0x90)].head = hash(0x90);
  spaces.heads[hash(0x90)].clock = {{author(1), 2}, {author(3), 9}};
}

// With no owner the spaces are asked alone, and what they say goes through unchanged, their CONTROL
// epoch and its hold too; no tombstone reaches anyone.
TEST(LedgerUnionReachability, TheSpacesAloneGoStraightThrough) {
  TestProvider spaces;
  as_spaces(spaces);
  spaces.epoch = contract::ControlEpoch{2, {}};
  UnionReachability provider(spaces);
  EXPECT_FALSE(provider.has_owner());
  EXPECT_EQ(provider.generation(), 9u);
  EXPECT_EQ(provider.known_generation(), 9u);
  const auto inventory = provider.inventory({});
  EXPECT_EQ(inventory.generation, 9u);
  EXPECT_EQ(inventory.data, spaces.answer.data);
  EXPECT_EQ(inventory.control, spaces.answer.control);
  EXPECT_TRUE(inventory.complete);
  ASSERT_EQ(provider.release_head(), hash(0x90));
  const auto release = provider.release(hash(0x90));
  EXPECT_EQ(release.head, hash(0x90));
  EXPECT_EQ(release.clock, spaces.heads[hash(0x90)].clock);
  EXPECT_EQ(release.data, spaces.heads[hash(0x90)].data);

  ASSERT_TRUE(provider.control_epoch());
  EXPECT_EQ(provider.control_epoch()->sequence, 2u);
  bool removed = false;
  EXPECT_FALSE(provider.within_control_epoch(1, [&] { removed = true; }));
  EXPECT_FALSE(removed);
  EXPECT_TRUE(provider.within_control_epoch(2, [&] { removed = true; }));
  EXPECT_TRUE(removed);
  provider.collect_garbage({});
  EXPECT_TRUE(spaces.collected.empty());
}

// With an owner and no space open (generation zero), the owner is asked alone, exactly as
// before register spaces fed the collector.
TEST(LedgerUnionReachability, TheOwnerAloneGoesStraightThrough) {
  TestProvider owner;
  as_owner(owner);
  owner.known = 6;
  TestProvider spaces;
  spaces.current_generation = 0;
  spaces.known = 0;
  UnionReachability provider(spaces);
  provider.set_owner(&owner);
  EXPECT_TRUE(provider.has_owner());
  EXPECT_EQ(provider.generation(), 5u);
  EXPECT_EQ(provider.known_generation(), 6u);
  const auto inventory = provider.inventory({});
  EXPECT_EQ(inventory.generation, 5u);
  EXPECT_EQ(inventory.data, owner.answer.data);
  EXPECT_EQ(inventory.garbage, owner.answer.garbage);
  EXPECT_EQ(inventory.batches, owner.answer.batches);
  EXPECT_EQ(inventory.entries, 4u);
  EXPECT_EQ(spaces.inventories, 0);
  ASSERT_EQ(provider.release_head(), hash(0x50));
  EXPECT_EQ(provider.release(hash(0x50)).clock, owner.heads[hash(0x50)].clock);
  EXPECT_EQ(spaces.releases, 0);
  ASSERT_TRUE(provider.control_epoch());
  EXPECT_EQ(provider.control_epoch()->sequence, 4u);
  bool removed = false;
  EXPECT_TRUE(provider.within_control_epoch(4, [&] { removed = true; }));
  EXPECT_TRUE(removed);
  provider.collect_garbage({});
  EXPECT_EQ(owner.collected.size(), 1u);

  // Unset, the spaces are asked again.
  provider.set_owner(nullptr);
  EXPECT_FALSE(provider.has_owner());
  EXPECT_EQ(provider.generation(), 0u);
  EXPECT_FALSE(provider.control_epoch());
}

// Both active: what either refers to is referenced; the counted views, retirements and
// batches are the owner's; the stamp is neither contributor's own generation.
TEST(LedgerUnionReachability, BothActiveUnionWhatTheyReferTo) {
  TestProvider owner;
  as_owner(owner);
  TestProvider spaces;
  as_spaces(spaces);
  UnionReachability provider(spaces);
  provider.set_owner(&owner);
  const auto generation = provider.generation();
  EXPECT_NE(generation, 5u);
  EXPECT_NE(generation, 9u);
  EXPECT_NE(generation, 0u);
  const auto inventory = provider.inventory({});
  EXPECT_EQ(inventory.generation, generation);
  EXPECT_EQ(sorted(inventory.data), (std::vector<ObjectId>{id(1), id(2), id(4)}));
  EXPECT_EQ(sorted(inventory.control), (std::vector<ObjectId>{id(10), id(12)}));
  EXPECT_EQ(inventory.garbage, owner.answer.garbage);
  EXPECT_EQ(inventory.batches, owner.answer.batches);
  EXPECT_TRUE(inventory.complete);
  EXPECT_EQ(provider.known_generation(), generation);
  // The owner keeps the CONTROL epoch and the tombstones.
  ASSERT_TRUE(provider.control_epoch());
  EXPECT_EQ(provider.control_epoch()->sequence, 4u);
  provider.collect_garbage({});
  EXPECT_EQ(owner.collected.size(), 1u);
  EXPECT_TRUE(spaces.collected.empty());
}

// An answer is complete only when both are: an incomplete inventory shuts every destructive
// gate, and an incomplete release is never published.
TEST(LedgerUnionReachability, EitherIncompleteMakesTheAnswerIncomplete) {
  TestProvider owner;
  as_owner(owner);
  TestProvider spaces;
  as_spaces(spaces);
  spaces.answer.complete = false;
  spaces.heads[hash(0x90)].complete = false;
  UnionReachability provider(spaces);
  provider.set_owner(&owner);
  EXPECT_FALSE(provider.inventory({}).complete);
  const auto head = provider.release_head();
  ASSERT_TRUE(head);
  EXPECT_FALSE(provider.release(*head).complete);

  spaces.answer.complete = true;
  spaces.heads[hash(0x90)].complete = true;
  owner.answer.complete = false;
  owner.heads[hash(0x50)].complete = false;
  EXPECT_FALSE(provider.inventory({}).complete);
  EXPECT_FALSE(provider.release(*provider.release_head()).complete);
}

// The release clock gives each author the lowest clock any contributor listing it gives: a
// claim one contributor has not observed is never released on the other's word. An author
// only one lists keeps that one's clock.
TEST(LedgerUnionReachability, TheReleaseClockIsThePerAuthorMinimum) {
  TestProvider owner;
  as_owner(owner);
  TestProvider spaces;
  as_spaces(spaces);
  UnionReachability provider(spaces);
  provider.set_owner(&owner);
  const auto head = provider.release_head();
  ASSERT_TRUE(head);
  const auto release = provider.release(*head);
  EXPECT_TRUE(release.complete);
  EXPECT_EQ(release.head, *head);
  EXPECT_EQ(release.clock, (RetentionClock{{author(1), 2}, {author(2), 3}, {author(3), 9}}));
  EXPECT_EQ(sorted(release.data), (std::vector<ObjectId>{id(1), id(4)}));
  EXPECT_EQ(sorted(release.control), (std::vector<ObjectId>{id(10), id(12)}));

  // A space that abstains clocks its authors at zero, and zero wins.
  spaces.heads[hash(0x90)].clock[author(2)] = 0;
  const auto abstained = provider.release(*head);
  EXPECT_EQ(abstained.clock.at(author(2)), 0u);
}

// What the listing covers of each space goes through, but an author the owner clocks as well is no one space's own.
TEST(LedgerUnionReachability, WhatTheSpacesCoverGoesThroughLessTheOwnersAuthors) {
  TestProvider owner;
  as_owner(owner);
  TestProvider spaces;
  as_spaces(spaces);
  const contract::SpaceCoverage covered{{{author(1), 7}, {author(3), 9}}, {author(1), author(3)}, true};
  spaces.heads[hash(0x90)].spaces = {{hash(0x91), covered}};
  UnionReachability provider(spaces);
  EXPECT_EQ(provider.release(hash(0x90)).spaces, spaces.heads[hash(0x90)].spaces);
  provider.set_owner(&owner);
  const auto head = provider.release_head();
  ASSERT_TRUE(head);
  const auto release = provider.release(*head);
  ASSERT_EQ(release.spaces.size(), 1u);
  EXPECT_EQ(release.spaces.at(hash(0x91)).commits, covered.commits);
  EXPECT_EQ(release.spaces.at(hash(0x91)).own, (std::set<contract::NodeId>{author(3)}));
}

// The release head is a digest of both heads: it moves when either does, and there is none
// while either has none (an owner with several heads releases nothing, as before).
TEST(LedgerUnionReachability, TheReleaseHeadIsADigestOfBoth) {
  TestProvider owner;
  as_owner(owner);
  TestProvider spaces;
  as_spaces(spaces);
  UnionReachability provider(spaces);
  provider.set_owner(&owner);
  const auto first = provider.release_head();
  ASSERT_TRUE(first);
  EXPECT_NE(*first, hash(0x50));
  EXPECT_NE(*first, hash(0x90));
  EXPECT_EQ(provider.release_head(), first);

  spaces.head = hash(0x91);
  spaces.heads[hash(0x91)] = spaces.heads[hash(0x90)];
  const auto second = provider.release_head();
  ASSERT_TRUE(second);
  EXPECT_NE(*second, *first);
  owner.head = hash(0x51);
  owner.heads[hash(0x51)] = owner.heads[hash(0x50)];
  const auto third = provider.release_head();
  ASSERT_TRUE(third);
  EXPECT_NE(*third, *second);
  EXPECT_NE(*third, *first);
  // Each digest still names what it was answered for.
  EXPECT_EQ(provider.release(*first).head, *first);

  owner.head.reset();
  EXPECT_FALSE(provider.release_head());
  owner.head = hash(0x51);
  spaces.head.reset();
  EXPECT_FALSE(provider.release_head());
  // A head neither answered goes to the owner, who cannot read it.
  EXPECT_THROW(provider.release(hash(0x77)), std::runtime_error);
}

// The inventory is behind, and the gates shut, when either contributor knows a newer
// generation than it holds, or when either generation has moved since the last inventory.
TEST(LedgerUnionReachability, KnownIsBehindOnAnyMove) {
  TestProvider owner;
  as_owner(owner);
  TestProvider spaces;
  as_spaces(spaces);
  UnionReachability provider(spaces);
  provider.set_owner(&owner);
  // No inventory yet.
  EXPECT_EQ(provider.known_generation(), behind);
  const auto stamp = provider.inventory({}).generation;
  EXPECT_EQ(provider.known_generation(), stamp);

  spaces.current_generation = 10;
  spaces.known = 10;
  EXPECT_NE(provider.generation(), stamp);
  EXPECT_EQ(provider.known_generation(), behind);
  const auto moved = provider.inventory({}).generation;
  EXPECT_NE(moved, stamp);
  EXPECT_EQ(provider.known_generation(), moved);

  owner.known = 6;
  EXPECT_EQ(provider.known_generation(), behind);
  owner.known = 5;
  spaces.known = behind;
  EXPECT_EQ(provider.known_generation(), behind);
  spaces.known = 10;
  EXPECT_EQ(provider.known_generation(), moved);

  owner.current_generation = 6;
  owner.known = 6;
  EXPECT_EQ(provider.known_generation(), behind);
}

}  // namespace
}  // namespace dagda::ledger
