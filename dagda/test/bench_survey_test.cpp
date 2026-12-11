//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// What a survey of everything held would cost (TODO/2026-12-11-repair-unnamed.md): the
// diff of two held tries, and for each difference one lookup in the claims. Recorded,
// never asserted; disabled. The peer's trie answers in process: the bytes are those its
// answers take on the wire, the time has no network in it.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "dagda/ledger/availability.h"
#include "dagda/ledger/object_trie.h"
#include "dagda/ledger/retention.h"
#include "dagda/ledger/trie_diff.h"
#include "dagda/ledger/trie_union.h"
#include "dagda/test/fixtures/ledger.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda::ledger {
namespace {

using Clock = std::chrono::steady_clock;
using contract::RetentionClass;
using test::known_answer_key;
using test::quiet_logger;

double ms_since(Clock::time_point at) { return std::chrono::duration<double, std::milli>(Clock::now() - at).count(); }

// The high-water mark of resident memory since the last reset, in KiB.
void reset_peak() { std::ofstream("/proc/self/clear_refs") << "5"; }
long status_kib(const std::string& name) {
  std::ifstream in("/proc/self/status");
  std::string line;
  while (std::getline(in, line))
    if (line.rfind(name, 0) == 0) return std::strtol(line.c_str() + name.size() + 1, nullptr, 10);
  return 0;
}

// A source that counts the questions and the bytes of its answers, as RemoteTrie batches them.
class Counted final : public TrieSource {
 public:
  explicit Counted(ObjectTrie::Snapshot snapshot) : _source(std::move(snapshot)) {}
  ObjectTrie::Summary root() override {
    const auto out = _source.root();
    ++questions;
    bytes += encode_trie_root(out).size();
    return out;
  }
  std::vector<ObjectTrie::Children> children(std::span<const ObjectTrie::Prefix> p) override {
    auto out = _source.children(p);
    for (size_t at = 0; at < out.size(); at += trie_question_max) {
      ++questions;
      bytes += encode_trie_children(std::span(out).subspan(at, std::min(trie_question_max, out.size() - at))).size();
    }
    return out;
  }
  std::vector<std::vector<ObjectTrie::Record>> records(std::span<const ObjectTrie::Prefix> p) override {
    auto out = _source.records(p);
    for (size_t at = 0; at < out.size(); at += trie_records_max) {
      ++questions;
      bytes += encode_trie_records(std::span(out).subspan(at, std::min(trie_records_max, out.size() - at))).size();
    }
    return out;
  }
  uint64_t questions = 0;
  uint64_t bytes = 0;

 private:
  SnapshotSource _source;
};

std::unique_ptr<ObjectTrie> open_trie(const std::filesystem::path& dir) {
  return std::make_unique<ObjectTrie>(dir, known_answer_key(), ObjectTrie::Options{}, quiet_logger());
}

void fill(const std::filesystem::path& dir, const std::vector<ObjectId>& ids, size_t skip, const Bytes& value) {
  auto trie = open_trie(dir);
  std::vector<ObjectTrie::Change> batch;
  for (size_t i = skip; i < ids.size(); ++i) {
    batch.push_back({ids[i], value});
    if (batch.size() == 10000 || i + 1 == ids.size()) {
      trie->apply(batch);
      batch.clear();
    }
  }
  trie->checkpoint();
}

// Claims made one at a time while a survey runs, as a writer's would be.
struct Claimer {
  explicit Claimer(RetentionStore& store)
      : thread([this, &store] {
          std::mt19937_64 random(99);
          for (uint64_t n = 1; !stop; ++n) {
            ObjectId id;
            for (auto& byte : id.bytes) byte = static_cast<uint8_t>(random());
            const auto at = Clock::now();
            store.retain(RetentionClass::data, id, {origin(), 1000000 + n});
            ms.push_back(ms_since(at));
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
          }
        }) {}
  static dannan::identity::NodeId origin() {
    dannan::identity::NodeId id{};
    id.bytes[0] = 7;
    return id;
  }
  std::string end() {
    stop = true;
    thread.join();
    if (ms.empty()) return "claims=0";
    std::sort(ms.begin(), ms.end());
    char out[128];
    std::snprintf(out, sizeof(out), "claims=%zu claim_p50_ms=%.2f claim_p99_ms=%.2f claim_max_ms=%.2f", ms.size(), ms[ms.size() / 2], ms[ms.size() * 99 / 100],
                  ms.back());
    return out;
  }
  std::atomic<bool> stop{false};
  std::vector<double> ms;
  std::thread thread;
};

TEST(BenchSurvey, DISABLED_EverythingHeld) {
  size_t count = 10000;
  if (const char* text = std::getenv("DAGDA_SURVEY_OBJECTS")) count = std::strtoull(text, nullptr, 10);
  dannan::test::TempDir dir;
  std::mt19937_64 random(18);
  std::vector<ObjectId> ids(count);
  for (auto& id : ids)
    for (auto& byte : id.bytes) byte = static_cast<uint8_t>(random());
  const Bytes held{0, 0, 0, 0, 0, 0, 0, 1};
  retention_format::ObjectState claim;
  claim.adds[Claimer::origin()] = 1;
  fill(dir.path() / "mine", ids, 0, held);
  fill(dir.path() / "same", ids, 0, held);
  fill(dir.path() / "less-one", ids, 1, held);
  fill(dir.path() / "empty", {}, 0, held);
  fill(dir.path() / "claims", ids, 0, retention_format::encode_state(claim));
  {
    RetentionStore store(dir.path() / "state", known_answer_key(), quiet_logger());
    for (size_t at = 0; at < count; at += 10000)
      store.retain_batch(RetentionClass::data, {ids.begin() + static_cast<long>(at), ids.begin() + static_cast<long>(std::min(count, at + 10000))},
                         {Claimer::origin(), 1});
    (void)store.compact_if_needed(1);
  }
  ids.clear();
  ids.shrink_to_fit();

  // Every step opens its tries again, so each starts with nothing cached in the process.
  for (const std::string peer : {"same", "less-one", "empty"})
    for (const std::string lookup : {"none", "live", "snapshot"})
      for (const bool claiming : {false, true}) {
        if (claiming && lookup == "none") continue;
        RetentionStore store(dir.path() / "state", known_answer_key(), quiet_logger());
        const auto mine = open_trie(dir.path() / "mine");
        const auto theirs = open_trie(dir.path() / peer);
        const auto claims = open_trie(dir.path() / "claims");
        const auto frozen = claims->snapshot();
        Counted source(theirs->snapshot());
        std::vector<TrieSource*> sources{&source};
        std::vector<PeerDiff> diffs;
        size_t lookups = 0;
        const contract::IdLookup wanted([&](const ObjectId& id) {
          ++lookups;
          if (lookup == "none") return true;
          if (lookup == "snapshot") return frozen.get(id).has_value();
          return !store.claims(RetentionClass::data, id).adds.empty();
        });
        std::unique_ptr<Claimer> claimer;
        if (claiming) claimer = std::make_unique<Claimer>(store);
        reset_peak();
        const auto before = status_kib("VmRSS:");
        const auto at = Clock::now();
        const auto survey = survey_by_diff(std::make_shared<const TrieUnion>(std::vector{mine->snapshot()}), {}, wanted, sources, diffs, {}, {});
        const auto ms = ms_since(at);
        const auto peak = status_kib("VmHWM:");
        std::string waits;
        if (claimer) {
          // A short survey ends before a claim is made: the claims go on for a second, which is then the figure without one.
          if (ms < 1000) std::this_thread::sleep_for(std::chrono::seconds(1));
          waits = claimer->end();
        }
        std::printf(
            "BENCH survey objects=%zu peer=%s lookup=%s ms=%.1f lacks=%zu lookups=%zu rounds=%zu questions=%llu reply_bytes=%llu rss_before_kib=%ld "
            "peak_kib=%ld %s\n",
            count, peer.c_str(), lookup.c_str(), ms, diffs[0].lacks.size(), lookups, survey.rounds, static_cast<unsigned long long>(source.questions),
            static_cast<unsigned long long>(source.bytes), before, peak, waits.c_str());
        std::fflush(stdout);
        EXPECT_EQ(survey.peers_failed, 0u) << diffs[0].why;
      }
}

}  // namespace
}  // namespace dagda::ledger
