//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Damage in a journal told from a crash's tear (TODO/2026-12-11-journal-damage.md): a tear is cut, what was
// acknowledged is never cut, and what can be made again is made again.

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "dagda/heads/node_pack.h"
#include "dagda/ledger/held_ledger.h"
#include "dagda/ledger/object_trie.h"
#include "dagda/ledger/owed_copies.h"
#include "dagda/ledger/reference_counts.h"
#include "dagda/ledger/retention.h"
#include "dagda/ledger/sealed_journal.h"
#include "dagda/test/fixtures/ledger.h"
#include "dannan/net/codec.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::ledger {
namespace {

using test::id_of;
using test::key_of;
using test::quiet_logger;

constexpr std::array<uint8_t, 8> trie_journal_aad{'M', 'A', 'C', 'H', 'L', 'J', '0', '1'};
constexpr uint64_t header = 32;
constexpr size_t frames = 5;

Bytes file_bytes(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return Bytes{std::istreambuf_iterator<char>(in), {}};
}

void write_file(const std::filesystem::path& path, const Bytes& bytes) {
  std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

uint32_t length_at(const Bytes& bytes, uint64_t at) {
  return (uint32_t{bytes[at]} << 24U) | (uint32_t{bytes[at + 1]} << 16U) | (uint32_t{bytes[at + 2]} << 8U) | uint32_t{bytes[at + 3]};
}

void set_length(Bytes& bytes, uint64_t at, uint32_t length) {
  for (unsigned i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(length >> (24U - 8U * i));
}

std::vector<uint64_t> frame_offsets(const Bytes& bytes) {
  std::vector<uint64_t> out;
  for (uint64_t at = 0; at + header <= bytes.size(); at += header + length_at(bytes, at)) out.push_back(at);
  return out;
}

// `bytes` with the first `count` bytes of the frame at `at` before it, as a disk that filled left them.
Bytes with_a_part(const Bytes& bytes, uint64_t at, uint64_t count) {
  Bytes out(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(at + count));
  out.insert(out.end(), bytes.begin() + static_cast<std::ptrdiff_t>(at), bytes.end());
  return out;
}

ObjectId numbered(uint8_t n) {
  ObjectId out{};
  out.bytes[0] = n;
  return out;
}

// An owner of a journal whose frames nobody else holds: written with one record to a frame, and opened to say how many
// of them, from the first on, it has.
struct Owner {
  const char* name;
  const char* journal;
  std::function<void(const std::filesystem::path&)> write;
  std::function<size_t(const std::filesystem::path&)> open;
};

const contract::NodeId writer{{1, 2, 3}};

std::vector<Owner> owners() {
  const auto data = contract::RetentionClass::data;
  const auto node = [](uint8_t n) { return Bytes(40, n); };
  const Bytes space{'s'};
  return {
      {"claims", "retention/claims.log",
       [data](const auto& dir) {
         RetentionStore claims(dir, key_of(8), quiet_logger());
         for (uint8_t n = 1; n <= frames; ++n) claims.retain(data, numbered(n), {writer, n});
       },
       [data](const auto& dir) {
         const RetentionStore claims(dir, key_of(8), quiet_logger());
         uint8_t held = 0;
         while (claims.retained(data, numbered(static_cast<uint8_t>(held + 1)))) ++held;
         EXPECT_EQ(claims.claim_objects(data), held);
         return size_t{held};
       }},
      {"trie", "journal.log",
       [](const auto& dir) {
         ObjectTrie trie(dir, key_of(9), test::small_options(), quiet_logger());
         for (uint8_t n = 1; n <= frames; ++n) trie.apply(std::vector<ObjectTrie::Change>{{numbered(n), Bytes{n}}});
       },
       [](const auto& dir) {
         const ObjectTrie trie(dir, key_of(9), test::small_options(), quiet_logger());
         uint8_t held = 0;
         while (trie.get(numbered(static_cast<uint8_t>(held + 1)))) ++held;
         EXPECT_EQ(trie.size(), held);
         return size_t{held};
       }},
      {"pack", "nodes.pack",
       [node, space](const auto& dir) {
         heads::NodePack pack(dir, key_of(10), space, quiet_logger());
         for (uint8_t n = 1; n <= frames; ++n) (void)pack.put(node(n));
       },
       [node, space](const auto& dir) {
         const heads::NodePack pack(dir, key_of(10), space, quiet_logger());
         uint8_t held = 0;
         while (held < frames && pack.get(store::object_id(node(static_cast<uint8_t>(held + 1)))) == node(static_cast<uint8_t>(held + 1))) ++held;
         EXPECT_EQ(pack.nodes(), held);
         return size_t{held};
       }},
  };
}

struct Bed {
  explicit Bed(const Owner& of) : owner(of), path(dir.path() / of.journal) {
    owner.write(dir.path());
    whole = file_bytes(path);
    at = frame_offsets(whole);
  }
  void expect_refused(const Bytes& damaged) const {
    write_file(path, damaged);
    EXPECT_THROW((void)owner.open(dir.path()), std::runtime_error);
    EXPECT_EQ(file_bytes(path), damaged) << "a refused journal was changed";
  }
  void expect_held(const Bytes& contents, size_t held) const {
    write_file(path, contents);
    EXPECT_NO_THROW(EXPECT_EQ(owner.open(dir.path()), held));
  }
  dannan::test::TempDir dir;
  const Owner& owner;
  const std::filesystem::path path;
  Bytes whole;
  std::vector<uint64_t> at;
};

// The counts first, as they can delete: at their old root with a change lost they are too low, and an object still
// named would be let go. Damaged, they stand at no root and empty, after that open and the next, until counted again.
TEST(LedgerJournalDamage, DamagedReferenceCountsStandAtNoRoot) {
  for (const auto* trie : {"extents", "nodes"}) {
    SCOPED_TRACE(trie);
    dannan::test::TempDir dir;
    std::mt19937_64 random(41);
    const auto a = id_of(random);
    const auto b = id_of(random);
    const auto root = id_of(random);
    const auto path = dir.path() / "referenced";
    const auto journal = path / trie / "journal.log";
    {
      ReferenceCounts counts(path, key_of(19), 1 << 20, quiet_logger());
      counts.reset(id_of(random), {a}, {a}, {1, 1});
      EXPECT_TRUE(counts.change(id_of(random), {b}, {}, {b}, {}, {2, 2}));
      EXPECT_TRUE(counts.change(root, {a}, {}, {a}, {}, {3, 3}));
    }
    auto bytes = file_bytes(journal);
    ASSERT_EQ(frame_offsets(bytes).size(), 2u);
    bytes[header] ^= 1;
    write_file(journal, bytes);

    const auto sink = std::make_shared<test::RecordingSink>();
    {
      const ReferenceCounts counts(path, key_of(19), 1 << 20, test::logger_into(sink));
      EXPECT_FALSE(counts.root());
    }
    EXPECT_EQ(sink->count(dannan::status::LogLevel::warn, "counted again from the start"), 1u) << sink->text();
    EXPECT_FALSE(std::filesystem::exists(path / "state"));
    ReferenceCounts again(path, key_of(19), 1 << 20, quiet_logger());
    EXPECT_FALSE(again.root());
    again.reset(root, {a, a, b}, {a, a, b}, {3, 3});
    const ReferenceCounts counted(path, key_of(19), 1 << 20, quiet_logger());
    EXPECT_EQ(counted.root(), std::optional(root));
    const auto views = counted.views();
    const auto held = (std::string(trie) == "extents" ? views.extents : views.nodes).get(a);
    ASSERT_TRUE(held);
    dannan::net::Reader reader(*held);
    EXPECT_EQ(reader.u64(), 2u);
  }
}

// The owner's mark is on the disk before the trie is emptied, so a stop between the two loses nothing unsaid.
TEST(LedgerJournalDamage, AStopBeforeATrieIsEmptiedLeavesItAsItWas) {
  const auto all = owners();
  const Bed bed(all[1]);
  auto damaged = bed.whole;
  damaged[header] ^= 1;
  write_file(bed.path, damaged);
  auto options = test::small_options();
  options.before_emptied = [] { throw std::runtime_error("stopped here"); };
  EXPECT_THROW(ObjectTrie(bed.dir.path(), key_of(9), options, quiet_logger()), std::runtime_error);
  EXPECT_EQ(file_bytes(bed.path), damaged);
}

// What the disk holds is read again from the disk: a damaged record answers nothing until it is seeded.
TEST(LedgerJournalDamage, ADamagedHeldLedgerIsSeededAgain) {
  dannan::test::TempDir dir;
  const auto journal = dir.path() / "journal.log";
  {
    HeldLedger held(dir.path(), key_of(16), test::small_options(), quiet_logger());
    held.seed([] { return std::vector<ObjectId>{numbered(1)}; });
    for (uint8_t n = 2; n <= 4; ++n) {
      held.record(numbered(n), true);
      held.flush();
    }
  }
  auto bytes = file_bytes(journal);
  ASSERT_EQ(frame_offsets(bytes).size(), 3u);
  bytes[header] ^= 1;
  write_file(journal, bytes);
  const auto sink = std::make_shared<test::RecordingSink>();
  {
    const HeldLedger held(dir.path(), key_of(16), test::small_options(), test::logger_into(sink));
    EXPECT_FALSE(held.seeded());
    EXPECT_EQ(held.held(numbered(1)), std::nullopt);
  }
  EXPECT_EQ(sink->count(dannan::status::LogLevel::warn, "made again from the start"), 1u) << sink->text();
  HeldLedger again(dir.path(), key_of(16), test::small_options(), quiet_logger());
  EXPECT_FALSE(again.seeded());
  again.seed([] { return std::vector<ObjectId>{numbered(1), numbered(2), numbered(3), numbered(4)}; });
  EXPECT_EQ(again.size(), 4u);
  EXPECT_EQ(again.held(numbered(4)), std::optional(true));
}

// Each part of a frame, in the first, a middle and the last but one: what follows was acknowledged, so the open refuses
// and the file keeps every byte.
TEST(LedgerJournalDamage, DamageBeforeAWholeFrameIsRefused) {
  for (const auto& owner : owners()) {
    const Bed bed(owner);
    ASSERT_EQ(bed.at.size(), frames);
    for (const size_t frame : {size_t{0}, size_t{2}, frames - 2}) {
      const auto at = bed.at[frame];
      for (const uint64_t within : {uint64_t{4}, uint64_t{16}, header}) {
        SCOPED_TRACE(std::string(owner.name) + " frame " + std::to_string(frame) + " byte " + std::to_string(within));
        auto damaged = bed.whole;
        damaged[at + within] ^= 1;
        bed.expect_refused(damaged);
      }
      for (const uint32_t length : {uint32_t{0}, length_at(bed.whole, at) - 1, uint32_t{0x80000000}}) {
        SCOPED_TRACE(std::string(owner.name) + " frame " + std::to_string(frame) + " length " + std::to_string(length));
        auto damaged = bed.whole;
        set_length(damaged, at, length);
        bed.expect_refused(damaged);
      }
    }
    bed.expect_held(bed.whole, frames);
  }
}

// The same in the last frame is what a crash leaves, however much of it came to the disk.
TEST(LedgerJournalDamage, ATornLastFrameIsCutAndTheRestHeld) {
  for (const auto& owner : owners()) {
    const Bed bed(owner);
    const auto last = bed.at.back();
    for (auto size = last + 1; size < bed.whole.size(); ++size) {
      SCOPED_TRACE(std::string(owner.name) + " cut at " + std::to_string(size));
      bed.expect_held(Bytes(bed.whole.begin(), bed.whole.begin() + static_cast<std::ptrdiff_t>(size)), frames - 1);
      EXPECT_EQ(std::filesystem::file_size(bed.path), last);
    }
    for (const uint64_t from : {uint64_t{0}, uint64_t{4}, header}) {
      SCOPED_TRACE(std::string(owner.name) + " zeros from " + std::to_string(from));
      auto torn = bed.whole;
      std::fill(torn.begin() + static_cast<std::ptrdiff_t>(last + from), torn.end(), uint8_t{0});
      bed.expect_held(torn, frames - 1);
      EXPECT_EQ(std::filesystem::file_size(bed.path), last);
    }
  }
}

// A disk that filled under 0.8.4 or before left part of a frame with whole ones behind it. They are read, none is cut,
// and the next open says so again.
TEST(LedgerJournalDamage, APartLeftByAFullDiskIsGonePast) {
  for (const auto& owner : owners()) {
    const Bed bed(owner);
    for (const size_t frame : {size_t{0}, size_t{2}, frames - 1}) {
      for (const uint64_t part : {uint64_t{1}, uint64_t{10}, uint64_t{35}}) {
        SCOPED_TRACE(std::string(owner.name) + " frame " + std::to_string(frame) + " part " + std::to_string(part));
        const auto left = with_a_part(bed.whole, bed.at[frame], part);
        bed.expect_held(left, frames);
        EXPECT_EQ(file_bytes(bed.path), left);
        EXPECT_NO_THROW(EXPECT_EQ(owner.open(bed.dir.path()), frames));
      }
    }
  }
}

// What is appended behind a part that was gone past is there at the next open, and the counts that stand on a change
// behind one keep their root.
TEST(LedgerJournalDamage, CountsBehindAPartKeepTheirRoot) {
  dannan::test::TempDir dir;
  std::mt19937_64 random(43);
  const auto a = id_of(random);
  const auto root = id_of(random);
  const auto next = id_of(random);
  const auto path = dir.path() / "referenced";
  const auto journal = path / "extents" / "journal.log";
  {
    ReferenceCounts counts(path, key_of(19), 1 << 20, quiet_logger());
    counts.reset(id_of(random), {a}, {}, {1, 1});
    EXPECT_TRUE(counts.change(root, {a}, {}, {}, {}, {2, 2}));
  }
  const auto left = with_a_part(file_bytes(journal), 0, 40);
  write_file(journal, left);
  {
    ReferenceCounts counts(path, key_of(19), 1 << 20, quiet_logger());
    EXPECT_EQ(counts.root(), std::optional(root));
    EXPECT_TRUE(counts.change(next, {a}, {}, {}, {}, {3, 3}));
  }
  const ReferenceCounts counts(path, key_of(19), 1 << 20, quiet_logger());
  EXPECT_EQ(counts.root(), std::optional(next));
  const auto held = counts.views().extents.get(a);
  ASSERT_TRUE(held);
  dannan::net::Reader reader(*held);
  EXPECT_EQ(reader.u64(), 3u);
}

// A length too long, and within the limit, runs over the next frame: the gap gives the true one, and the frame is
// read. The pack reads its nodes back by offset, where the damaged length still stands, so it refuses.
TEST(LedgerJournalDamage, AFrameWhoseLengthAloneIsDamagedIsRead) {
  for (const auto& owner : owners()) {
    const Bed bed(owner);
    for (const size_t frame : {size_t{0}, size_t{2}, frames - 2}) {
      SCOPED_TRACE(std::string(owner.name) + " frame " + std::to_string(frame));
      auto damaged = bed.whole;
      set_length(damaged, bed.at[frame], length_at(bed.whole, bed.at[frame]) + 40);
      if (std::string(owner.name) == "pack")
        bed.expect_refused(damaged);
      else
        bed.expect_held(damaged, frames);
    }
  }
}

// A journal with nothing saved beside it, opened under another key, is another's and not torn: it was cut to nothing.
TEST(LedgerJournalDamage, AJournalUnderAnotherKeyIsLeftAlone) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  {
    SealedJournal journal(path, key_of(1), trie_journal_aad, 1U << 20, quiet_logger());
    for (uint8_t n = 0; n < 3; ++n) journal.append(Bytes(8, n));
  }
  const auto before = file_bytes(path);
  SealedJournal other(path, key_of(2), trie_journal_aad, 1U << 20, quiet_logger());
  EXPECT_THROW((void)other.replay([](std::span<const uint8_t>) {}, 1U << 20, "test journal"), SealedJournal::Refused);
  EXPECT_EQ(file_bytes(path), before);
}

// A frame that opens was written whole: of a version this one does not know, it is refused, last or not.
TEST(LedgerJournalDamage, ATriesFrameOfAnotherVersionIsRefused) {
  const auto all = owners();
  const Bed bed(all[1]);
  {
    SealedJournal journal(bed.path, key_of(9), trie_journal_aad, 1U << 20, quiet_logger());
    (void)journal.replay([](std::span<const uint8_t>) {}, 1U << 20, "test journal");
    journal.append(Bytes{99, 0, 0, 0, 0});
  }
  bed.expect_refused(file_bytes(bed.path));
}

// A saved node that does not open is the trie's damage, and not the end of the journal whose change goes through it.
TEST(LedgerJournalDamage, ADamagedNodeNeverCutsTheJournal) {
  dannan::test::TempDir dir;
  constexpr int saved = 600;
  const auto id = [](int n) {
    auto out = numbered(static_cast<uint8_t>(n % 256));
    out.bytes[1] = static_cast<uint8_t>(n / 256);
    return out;
  };
  {
    ObjectTrie trie(dir.path(), key_of(9), test::small_options(), quiet_logger());
    for (int n = 0; n < saved; ++n) trie.apply(std::vector<ObjectTrie::Change>{{id(n), Bytes{1}}});
    trie.checkpoint();
    for (int n = 0; n < saved; n += 100) trie.apply(std::vector<ObjectTrie::Change>{{id(n), Bytes{2}}});
  }
  std::filesystem::path nodes;
  for (const auto& entry : std::filesystem::directory_iterator(dir.path()))
    if (entry.path().filename().string().starts_with("nodes-")) nodes = entry.path();
  ASSERT_FALSE(nodes.empty());
  const auto journal = dir.path() / "journal.log";
  const auto before = file_bytes(journal);
  const auto good = file_bytes(nodes);
  int refused_in_the_replay = 0;
  for (const auto at : frame_offsets(good)) {
    auto damaged = good;
    damaged[at + header] ^= 1;
    write_file(nodes, damaged);
    try {
      const ObjectTrie trie(dir.path(), key_of(9), test::small_options(), quiet_logger());
    } catch (const SealedJournal::Refused&) {
      ++refused_in_the_replay;
    } catch (const std::runtime_error&) {
      // The root's own node, read before the journal.
    }
    const auto after = file_bytes(journal);
    EXPECT_EQ(after, before) << "the node at " << at << " cut the journal";
    if (after != before) write_file(journal, before);
  }
  EXPECT_GT(refused_in_the_replay, 0);
  write_file(nodes, good);
  const ObjectTrie trie(dir.path(), key_of(9), test::small_options(), quiet_logger());
  for (int n = 0; n < saved; n += 100) EXPECT_EQ(trie.get(id(n)), Bytes{2}) << n;
}

// Debts written together share one sync, so a crash can leave a later one whole and an earlier one not: the node
// opens, and what stands before the damage is owed.
TEST(LedgerJournalDamage, DebtsTornInTheMiddleOfABatchLetTheNodeOpen) {
  for (const size_t frame : {size_t{0}, size_t{1}}) {
    SCOPED_TRACE(frame);
    dannan::test::TempDir dir;
    const auto path = dir.path() / "owed-copies.bin";
    {
      OwedCopies owed(path, key_of(10), quiet_logger());
      std::vector<ControlDebt> debts(3);
      for (uint8_t n = 0; n < 3; ++n) {
        debts[n].id = numbered(static_cast<uint8_t>(n + 1));
        debts[n].kind = ControlDebt::Kind::claim;
        debts[n].dot = {writer, static_cast<uint64_t>(n + 1)};
        debts[n].sought = 2;
      }
      ASSERT_EQ(owed.owe_control(debts), 3u);
    }
    auto bytes = file_bytes(path);
    const auto at = frame_offsets(bytes);
    ASSERT_EQ(at.size(), 3u);
    // Its data did not come to the disk; its length did.
    std::fill(bytes.begin() + static_cast<std::ptrdiff_t>(at[frame] + 4), bytes.begin() + static_cast<std::ptrdiff_t>(at[frame + 1]), uint8_t{0});
    write_file(path, bytes);
    const auto sink = std::make_shared<test::RecordingSink>();
    std::unique_ptr<OwedCopies> owed;
    ASSERT_NO_THROW(owed = std::make_unique<OwedCopies>(path, key_of(10), test::logger_into(sink)));
    EXPECT_EQ(owed->control_size(), frame);
    EXPECT_TRUE(test::saw(*sink, dannan::status::LogLevel::warn, "owed copies recovered")) << sink->text();
  }
}

// The migration's rewrite under another key loses nothing that replay would have read.
TEST(LedgerJournalDamage, ARekeyKeepsWhatReplayWouldReadAndRefusesWhatItWouldRefuse) {
  dannan::test::TempDir dir;
  const auto path = dir.path() / "journal.log";
  {
    SealedJournal journal(path, key_of(1), trie_journal_aad, 1U << 20, quiet_logger());
    for (uint8_t n = 0; n < 4; ++n) journal.append(Bytes(8, n));
  }
  const auto whole = file_bytes(path);
  const auto at = frame_offsets(whole);
  auto damaged = whole;
  damaged[at[1] + header] ^= 1;
  write_file(path, damaged);
  EXPECT_THROW((void)SealedJournal::rekey(path, *key_of(1), *key_of(2), trie_journal_aad, 1U << 20), std::runtime_error);
  EXPECT_EQ(file_bytes(path), damaged);

  const auto left = with_a_part(whole, at[2], 35);
  write_file(path, left);
  EXPECT_EQ(SealedJournal::rekey(path, *key_of(1), *key_of(2), trie_journal_aad, 1U << 20).frames, 4u);
  EXPECT_EQ(std::filesystem::file_size(path), left.size());
  SealedJournal journal(path, key_of(2), trie_journal_aad, 1U << 20, quiet_logger());
  EXPECT_EQ(journal.replay([](std::span<const uint8_t>) {}, 1U << 20, "test journal"), 4u);
}

}  // namespace
}  // namespace dagda::ledger
