//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Requirement L8: the survey by diff, as primitives over trie sources.
//
// Moved from Macha's tests/test_availability.cpp (develop 5a06d3c), every
// assertion kept: test_a_survey_a_peer_could_not_finish_keeps_what_was_unavailable,
// test_the_survey_by_diff_finds_what_no_node_holds,
// test_what_this_node_lacks_is_the_referenced_set_less_every_disk. The
// path-table cases there are Macha's (its namespace and files API).

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "dagda/contract/horizon.h"
#include "dagda/ledger/availability.h"
#include "dagda/ledger/held_ledger.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/root.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::ledger {
namespace {

// Macha's extent_id: a deterministic id from a seed.
ObjectId extent_id(uint64_t seed) {
  ObjectId id{};
  for (auto& byte : id.bytes) {
    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    byte = static_cast<uint8_t>(seed >> 33);
  }
  return id;
}

ObjectId numbered_id(uint32_t n) {
  ObjectId id;
  for (size_t i = 0; i < 4; ++i) id.bytes[i] = static_cast<uint8_t>(n >> (8 * (3 - i)));
  id.bytes[31] = 1;
  return id;
}

HeldFn holds(const std::set<ObjectId>& ids) {
  return [&ids](const ObjectId& id) { return ids.contains(id); };
}

// A held trie over `ids`, as a disk's held ledger keeps one: ids with empty
// values.
std::unique_ptr<ObjectTrie> held_trie(dannan::storage::FileSystem& files, const std::filesystem::path& dir, const std::set<ObjectId>& ids) {
  std::mt19937_64 random(ids.size());
  std::map<ObjectId, Bytes> records;
  for (const auto& id : ids) records.emplace(id, Bytes{});
  return test::trie_of(files, dir, records, random);
}

// Each test's root: the file system its held tries are written through.
class LedgerAvailability : public ::testing::Test {
 protected:
  dannan::storage::FileSystem& files() { return _ports.files(); }

 private:
  test::TestPorts _ports;
};

// Macha: test_a_survey_a_peer_could_not_finish_keeps_what_was_unavailable.
TEST_F(LedgerAvailability, ASurveyAPeerCouldNotFinishKeepsWhatWasUnavailable) {
  AvailabilitySurvey last;
  last.unavailable = {extent_id(1), extent_id(2), extent_id(3)};
  std::sort(last.unavailable.begin(), last.unavailable.end());
  AvailabilitySurvey next;
  next.unavailable = {extent_id(4)};
  next.unknown = {extent_id(1), extent_id(5)};
  std::sort(next.unknown.begin(), next.unknown.end());
  // This node has since gained the second.
  const std::set<ObjectId> gained{extent_id(2)};
  keep_unavailable(next, last, holds(gained));
  std::vector<ObjectId> unavailable{extent_id(1), extent_id(3), extent_id(4)};
  std::sort(unavailable.begin(), unavailable.end());
  EXPECT_EQ(next.unavailable, unavailable);
  EXPECT_EQ(next.unknown, std::vector<ObjectId>{extent_id(5)});
}

// One peer's trie as a source that fails after its root.
class FailingSource final : public TrieSource {
 public:
  explicit FailingSource(ObjectTrie::Snapshot trie) : _inner(std::move(trie)) {}
  ObjectTrie::Summary root() override { return _inner.root(); }
  std::vector<ObjectTrie::Children> children(std::span<const ObjectTrie::Prefix>) override { throw std::runtime_error("peer went away"); }
  std::vector<std::vector<ObjectTrie::Record>> records(std::span<const ObjectTrie::Prefix>) override { throw std::runtime_error("peer went away"); }

 private:
  SnapshotSource _inner;
};

// Macha: test_the_survey_by_diff_finds_what_no_node_holds. From diffs: what
// no peer holds of what this node lacks is unavailable, and each peer lacks
// what this node holds and it does not, within what is referenced, on
// however many disks either side holds them.
TEST_F(LedgerAvailability, TheSurveyByDiffFindsWhatNoNodeHolds) {
  std::set<ObjectId> referenced;
  for (uint32_t i = 0; i < 3000; ++i) referenced.insert(numbered_id(i * 7919));
  const auto pick = [&](auto keep) {
    std::set<ObjectId> out;
    size_t i = 0;
    for (const auto& id : referenced)
      if (keep(i++)) out.insert(id);
    return out;
  };
  auto mine = pick([](size_t i) { return i % 3 != 0; });
  const auto first = pick([](size_t i) { return i % 5 != 0; });
  const auto second = pick([](size_t i) { return i % 2 == 0; });
  // Garbage this node holds that nothing refers to.
  mine.insert(numbered_id(0xfffffff0));

  std::vector<ObjectId> missing_here;
  for (const auto& id : referenced)
    if (!mine.contains(id)) missing_here.push_back(id);
  std::vector<ObjectId> unavailable;
  for (const auto& id : missing_here)
    if (!first.contains(id) && !second.contains(id)) unavailable.push_back(id);
  const auto lacking = [&](const std::set<ObjectId>& peer) {
    std::vector<ObjectId> out;
    for (const auto& id : mine)
      if (referenced.contains(id) && !peer.contains(id)) out.push_back(id);
    return out;
  };

  // This node and the first peer each hold on two disks, some ids on both.
  const auto split = [](const std::set<ObjectId>& ids, size_t part) {
    std::set<ObjectId> out;
    size_t i = 0;
    for (const auto& id : ids)
      if (i++ % 3 != part) out.insert(id);
    return out;
  };
  dannan::test::TempDir dir;
  auto here_a = held_trie(files(), dir.path() / "here-a", split(mine, 0));
  auto here_b = held_trie(files(), dir.path() / "here-b", split(mine, 1));
  const auto here = std::make_shared<const TrieUnion>(std::vector{here_a->snapshot(), here_b->snapshot()});
  auto one_a = held_trie(files(), dir.path() / "one-a", split(first, 0));
  auto one_b = held_trie(files(), dir.path() / "one-b", split(first, 2));
  auto two = held_trie(files(), dir.path() / "two", second);
  UnionSource one_source(std::make_shared<const TrieUnion>(std::vector{one_a->snapshot(), one_b->snapshot()}));
  SnapshotSource two_source(two->snapshot());
  std::vector<TrieSource*> peers{&one_source, &two_source};
  const std::vector<ObjectId> referenced_list(referenced.begin(), referenced.end());
  std::vector<PeerDiff> diffs;
  const auto survey = survey_by_diff(here, missing_here, contract::IdLookup(referenced_list), peers, diffs);
  EXPECT_EQ(survey.unavailable, unavailable);
  EXPECT_TRUE(survey.unknown.empty());
  EXPECT_EQ(survey.peers_asked, 2u);
  EXPECT_EQ(survey.peers_failed, 0u);
  ASSERT_EQ(diffs.size(), 2u);
  EXPECT_TRUE(diffs[0].answered);
  EXPECT_EQ(diffs[0].lacks, lacking(first));
  EXPECT_EQ(diffs[1].lacks, lacking(second));
  EXPECT_EQ(diffs[1].root, two->snapshot().root_hash());

  // Alone, nothing anyone else holds: everything missing is unavailable.
  std::vector<TrieSource*> none;
  EXPECT_EQ(survey_by_diff(here, missing_here, contract::IdLookup(referenced_list), none, diffs).unavailable, missing_here);

  // A peer that fails mid-diff: what the other does not hold might be its,
  // so it is unknown, and the other's lacks still stand.
  FailingSource failing(two->snapshot());
  std::vector<TrieSource*> broken{&one_source, &failing};
  const auto partial = survey_by_diff(here, missing_here, contract::IdLookup(referenced_list), broken, diffs);
  std::vector<ObjectId> not_first;
  for (const auto& id : missing_here)
    if (!first.contains(id)) not_first.push_back(id);
  EXPECT_EQ(partial.peers_failed, 1u);
  EXPECT_TRUE(partial.unavailable.empty());
  EXPECT_EQ(partial.unknown, not_first);
  EXPECT_TRUE(diffs[0].answered);
  EXPECT_EQ(diffs[0].lacks, lacking(first));
  EXPECT_FALSE(diffs[1].answered);
  EXPECT_EQ(diffs[1].why, "peer went away");
}

// The repair redesign's stage 1 (TODO/2026-11-16-repair-redesign.md): the survey keeps,
// for each peer that answered, what it holds of what is referenced and this node lacks.
// The diff has always learnt it and kept only whether some peer did; repair needs who,
// to count an object's copies and to know where to fetch it. What a peer holds that
// nothing refers to is not listed.
TEST_F(LedgerAvailability, TheSurveyKeepsWhoHoldsWhatThisNodeLacks) {
  std::set<ObjectId> referenced;
  for (uint32_t i = 0; i < 600; ++i) referenced.insert(numbered_id(i * 7919));
  const auto pick = [&](auto keep) {
    std::set<ObjectId> out;
    size_t i = 0;
    for (const auto& id : referenced)
      if (keep(i++)) out.insert(id);
    return out;
  };
  const auto mine = pick([](size_t i) { return i % 3 != 0; });
  auto first = pick([](size_t i) { return i % 5 != 0; });
  auto second = pick([](size_t i) { return i % 2 == 0; });
  // Garbage each peer holds that nothing refers to.
  first.insert(numbered_id(0xfffffff1));
  second.insert(numbered_id(0xfffffff2));

  std::vector<ObjectId> missing_here;
  for (const auto& id : referenced)
    if (!mine.contains(id)) missing_here.push_back(id);
  const auto holding = [&](const std::set<ObjectId>& peer) {
    std::vector<ObjectId> out;
    for (const auto& id : missing_here)
      if (peer.contains(id)) out.push_back(id);
    return out;
  };
  ASSERT_FALSE(holding(first).empty());
  ASSERT_NE(holding(first), holding(second));

  dannan::test::TempDir dir;
  auto here_trie = held_trie(files(), dir.path() / "here", mine);
  const auto here = std::make_shared<const TrieUnion>(std::vector{here_trie->snapshot()});
  auto one = held_trie(files(), dir.path() / "one", first);
  auto two = held_trie(files(), dir.path() / "two", second);
  SnapshotSource one_source(one->snapshot());
  SnapshotSource two_source(two->snapshot());
  std::vector<TrieSource*> peers{&one_source, &two_source};
  const std::vector<ObjectId> referenced_list(referenced.begin(), referenced.end());
  std::vector<PeerDiff> diffs;
  (void)survey_by_diff(here, missing_here, contract::IdLookup(referenced_list), peers, diffs);
  ASSERT_EQ(diffs.size(), 2u);
  EXPECT_EQ(diffs[0].holds, holding(first));
  EXPECT_EQ(diffs[1].holds, holding(second));

  // A peer that fails mid-diff says nothing of what it holds.
  FailingSource failing(two->snapshot());
  std::vector<TrieSource*> broken{&one_source, &failing};
  (void)survey_by_diff(here, missing_here, contract::IdLookup(referenced_list), broken, diffs);
  EXPECT_EQ(diffs[0].holds, holding(first));
  EXPECT_FALSE(diffs[1].answered);
  EXPECT_TRUE(diffs[1].holds.empty());
}

// A peer's trie that also claims `_claimed` in every records answer, in id
// order, whatever prefix was asked.
class ClaimingSource final : public TrieSource {
 public:
  ClaimingSource(ObjectTrie::Snapshot trie, ObjectId claimed) : _inner(std::move(trie)), _claimed(claimed) {}
  ObjectTrie::Summary root() override { return _inner.root(); }
  std::vector<ObjectTrie::Children> children(std::span<const ObjectTrie::Prefix> p) override { return _inner.children(p); }
  std::vector<std::vector<ObjectTrie::Record>> records(std::span<const ObjectTrie::Prefix> p) override {
    auto answers = _inner.records(p);
    for (auto& records : answers) {
      const auto at = std::lower_bound(records.begin(), records.end(), _claimed, [](const ObjectTrie::Record& r, const ObjectId& id) { return r.first < id; });
      if (at == records.end() || at->first != _claimed) records.insert(at, ObjectTrie::Record{_claimed, Bytes{}});
    }
    return answers;
  }

 private:
  SnapshotSource _inner;
  const ObjectId _claimed;
};

// A peer claiming to hold an id outside the prefix it was asked about cannot
// hide that id from repair: the diff with it fails, it counts as a peer that
// could not answer, and the id is unknown, never held.
TEST_F(LedgerAvailability, APeerClaimingAnIdOutsideThePrefixAskedHasNotAnswered) {
  std::set<ObjectId> referenced;
  for (uint32_t i = 0; i < 600; ++i) referenced.insert(numbered_id(i * 7919));
  // Referenced, held by nobody, and under no prefix the diff reads.
  const auto claimed = numbered_id(0xfffffff3);
  referenced.insert(claimed);
  std::set<ObjectId> mine;
  size_t i = 0;
  for (const auto& id : referenced)
    if (id != claimed && i++ % 3 != 0) mine.insert(id);
  std::set<ObjectId> theirs = mine;
  theirs.insert(numbered_id(5));
  std::vector<ObjectId> missing_here;
  for (const auto& id : referenced)
    if (!mine.contains(id)) missing_here.push_back(id);

  dannan::test::TempDir dir;
  auto here_trie = held_trie(files(), dir.path() / "here", mine);
  const auto here = std::make_shared<const TrieUnion>(std::vector{here_trie->snapshot()});
  auto peer_trie = held_trie(files(), dir.path() / "peer", theirs);
  const std::vector<ObjectId> referenced_list(referenced.begin(), referenced.end());
  std::vector<PeerDiff> diffs;

  // Honest, the peer leaves it unavailable.
  SnapshotSource honest(peer_trie->snapshot());
  std::vector<TrieSource*> peers{&honest};
  const auto truthful = survey_by_diff(here, missing_here, contract::IdLookup(referenced_list), peers, diffs);
  ASSERT_TRUE(diffs[0].answered);
  EXPECT_TRUE(truthful.is_unavailable(claimed));

  ClaimingSource lying(peer_trie->snapshot(), claimed);
  std::vector<TrieSource*> liars{&lying};
  const auto survey = survey_by_diff(here, missing_here, contract::IdLookup(referenced_list), liars, diffs);
  ASSERT_EQ(diffs.size(), 1u);
  EXPECT_FALSE(diffs[0].answered);
  EXPECT_NE(diffs[0].why.find("outside the prefix"), std::string::npos) << diffs[0].why;
  EXPECT_TRUE(diffs[0].holds.empty());
  EXPECT_EQ(survey.peers_failed, 1u);
  EXPECT_TRUE(survey.is_unknown(claimed));
  EXPECT_EQ(survey.unknown, missing_here);
}

// What a peer's record of an object both hold adds to this node's is learnt, referenced or not, and
// nothing else is: neither what it lacks nor what it holds changes by it. Once learnt there, and by
// the peer in its turn, the two tries are one and there is no more to say.
TEST_F(LedgerAvailability, TheSurveyLearnsWhatAPeerSaysOfClasses) {
  const auto of = [](bool unknown, std::set<std::string> names) { return HeldClasses{.unknown = unknown, .stored_kind = false, .names = std::move(names)}; };
  std::set<std::string> full;
  for (size_t i = 0; i < HeldLedger::max_classes; ++i) full.insert("class-" + std::to_string(100 + i));
  struct Case {
    std::string what;
    HeldClasses mine;
    HeldClasses theirs;
    bool learns;
    bool teaches;
  };
  const std::vector<Case> cases{
      {"each names another", of(false, {"one"}), of(false, {"two"}), true, true},
      {"unknown here", of(true, {}), of(false, {"one"}), true, false},
      {"unknown there", of(false, {"one"}), of(true, {}), false, true},
      {"unknown at both, one named here", of(true, {"one"}), of(true, {}), false, true},
      {"alike", of(false, {"one"}), of(false, {"one"}), false, false},
      {"unknown at both", of(true, {}), of(true, {}), false, false},
      {"more than a record names", of(false, full), of(false, {"zone"}), true, true},
      {"one was left out there", of(false, full), of(true, full), true, false},
  };
  std::map<ObjectId, Bytes> mine;
  std::map<ObjectId, Bytes> theirs;
  std::vector<ObjectId> ids;
  for (size_t i = 0; i < cases.size(); ++i) {
    ids.push_back(numbered_id(static_cast<uint32_t>(i * 7919)));
    mine.emplace(ids[i], HeldLedger::value_of(cases[i].mine));
    theirs.emplace(ids[i], HeldLedger::value_of(cases[i].theirs));
  }
  // One each that the other has not, beside them.
  const auto only_mine = numbered_id(0x7000001);
  const auto only_theirs = numbered_id(0x7000002);
  mine.emplace(only_mine, HeldLedger::value_of(of(false, {"one"})));
  theirs.emplace(only_theirs, HeldLedger::value_of(of(false, {"two"})));
  // A value of theirs this version cannot read says nothing.
  const auto unreadable = numbered_id(0x7000003);
  mine.emplace(unreadable, HeldLedger::value_of(of(false, {"one"})));
  theirs.emplace(unreadable, Bytes{9, 9, 9});

  dannan::test::TempDir dir;
  std::mt19937_64 random(28);
  // The first is referred to by nothing.
  std::vector<ObjectId> referenced(ids.begin() + 1, ids.end());
  referenced.insert(referenced.end(), {only_mine, only_theirs, unreadable});
  std::sort(referenced.begin(), referenced.end());
  int round = 0;
  // What a survey from `from` of `to` says is learnt, its lists checked, and recorded in `from`.
  const auto survey = [&](std::map<ObjectId, Bytes>& from, const std::map<ObjectId, Bytes>& to, const ObjectId& only_from, const ObjectId& only_to) {
    const auto at = dir.path() / std::to_string(round++);
    const auto here_trie = test::trie_of(files(), at / "here", from, random);
    const auto peer_trie = test::trie_of(files(), at / "peer", to, random);
    const auto here = std::make_shared<const TrieUnion>(std::vector{here_trie->snapshot()});
    SnapshotSource source(peer_trie->snapshot());
    std::vector<TrieSource*> peers{&source};
    std::vector<PeerDiff> diffs;
    std::map<ObjectId, HeldClasses> learnt;
    (void)survey_by_diff(here, {only_to}, contract::IdLookup(referenced), peers, diffs, {}, {},
                         [&](const ObjectId& id, const HeldClasses& classes) { EXPECT_TRUE(learnt.emplace(id, classes).second); });
    EXPECT_TRUE(diffs.at(0).answered);
    EXPECT_EQ(diffs.at(0).lacks, std::vector<ObjectId>{only_from});
    EXPECT_EQ(diffs.at(0).holds, std::vector<ObjectId>{only_to});
    for (const auto& [id, classes] : learnt)
      if (from.contains(id)) from[id] = HeldLedger::join_values(from[id], HeldLedger::value_of(classes));
    return learnt;
  };
  auto peers_next = theirs;
  const auto here_learnt = survey(mine, theirs, only_mine, only_theirs);
  // The peer surveys this node as it was before it learnt anything.
  std::map<ObjectId, Bytes> before;
  for (size_t i = 0; i < cases.size(); ++i) before.emplace(ids[i], HeldLedger::value_of(cases[i].mine));
  before.emplace(only_mine, mine.at(only_mine));
  before.emplace(unreadable, HeldLedger::value_of(of(false, {"one"})));
  const auto there_learnt = survey(peers_next, before, only_theirs, only_mine);
  for (size_t i = 0; i < cases.size(); ++i) {
    SCOPED_TRACE(cases[i].what);
    EXPECT_EQ(here_learnt.contains(ids[i]), cases[i].learns);
    if (here_learnt.contains(ids[i])) {
      EXPECT_EQ(here_learnt.at(ids[i]), cases[i].theirs);
    }
    EXPECT_EQ(there_learnt.contains(ids[i]), cases[i].teaches);
    EXPECT_EQ(mine.at(ids[i]), peers_next.at(ids[i]));
    EXPECT_EQ(mine.at(ids[i]), HeldLedger::value_of(HeldLedger::join(cases[i].mine, cases[i].theirs)));
  }
  EXPECT_FALSE(here_learnt.contains(unreadable));
  EXPECT_EQ(here_learnt.size(), 4u);
  EXPECT_TRUE(survey(mine, peers_next, only_mine, only_theirs).empty());
  EXPECT_TRUE(survey(peers_next, mine, only_theirs, only_mine).empty());
}

// A node that lacks an object has no record of its class, and its class says how many copies it has
// and who may hold one: the survey keeps what each holder says, for what is referenced and lacking
// here, and joins what several say. An object of its stored kind's class alone is not listed.
TEST_F(LedgerAvailability, TheSurveySaysTheClassesOfWhatOnlyPeersHold) {
  const auto of = [](bool unknown, bool stored_kind, std::set<std::string> names) {
    return HeldClasses{.unknown = unknown, .stored_kind = stored_kind, .names = std::move(names)};
  };
  const auto plain = numbered_id(0x6000001);
  const auto one = numbered_id(0x6000002);
  const auto two = numbered_id(0x6000003);
  const auto mixed = numbered_id(0x6000004);
  const auto lost = numbered_id(0x6000005);
  const auto unreadable = numbered_id(0x6000006);
  const auto garbage = numbered_id(0x6000007);
  const auto here_too = numbered_id(0x6000008);
  const std::map<ObjectId, Bytes> mine{{here_too, HeldLedger::value_of(of(false, false, {"one"}))}};
  const std::map<ObjectId, Bytes> first{
      {plain, HeldLedger::value_of(of(false, true, {}))},         {one, HeldLedger::value_of(of(false, false, {"one"}))},
      {two, HeldLedger::value_of(of(false, false, {"one"}))},     {mixed, HeldLedger::value_of(of(false, true, {}))},
      {lost, HeldLedger::value_of(of(true, false, {}))},          {unreadable, Bytes{9, 9, 9}},
      {garbage, HeldLedger::value_of(of(false, false, {"one"}))}, {here_too, HeldLedger::value_of(of(false, false, {"one"}))}};
  const std::map<ObjectId, Bytes> second{{two, HeldLedger::value_of(of(false, false, {"two"}))},
                                         {mixed, HeldLedger::value_of(of(false, false, {"two"}))},
                                         {lost, HeldLedger::value_of(of(false, false, {"two"}))}};
  // `garbage` is referred to by nothing.
  std::vector<ObjectId> missing{plain, one, two, mixed, lost, unreadable};
  std::sort(missing.begin(), missing.end());
  auto referenced = missing;
  referenced.push_back(here_too);
  std::sort(referenced.begin(), referenced.end());

  dannan::test::TempDir dir;
  std::mt19937_64 random(29);
  const auto here_trie = test::trie_of(files(), dir.path() / "here", mine, random);
  const auto first_trie = test::trie_of(files(), dir.path() / "first", first, random);
  const auto second_trie = test::trie_of(files(), dir.path() / "second", second, random);
  SnapshotSource first_source(first_trie->snapshot());
  SnapshotSource second_source(second_trie->snapshot());
  std::vector<TrieSource*> peers{&first_source, &second_source};
  std::vector<PeerDiff> diffs;
  (void)survey_by_diff(std::make_shared<const TrieUnion>(std::vector{here_trie->snapshot()}), missing, contract::IdLookup(referenced), peers, diffs);
  ASSERT_EQ(diffs.size(), 2u);
  ASSERT_TRUE(diffs[0].answered && diffs[1].answered);
  EXPECT_EQ(diffs[0].holds, missing);

  const auto listed = [](const std::vector<ObjectClasses>& said) {
    std::map<ObjectId, HeldClasses> out;
    for (const auto& item : said) EXPECT_TRUE(out.emplace(item.id, item.classes).second);
    EXPECT_TRUE(std::is_sorted(said.begin(), said.end(), [](const auto& a, const auto& b) { return a.id < b.id; }));
    return out;
  };
  const std::map<ObjectId, HeldClasses> first_says{
      {one, of(false, false, {"one"})}, {two, of(false, false, {"one"})}, {lost, of(true, false, {})}, {unreadable, of(true, false, {})}};
  EXPECT_EQ(listed(diffs[0].classes), first_says);

  PeerHolds holds;
  holds.classes = std::make_shared<const std::vector<ObjectClasses>>(joined_classes(diffs));
  const std::map<ObjectId, HeldClasses> together{{one, of(false, false, {"one"})},
                                                 {two, of(false, false, {"one", "two"})},
                                                 {mixed, of(false, true, {"two"})},
                                                 {lost, of(false, false, {"two"})},
                                                 {unreadable, of(true, false, {})}};
  EXPECT_EQ(listed(*holds.classes), together);
  EXPECT_EQ(holds.classes_of(two), of(false, false, {"one", "two"}));
  EXPECT_EQ(holds.classes_of(plain), of(false, true, {}));
}

// Each object is short by its own count: one copy is enough for an object wanting one, and three
// are too few for one wanting five.
TEST_F(LedgerAvailability, AnObjectIsShortOfCopiesByItsOwnCount) {
  const auto single = numbered_id(1);
  const auto usual = numbered_id(2);
  const auto many = numbered_id(3);
  const auto far = numbered_id(4);
  const auto wanted = [&](const ObjectId& id) -> size_t { return id == single ? 1 : id == many || id == far ? 5 : 3; };
  const auto list = [](std::vector<ObjectId> ids) {
    std::sort(ids.begin(), ids.end());
    return std::make_shared<const std::vector<ObjectId>>(std::move(ids));
  };
  // Five peers. Held here: `single` by nobody else, `usual` by two more, `many` by two more.
  // Lacking here: `far`, held by one.
  PeerLacks lacks;
  PeerHolds holds;
  for (uint8_t i = 0; i < 5; ++i) {
    dannan::identity::NodeId peer{};
    peer.bytes[0] = static_cast<uint8_t>(i + 1);
    lacks.lacks.emplace(peer, i < 2 ? list({single}) : list({single, usual, many}));
    holds.holds.emplace(peer, i == 0 ? list({far}) : list({}));
  }
  const auto count = count_copies(4, lacks, holds, 5, wanted);
  EXPECT_EQ(count.objects, 4u);
  EXPECT_EQ(count.below, 2u);
  EXPECT_EQ(count.last_copy, 1u);
  // With two nodes in all no more than two are wanted of any.
  PeerLacks alone;
  alone.lacks.emplace(lacks.lacks.begin()->first, list({single, many}));
  const auto small = count_copies(3, alone, {}, 1, wanted);
  EXPECT_EQ(small.below, 1u);
  EXPECT_EQ(small.last_copy, 1u);
}

// Macha: test_what_this_node_lacks_is_the_referenced_set_less_every_disk.
// What this node lacks: the referenced set, a trie and a list beside it, less
// what any of its disks holds, for none to three disks.
TEST_F(LedgerAvailability, WhatThisNodeLacksIsTheReferencedSetLessEveryDisk) {
  std::set<ObjectId> viewed;
  for (uint32_t i = 0; i < 2000; ++i) viewed.insert(numbered_id(i * 104729));
  // Beside the view: some ids of its own, one the view has as well.
  const std::vector<ObjectId> others{numbered_id(7), numbered_id(11), *viewed.begin()};
  std::set<ObjectId> referenced(viewed);
  referenced.insert(others.begin(), others.end());
  dannan::test::TempDir dir;
  auto view = held_trie(files(), dir.path() / "view", viewed);
  const contract::ReferencedSets sets(contract::ReferencedSets::Views{view->snapshot(), std::nullopt}, others, {});
  ASSERT_EQ(sets.size(contract::RetentionClass::data), referenced.size());

  std::vector<std::unique_ptr<ObjectTrie>> disks;
  std::vector<std::set<ObjectId>> held;
  for (size_t count = 0; count <= 3; ++count) {
    std::vector<ObjectTrie::Snapshot> parts;
    for (const auto& disk : disks) parts.push_back(disk->snapshot());
    std::vector<ObjectId> expected;
    for (const auto& id : referenced)
      if (std::none_of(held.begin(), held.end(), [&](const std::set<ObjectId>& on) { return on.contains(id); })) expected.push_back(id);
    EXPECT_EQ(sets.not_held(contract::RetentionClass::data, parts), expected) << count << " disks";
    // The next disk holds every few referenced ids, one of the others, and
    // garbage nothing refers to.
    std::set<ObjectId> next;
    size_t i = 0;
    for (const auto& id : referenced)
      if (i++ % (count + 2) == count) next.insert(id);
    next.insert(others[count % 2]);
    next.insert(numbered_id(0xfffffff0 - static_cast<uint32_t>(count)));
    disks.push_back(held_trie(files(), dir.path() / ("disk" + std::to_string(count)), next));
    held.push_back(next);
  }
}

// Macha's test_what_is_not_held_pauses_over_the_ids_beside_the_view
// (test_availability.cpp): the join pauses between pages over the ids beside the
// held view too, so a stop asked for there ends it at the next page, not after
// every id.
TEST_F(LedgerAvailability, WhatIsNotHeldPausesOverTheIdsBesideTheView) {
  const std::set<ObjectId> viewed{numbered_id(1), numbered_id(2)};
  std::vector<ObjectId> others;
  for (uint32_t i = 0; i < 10000; ++i) others.push_back(numbered_id(1000 + i));
  std::sort(others.begin(), others.end());
  dannan::test::TempDir dir;
  auto view = held_trie(files(), dir.path() / "view", viewed);
  const contract::ReferencedSets sets(contract::ReferencedSets::Views{view->snapshot(), std::nullopt}, others, {});
  const std::vector<ObjectTrie::Snapshot> parts;

  size_t pauses = 0;
  const auto all = sets.not_held(contract::RetentionClass::data, parts, [&] { ++pauses; });
  EXPECT_EQ(all.size(), viewed.size() + others.size());
  EXPECT_GE(pauses, others.size() / 4096);

  size_t before_stop = 0;
  EXPECT_THROW((void)sets.not_held(contract::RetentionClass::data, parts,
                                   [&] {
                                     ++before_stop;
                                     throw MaintenanceStopping();
                                   }),
               MaintenanceStopping);
  EXPECT_EQ(before_stop, 1u);
}

// ---- What is short of its copies ----

dannan::identity::NodeId peer_numbered(uint8_t n) {
  dannan::identity::NodeId id;
  id.bytes[0] = n;
  return id;
}

std::shared_ptr<const std::vector<ObjectId>> listed(std::initializer_list<uint32_t> numbers) {
  std::vector<ObjectId> ids;
  for (const auto n : numbers) ids.push_back(numbered_id(n));
  std::sort(ids.begin(), ids.end());
  return std::make_shared<const std::vector<ObjectId>>(std::move(ids));
}

// Three peers and two copies: a peer lacking an object is how it should be, and only what fewer
// than two of the four nodes hold is short.
TEST(LedgerCopyCount, WithMoreNodesThanCopiesAPeerLackingAnObjectIsNoShortage) {
  PeerLacks lacks;
  lacks.lacks = {{peer_numbered(1), listed({1, 2})}, {peer_numbered(2), listed({1, 2})}, {peer_numbered(3), listed({2})}};
  PeerHolds holds;  // 3 is on two peers, 4 on one.
  holds.holds = {{peer_numbered(1), listed({3})}, {peer_numbered(2), listed({3, 4})}, {peer_numbered(3), listed({})}};
  const auto count = count_copies(10, lacks, holds, 3, 2);
  EXPECT_EQ(count.objects, 10u);
  EXPECT_EQ(count.below, 2u);      // 2 here alone, 4 there alone.
  EXPECT_EQ(count.last_copy, 2u);  // The same two.
}

TEST(LedgerCopyCount, AnObjectShortButNotOnItsLastCopyIsOnlyBelow) {
  PeerLacks lacks;
  lacks.lacks = {{peer_numbered(1), listed({1})}, {peer_numbered(2), listed({})}};
  PeerHolds holds;
  holds.holds = {{peer_numbered(1), listed({})}, {peer_numbered(2), listed({})}};
  const auto count = count_copies(1, lacks, holds, 2, 3);
  EXPECT_EQ(count.below, 1u);
  EXPECT_EQ(count.last_copy, 0u);
}

// Three copies wanted and two nodes left: what both hold is short of nothing repair could mend.
TEST(LedgerCopyCount, NoMoreCopiesAreWantedThanThereAreNodesToHoldThem) {
  PeerLacks lacks;
  lacks.lacks = {{peer_numbered(1), listed({7})}};
  const auto pair = count_copies(5, lacks, {}, 1, 3);
  EXPECT_EQ(pair.below, 1u);
  EXPECT_EQ(pair.last_copy, 1u);
  const auto alone = count_copies(5, {}, {}, 0, 3);
  EXPECT_EQ(alone.below, 0u);
  EXPECT_EQ(alone.last_copy, 0u) << "a node by itself has nobody to copy to";
}

TEST(LedgerCopyCount, APeerThatCouldNotAnswerIsNoProofOfAShortage) {
  PeerLacks lacks;  // Two peers host; only the first answered.
  lacks.lacks = {{peer_numbered(1), listed({1})}};
  PeerHolds holds;
  holds.holds = {{peer_numbered(1), listed({2})}};
  const auto count = count_copies(2, lacks, holds, 2, 2);
  EXPECT_EQ(count.below, 0u);
  EXPECT_EQ(count.last_copy, 0u);
}

}  // namespace
}  // namespace dagda::ledger
