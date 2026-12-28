//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

#include "dagda/export.h"
#include "dagda/ledger/object_trie.h"

namespace dagda::ledger {

// One side of a diff: a trie that answers, for a batch of prefixes, the
// subtrees one byte below each and the records below each. A snapshot or a
// union here; a peer's trie over the wire (step 3).
class DAGDA_EXPORT TrieSource {
 public:
  virtual ~TrieSource() = default;
  virtual ObjectTrie::Summary root() = 0;
  virtual std::vector<ObjectTrie::Children> children(std::span<const ObjectTrie::Prefix>) = 0;
  virtual std::vector<std::vector<ObjectTrie::Record>> records(std::span<const ObjectTrie::Prefix>) = 0;
};

// A snapshot as a source. Keeps its own copy of the snapshot.
class DAGDA_EXPORT SnapshotSource final : public TrieSource {
 public:
  explicit SnapshotSource(ObjectTrie::Snapshot snapshot) : _snapshot(std::move(snapshot)) {}
  ObjectTrie::Summary root() override { return {_snapshot.size(), _snapshot.root_hash()}; }
  std::vector<ObjectTrie::Children> children(std::span<const ObjectTrie::Prefix> p) override { return _snapshot.children(p); }
  std::vector<std::vector<ObjectTrie::Record>> records(std::span<const ObjectTrie::Prefix> p) override { return _snapshot.records(p); }

 private:
  ObjectTrie::Snapshot _snapshot;
};

// An id whose record differs: held by one side only, or with another value.
struct DAGDA_EXPORT TrieDifference {
  ObjectId id;
  std::optional<Bytes> left;
  std::optional<Bytes> right;
  bool operator==(const TrieDifference&) const = default;
};

// What a diff asked of each side.
struct DAGDA_EXPORT TrieDiffCost {
  // Batches of questions: one children() and one records() a side count as
  // one round each.
  size_t rounds = 0;
  size_t prefixes = 0;
  size_t records = 0;
};

// The most prefixes one diff asks of each side by default. A peer's answers
// steer the descent, and one reporting a difference in every slot would fan it
// out 256 ways a level; this stops that before its fourth level (256^3 more),
// while an honest diff, which asks at most about a prefix a level for each
// record that differs, passes it with millions of differences.
inline constexpr size_t trie_diff_prefixes_max = size_t{1} << 24;

// What one diff may ask. The caller's (AvailabilityOptions carries the survey's).
struct DAGDA_EXPORT TrieDiffOptions {
  // Prefixes asked of each side, children and records together (TrieDiffCost::prefixes).
  size_t prefixes_max = trie_diff_prefixes_max;
};

// A diff a source's answers ended: an answer that breaks the protocol (a
// record outside the prefix asked, records out of order, a count of answers
// other than the prefixes asked), or a descent past the budget. The source
// counts as one that could not answer, never as one that did.
class DAGDA_EXPORT TrieDiffFailed : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// Requirement L6. Every id whose record differs between the two sides, each
// once, in no particular order. Descends a level at a time: each side is
// asked once per level about every subtree whose summaries differ, and
// records are read once neither side holds more than a leaf below a prefix.
// Where the sides agree nothing below is read, so the cost follows the
// difference, not the size. `pause`, if given, is called between rounds.
// Throws TrieDiffFailed, before asking or visiting anything more, for an
// answer outside the protocol or for more than `options.prefixes_max`
// prefixes; nothing from the round that broke it is visited. Waits on what
// the sources wait on; an exception from a source ends it.
DAGDA_EXPORT TrieDiffCost diff_tries(TrieSource& left, TrieSource& right, const std::function<void(const TrieDifference&)>& visit,
                                     const std::function<void()>& pause = {}, const TrieDiffOptions& options = {});

// The records of `wanted` whose ids none of `held` holds, in id order: one
// pass over each in step, a page at a time. `pause`, if given, is called
// between pages. Waits on the state device.
DAGDA_EXPORT void records_not_held(const ObjectTrie::Snapshot& wanted, std::span<const ObjectTrie::Snapshot> held,
                                   const std::function<void(const ObjectTrie::Record&)>& visit, const std::function<void()>& pause = {});

// The wire form of a question to a peer's trie and its answers (requirement
// L7, protocol 23's bytes; the rounds that carry them are step 3's). `root`
// asks for the summary of the peer's current trie and pins that snapshot
// under its hash; `children` and `records` ask about prefixes of the
// snapshot pinned under `at`. At most trie_question_max prefixes for
// children and trie_records_max for records, each below at most a leaf's
// worth. Decoding throws dannan::net::DecodeError.
enum class TrieQuestionKind : uint8_t { root = 0, children = 1, records = 2 };
// Which of the peer's held tries a question names: the class whose objects it lists. A build that
// knows no CONTROL trie refuses the question, and is surveyed for DATA alone.
enum class TrieName : uint8_t { held_data = 0, held_control = 1 };
inline constexpr size_t trie_question_max = 64;
inline constexpr size_t trie_records_max = 512;
// The most prefixes one question of this kind carries.
constexpr size_t trie_question_limit(TrieQuestionKind kind) noexcept { return kind == TrieQuestionKind::records ? trie_records_max : trie_question_max; }
struct DAGDA_EXPORT TrieQuestion {
  TrieQuestionKind kind = TrieQuestionKind::root;
  TrieName trie = TrieName::held_data;
  Hash256 at{};
  std::vector<ObjectTrie::Prefix> prefixes;
  bool operator==(const TrieQuestion&) const = default;
};
// Throws std::invalid_argument for more prefixes than the kind carries.
DAGDA_EXPORT Bytes encode_trie_question(const TrieQuestion&);
DAGDA_EXPORT TrieQuestion decode_trie_question(std::span<const uint8_t>);
DAGDA_EXPORT Bytes encode_trie_root(const ObjectTrie::Summary&);
DAGDA_EXPORT ObjectTrie::Summary decode_trie_root(std::span<const uint8_t>);
// Only the non-empty slots travel.
DAGDA_EXPORT Bytes encode_trie_children(std::span<const ObjectTrie::Children>);
DAGDA_EXPORT std::vector<ObjectTrie::Children> decode_trie_children(std::span<const uint8_t>);
DAGDA_EXPORT Bytes encode_trie_records(std::span<const std::vector<ObjectTrie::Record>>);
DAGDA_EXPORT std::vector<std::vector<ObjectTrie::Record>> decode_trie_records(std::span<const uint8_t>);

}  // namespace dagda::ledger
