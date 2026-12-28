//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// What a survey of everything held costs, DATA and CONTROL, and what asking of each object
// whether it counts adds as it is sent (TODO/2026-12-11-repair-unnamed.md). Recorded, never
// asserted, so disabled: run with --gtest_also_run_disabled_tests
// --gtest_filter='BenchSurvey.*' and DAGDA_SURVEY_OBJECTS=<n>. The survey is the node's own,
// over a real connection between two nodes in one process; only what the two hold is made
// up, as tries with no objects behind them.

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

#include "dagda/ledger/held_ledger.h"
#include "dagda/ledger/object_trie.h"
#include "dagda/ledger/retention.h"
#include "dagda/ledger/trie_diff.h"
#include "dagda/ledger/trie_union.h"
#include "dagda/store/availability.h"
#include "dagda/store/messages.h"
#include "dagda/test/fixtures/cluster.h"
#include "dagda/test/fixtures/ledger.h"
#include "dagda/test/fixtures/root.h"
#include "dannan/test/fixtures/temp_dir.h"

namespace dagda {
namespace {

using Clock = std::chrono::steady_clock;
using contract::RetentionClass;
using dannan::net::Handled;
using ledger::ObjectTrie;
using ledger::TrieUnion;
using store::Bytes;
using store::ObjectId;

double ms_since(Clock::time_point at) { return std::chrono::duration<double, std::milli>(Clock::now() - at).count(); }

// The high-water mark of resident memory since the last reset, in KiB. Linux only; zero elsewhere.
void reset_peak() { std::ofstream("/proc/self/clear_refs") << "5"; }
long status_kib(const std::string& name) {
  std::ifstream in("/proc/self/status");
  std::string line;
  while (std::getline(in, line))
    if (line.rfind(name, 0) == 0) return std::strtol(line.c_str() + name.size(), nullptr, 10);
  return 0;
}

// Holds what its trie says, of either class, and no inventory names any of it.
class HeldAlone final : public contract::ObjectLedger {
 public:
  explicit HeldAlone(std::shared_ptr<const TrieUnion> trie) : _trie(std::move(trie)) {}
  dannan::sched::Page<ObjectId, ObjectId> claimed(RetentionClass, dannan::sched::Cursor<ObjectId>, dannan::sched::Budget&) const override { return {}; }
  bool held(RetentionClass, const ObjectId& id) const override { return _trie->get(id).has_value(); }
  contract::HeldView held_view(RetentionClass) const override {
    return {{_trie->root_hash(), 0, true}, [trie = _trie](const ObjectId& id) { return trie->get(id).has_value(); }, _trie};
  }
  InventoryHandle inventory() const override { return nullptr; }
  ReleaseHandle release() const override { return nullptr; }
  void publish(InventoryHandle) override {}
  bool publish(contract::ReleaseBuild) override { return false; }
  bool retained(RetentionClass, const ObjectId&) const override { return false; }
  size_t release_unreferenced(RetentionClass, const contract::ReleaseHorizon&, size_t) override { return 0; }
  size_t prune_unclaimed(RetentionClass, size_t) override { return 0; }
  bool compact_if_needed(size_t) override { return false; }

 private:
  const std::shared_ptr<const TrieUnion> _trie;
};

dannan::identity::NodeId origin() {
  dannan::identity::NodeId id{};
  id.bytes[0] = 7;
  return id;
}

// Claims made one at a time, as a writer's would be.
class Claimer {
 public:
  explicit Claimer(ledger::RetentionStore& claims)
      : _thread([this, &claims] {
          std::mt19937_64 random(99);
          for (uint64_t n = 1; !_stop; ++n) {
            const auto id = test::id_of(random);
            const auto at = Clock::now();
            claims.retain(RetentionClass::data, id, {origin(), 1000000 + n});
            _ms.push_back(ms_since(at));
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
          }
        }) {}
  ~Claimer() {
    _stop = true;
    if (_thread.joinable()) _thread.join();
  }
  std::string end() {
    _stop = true;
    _thread.join();
    if (_ms.empty()) return "claims=0";
    std::sort(_ms.begin(), _ms.end());
    char out[128];
    std::snprintf(out, sizeof(out), "claims=%zu claim_p50_ms=%.2f claim_p99_ms=%.2f claim_max_ms=%.2f", _ms.size(), _ms[_ms.size() / 2],
                  _ms[_ms.size() * 99 / 100], _ms.back());
    return out;
  }

 private:
  std::atomic<bool> _stop{false};
  std::vector<double> _ms;
  std::thread _thread;
};

TEST(BenchSurvey, DISABLED_EverythingHeld) {
  size_t count = 10000;
  if (const char* text = std::getenv("DAGDA_SURVEY_OBJECTS")) count = std::strtoull(text, nullptr, 10);
  ASSERT_GT(count, 1u);
  dannan::test::TempDir dir;
  test::TestPorts ports;
  std::mt19937_64 random(18);
  std::vector<ObjectId> ids(count);
  for (auto& id : ids) id = test::id_of(random);
  const Bytes held = ledger::HeldLedger::value_of({});

  const auto open = [&](const std::string& name) {
    return std::make_unique<ObjectTrie>(dir.path() / name, test::known_answer_key(), ObjectTrie::Options{}, test::quiet_logger(), ports.files());
  };
  const auto fill = [&](const std::string& name, size_t from) {
    auto trie = open(name);
    std::vector<ObjectTrie::Change> batch;
    for (size_t i = from; i < count; ++i) {
      batch.push_back({ids[i], held});
      if (batch.size() < 10000 && i + 1 < count) continue;
      trie->apply(batch);
      batch.clear();
    }
    trie->checkpoint();
  };
  fill("mine", 0);
  fill("same", 0);
  fill("less-one", 1);
  fill("nothing", count);
  {
    ledger::RetentionStore claims(dir.path() / "claims", test::known_answer_key(), test::quiet_logger(), ports.files());
    for (size_t at = 0; at < count; at += 10000) {
      const std::vector<ObjectId> some(ids.begin() + static_cast<long>(at), ids.begin() + static_cast<long>(std::min(count, at + 10000)));
      for (const auto object_class : {RetentionClass::data, RetentionClass::control}) claims.retain_batch(object_class, some, {origin(), 1});
    }
    (void)claims.compact_if_needed(1);
  }
  ids.clear();
  ids.shrink_to_fit();

  test::Cluster cluster(std::chrono::hours(24));
  auto& a = cluster.add("a", {});
  auto& b = cluster.add("b", {});
  dannan::contract::Mutex mutex;
  std::shared_ptr<const TrieUnion> theirs;
  std::atomic<uint64_t> questions{0};
  std::atomic<uint64_t> bytes{0};
  // The peer's own answers (StorageServer::answer_trie), over the trie of the step.
  b.interpose([&](dannan::net::MessageType type, const dannan::membership::NodeRecord&, const dannan::net::Message& request) -> std::optional<Handled> {
    if (type != store::message::trie_diff) return std::nullopt;
    std::shared_ptr<const TrieUnion> trie;
    {
      dannan::contract::Lock lock(mutex);
      trie = theirs;
    }
    if (!trie) return std::nullopt;
    const auto question = ledger::decode_trie_question(request.payload);
    Bytes out;
    switch (question.kind) {
      case ledger::TrieQuestionKind::root:
        out = ledger::encode_trie_root(trie->root());
        break;
      case ledger::TrieQuestionKind::children:
        out = ledger::encode_trie_children(trie->children(question.prefixes));
        break;
      case ledger::TrieQuestionKind::records:
        out = ledger::encode_trie_records(trie->records(question.prefixes, ObjectTrie::leaf_max));
        break;
    }
    ++questions;
    bytes += out.size();
    return Handled::processed({store::message::trie_diff_reply, std::move(out), {}});
  });
  cluster.start_all();
  ASSERT_TRUE(cluster.converged());

  // Every step opens its tries again, so each starts with nothing cached in the process.
  for (const auto object_class : {RetentionClass::data, RetentionClass::control})
    for (const std::string peer : {"same", "less-one", "nothing"}) {
      const char* named = object_class == RetentionClass::data ? "data" : "control";
      ledger::RetentionStore claims(dir.path() / "claims", test::known_answer_key(), test::quiet_logger(), ports.files());
      const auto mine = open("mine");
      const auto other = open(peer);
      HeldAlone alone(std::make_shared<const TrieUnion>(std::vector{mine->snapshot()}));
      {
        dannan::contract::Lock lock(mutex);
        theirs = std::make_shared<const TrieUnion>(std::vector{other->snapshot()});
      }
      questions = 0;
      bytes = 0;
      store::AvailabilityOptions options;
      options.replication = 2;
      store::AvailabilityService survey(a.context(), alone, {}, options,
                                        {[] { return true; }, [&](const ObjectId& id) { return claims.released(object_class, id); }}, object_class);
      reset_peak();
      const auto before = status_kib("VmRSS:");
      auto at = Clock::now();
      ASSERT_TRUE(survey.refresh());
      const auto ms = ms_since(at);
      const auto peak = status_kib("VmHWM:");
      ASSERT_EQ(survey.snapshot()->survey.peers_failed, 0u);
      const auto lacks = survey.peer_lacks()->lacks.at(b.id());
      std::printf(
          "BENCH survey class=%s objects=%zu peer=%s ms=%.1f lacks=%zu list_kib=%zu rounds=%zu questions=%llu reply_bytes=%llu rss_before_kib=%ld "
          "peak_kib=%ld\n",
          named, count, peer.c_str(), ms, lacks->size(), lacks->capacity() * sizeof(ObjectId) / 1024, survey.snapshot()->survey.rounds,
          static_cast<unsigned long long>(questions.load()), static_cast<unsigned long long>(bytes.load()), before, peak);
      std::fflush(stdout);
      EXPECT_EQ(lacks->size(), peer == "same" ? 0u : peer == "less-one" ? 1u : count);

      // As push_control asks it of each object on the list, a claim being made beside it or not.
      const auto counts = survey.unnamed();
      ASSERT_TRUE(counts);
      for (const bool claiming : {false, true}) {
        std::unique_ptr<Claimer> claimer;
        if (claiming) claimer = std::make_unique<Claimer>(claims);
        size_t kept = 0;
        at = Clock::now();
        for (const auto& id : *lacks) kept += counts(id) ? 1 : 0;
        const auto asked_ms = ms_since(at);
        std::string waits;
        if (claimer) {
          // A short walk ends before a claim is made: the claims go on for a second, which is then the figure without one.
          if (asked_ms < 1000) std::this_thread::sleep_for(std::chrono::seconds(1));
          waits = claimer->end();
        }
        std::printf("BENCH counts class=%s objects=%zu peer=%s asked=%zu ms=%.1f %s\n", named, count, peer.c_str(), lacks->size(), asked_ms, waits.c_str());
        std::fflush(stdout);
        EXPECT_EQ(kept, lacks->size());
      }
      dannan::contract::Lock lock(mutex);
      theirs.reset();
    }
}

}  // namespace
}  // namespace dagda
