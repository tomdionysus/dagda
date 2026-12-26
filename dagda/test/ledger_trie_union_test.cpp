//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Requirement L5.
//
// Moved from Macha's tests/test_object_ledger.cpp (develop 5a06d3c):
// test_a_union_of_tries_reads_as_one_trie_of_their_records.

#include <gtest/gtest.h>

#include <map>
#include <memory>
#include <random>
#include <vector>

#include "dagda/ledger/held_ledger.h"
#include "dagda/ledger/object_trie.h"
#include "dagda/ledger/trie_diff.h"
#include "dagda/ledger/trie_union.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/root.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::ledger {
namespace {

using test::clustered_id;
using test::id_of;
using test::prefix_of;
using test::trie_of;

// Each test's root: the file system its tries are written through.
class LedgerTrieUnion : public ::testing::Test {
 protected:
  dannan::storage::FileSystem& files() { return _ports.files(); }

 private:
  test::TestPorts _ports;
};

// Macha: test_a_union_of_tries_reads_as_one_trie_of_their_records. Below
// every prefix their union reads as one trie holding their records does,
// however the records are split and shared among the parts, and diffs
// against it as equal. One made from the last after some puts and removals
// reads as one made afresh.
TEST_F(LedgerTrieUnion, ReadsAsOneTrieOfTheirRecords) {
  std::mt19937_64 random(25);
  const Bytes one_held{0, 0, 0, 0, 0, 0, 0, 1};
  for (const size_t size : {size_t{0}, size_t{90}, size_t{3000}})
    for (const size_t count : {size_t{1}, size_t{2}, size_t{3}}) {
      std::vector<std::map<ObjectId, Bytes>> held(count);
      for (size_t i = 0; i < size; ++i) {
        // On one part, and now and then on another as well.
        const auto id = clustered_id(random);
        const auto at = random() % count;
        held[at].emplace(id, one_held);
        if (random() % 4 == 0) held[(at + 1) % count].emplace(id, one_held);
      }
      std::vector<dannan::test::TempDir> dirs(count);
      std::vector<std::unique_ptr<ObjectTrie>> tries;
      for (size_t i = 0; i < count; ++i) tries.push_back(trie_of(files(), dirs[i].path(), held[i], random));
      const auto snapshots = [&] {
        std::vector<ObjectTrie::Snapshot> out;
        for (const auto& trie : tries) out.push_back(trie->snapshot());
        return out;
      };
      const auto check = [&](const std::shared_ptr<const TrieUnion>& merged) {
        std::map<ObjectId, Bytes> all;
        for (const auto& part : held) all.insert(part.begin(), part.end());
        dannan::test::TempDir whole_dir;
        const auto whole = trie_of(files(), whole_dir.path(), all, random);
        const auto one = whole->snapshot();
        EXPECT_TRUE(merged->root() == (ObjectTrie::Summary{one.size(), one.root_hash()}));
        std::vector<ObjectTrie::Prefix> prefixes{ObjectTrie::Prefix{}};
        for (uint8_t length = 1; length <= 4 && !all.empty(); ++length)
          for (int i = 0; i < 4; ++i) {
            auto at = all.begin();
            std::advance(at, static_cast<long>(random() % all.size()));
            prefixes.push_back(prefix_of(at->first, length));
          }
        prefixes.push_back(prefix_of(id_of(random), 2));
        EXPECT_TRUE(merged->children(prefixes) == one.children(prefixes));
        EXPECT_TRUE(merged->records(prefixes) == one.records(prefixes));
        if (!all.empty()) {
          EXPECT_EQ(merged->get(all.begin()->first), one_held);
          EXPECT_FALSE(merged->get(id_of(random)));
        }
        SnapshotSource a(one);
        UnionSource b(merged);
        size_t differences = 0;
        diff_tries(a, b, [&](const TrieDifference&) { ++differences; });
        EXPECT_EQ(differences, 0u);
      };
      const auto first = std::make_shared<const TrieUnion>(snapshots());
      check(first);

      for (int change = 0; change < 60; ++change) {
        const auto at = random() % count;
        if (random() % 2 == 0 || held[at].empty()) {
          const auto id = clustered_id(random);
          held[at].emplace(id, one_held);
          tries[at]->apply(std::vector<ObjectTrie::Change>{{id, one_held}});
        } else {
          auto victim = held[at].begin();
          std::advance(victim, static_cast<long>(random() % held[at].size()));
          tries[at]->apply(std::vector<ObjectTrie::Change>{{victim->first, std::nullopt}});
          held[at].erase(victim);
        }
      }
      check(std::make_shared<const TrieUnion>(snapshots(), first.get()));
      check(std::make_shared<const TrieUnion>(snapshots()));
    }
}

// Disks that hold one object under different classes: with the held records' Join the union reads as
// one trie whose records name them all, in whatever order the disks come, and one made from the last
// reads as one made afresh.
TEST_F(LedgerTrieUnion, JoinsWhatItsPartsSayOfOneObject) {
  std::mt19937_64 random(27);
  const auto one = HeldLedger::value_of({.unknown = false, .stored_kind = false, .names = {"one"}});
  const auto two = HeldLedger::value_of({.unknown = false, .stored_kind = false, .names = {"two"}});
  const auto both = HeldLedger::value_of({.unknown = false, .stored_kind = false, .names = {"one", "two"}});
  const auto unknown = HeldLedger::value_of({.unknown = true, .stored_kind = false, .names = {}});
  for (const size_t size : {size_t{40}, size_t{3000}}) {
    SCOPED_TRACE(size);
    std::map<ObjectId, Bytes> first;
    std::map<ObjectId, Bytes> second;
    std::map<ObjectId, Bytes> all;
    std::vector<ObjectId> shared;
    for (size_t i = 0; i < size; ++i) {
      const auto id = clustered_id(random);
      if (all.contains(id)) continue;
      switch (i % 5) {
        case 0:
          first.emplace(id, one);
          second.emplace(id, two);
          all.emplace(id, both);
          shared.push_back(id);
          break;
        case 1:
          first.emplace(id, unknown);
          second.emplace(id, two);
          all.emplace(id, two);
          break;
        case 2:
          first.emplace(id, one);
          second.emplace(id, one);
          all.emplace(id, one);
          break;
        case 3:
          first.emplace(id, one);
          all.emplace(id, one);
          break;
        default:
          second.emplace(id, two);
          all.emplace(id, two);
      }
    }
    dannan::test::TempDir dir;
    const auto a = trie_of(files(), dir.path() / "a", first, random);
    const auto b = trie_of(files(), dir.path() / "b", second, random);
    const auto union_of = [&](const std::unique_ptr<ObjectTrie>& left, const std::unique_ptr<ObjectTrie>& right, const TrieUnion* hint) {
      return std::make_shared<const TrieUnion>(std::vector{left->snapshot(), right->snapshot()}, hint, &HeldLedger::join_values);
    };
    const auto check = [&](const std::shared_ptr<const TrieUnion>& merged) {
      dannan::test::TempDir whole_dir;
      const auto whole = trie_of(files(), whole_dir.path(), all, random);
      const auto expected = whole->snapshot();
      EXPECT_TRUE(merged->root() == (ObjectTrie::Summary{expected.size(), expected.root_hash()}));
      std::vector<ObjectTrie::Prefix> prefixes{ObjectTrie::Prefix{}};
      for (uint8_t length = 1; length <= 4; ++length) prefixes.push_back(prefix_of(shared.front(), length));
      EXPECT_TRUE(merged->children(prefixes) == expected.children(prefixes));
      EXPECT_TRUE(merged->records(prefixes) == expected.records(prefixes));
      size_t wrong = 0;
      for (const auto& [id, value] : all) wrong += merged->get(id) == std::optional(value) ? 0 : 1;
      EXPECT_EQ(wrong, 0u);
      SnapshotSource left(expected);
      UnionSource right(merged);
      size_t differences = 0;
      diff_tries(left, right, [&](const TrieDifference&) { ++differences; });
      EXPECT_EQ(differences, 0u);
    };
    const auto made = union_of(a, b, nullptr);
    check(made);
    check(union_of(b, a, nullptr));

    // One disk learns what the other says of one object: the union is as it was.
    a->apply(std::vector<ObjectTrie::Change>{{shared.front(), both}});
    const auto again = union_of(a, b, made.get());
    check(again);
    // And a class the union did not have.
    const auto three = HeldLedger::value_of({.unknown = false, .stored_kind = true, .names = {"three"}});
    a->apply(std::vector<ObjectTrie::Change>{{shared.back(), three}});
    all[shared.back()] = HeldLedger::value_of({.unknown = false, .stored_kind = true, .names = {"three", "two"}});
    check(union_of(a, b, again.get()));
  }
}

}  // namespace
}  // namespace dagda::ledger
