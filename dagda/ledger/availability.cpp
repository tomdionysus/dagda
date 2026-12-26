//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/ledger/availability.h"

#include <algorithm>
#include <exception>
#include <iterator>

namespace dagda::ledger {
namespace {

void sort_unique(std::vector<ObjectId>& ids) {
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
}

// A source that remembers the root it answered with.
class Recorded final : public TrieSource {
 public:
  explicit Recorded(TrieSource& source) : _source(source) {}
  ObjectTrie::Summary root() override {
    const auto summary = _source.root();
    _root = summary.hash;
    return summary;
  }
  std::vector<ObjectTrie::Children> children(std::span<const ObjectTrie::Prefix> p) override { return _source.children(p); }
  std::vector<std::vector<ObjectTrie::Record>> records(std::span<const ObjectTrie::Prefix> p) override { return _source.records(p); }
  const Hash256& root_hash() const noexcept { return _root; }

 private:
  TrieSource& _source;
  Hash256 _root{};
};

using PeerLists = std::map<dannan::identity::NodeId, std::shared_ptr<const std::vector<ObjectId>>>;

// Calls `each` with how many of the lists name an id, once for each id named: a merge of the
// sorted lists, so nothing is kept per object.
void each_count(const PeerLists& lists, const std::function<void()>& pause, const std::function<void(size_t)>& each) {
  using Span = std::span<const ObjectId>;
  std::vector<Span> heads;
  for (const auto& [peer, ids] : lists)
    if (ids && !ids->empty()) heads.emplace_back(*ids);
  const auto later = [](const Span& a, const Span& b) { return b.front() < a.front(); };
  std::make_heap(heads.begin(), heads.end(), later);
  for (size_t seen = 0; !heads.empty(); ++seen) {
    if (pause && seen % 4096 == 0) pause();
    const ObjectId id = heads.front().front();
    size_t count = 0;
    while (!heads.empty() && heads.front().front() == id) {
      std::pop_heap(heads.begin(), heads.end(), later);
      ++count;
      heads.back() = heads.back().subspan(1);
      if (heads.back().empty())
        heads.pop_back();
      else
        std::push_heap(heads.begin(), heads.end(), later);
    }
    each(count);
  }
}

}  // namespace

CopyCount count_copies(size_t objects, const PeerLacks& lacks, const PeerHolds& holds, size_t hosts, size_t replication, const std::function<void()>& pause) {
  CopyCount out;
  out.objects = objects;
  const size_t wanted = std::min(replication, hosts + 1);
  if (wanted < 2) return out;
  const auto note = [&](size_t copies) {
    out.below += copies < wanted ? 1 : 0;
    out.last_copy += copies == 1 ? 1 : 0;
  };
  // Held here: this copy, and every peer's but those that lack it.
  each_count(lacks.lacks, pause, [&](size_t lacking) { note(1 + hosts - std::min(hosts, lacking)); });
  // Lacking here: the peers that hold it, and those that could not say.
  const size_t silent = hosts - std::min(hosts, holds.holds.size());
  each_count(holds.holds, pause, [&](size_t holding) { note(holding + silent); });
  return out;
}

CopyCount count_copies(size_t objects, const PeerLacks& lacks, const PeerHolds& holds, size_t hosts, const std::function<size_t(const ObjectId&)>& wanted,
                       const std::function<void()>& pause) {
  return count_copies(objects, lacks, holds, hosts, wanted(ObjectId{}), pause);
}

HeldClasses PeerHolds::classes_of(const ObjectId&) const { return {.unknown = false, .stored_kind = true, .names = {}}; }

std::vector<ObjectClasses> joined_classes(std::span<const PeerDiff>) { return {}; }

bool AvailabilitySurvey::is_unavailable(const ObjectId& id) const { return std::binary_search(unavailable.begin(), unavailable.end(), id); }

bool AvailabilitySurvey::is_unknown(const ObjectId& id) const { return std::binary_search(unknown.begin(), unknown.end(), id); }

void keep_unavailable(AvailabilitySurvey& next, const AvailabilitySurvey& last, const HeldFn& held) {
  std::vector<ObjectId> kept;
  std::copy_if(last.unavailable.begin(), last.unavailable.end(), std::back_inserter(kept), [&](const ObjectId& id) { return !held(id); });
  std::vector<ObjectId> unavailable;
  std::set_union(next.unavailable.begin(), next.unavailable.end(), kept.begin(), kept.end(), std::back_inserter(unavailable));
  std::vector<ObjectId> unknown;
  std::set_difference(next.unknown.begin(), next.unknown.end(), unavailable.begin(), unavailable.end(), std::back_inserter(unknown));
  next.unavailable = std::move(unavailable);
  next.unknown = std::move(unknown);
}

AvailabilitySurvey survey_by_diff(const std::shared_ptr<const TrieUnion>& mine, const std::vector<ObjectId>& missing_here, const contract::IdLookup& referenced,
                                  std::span<TrieSource* const> sources, std::vector<PeerDiff>& peers, const std::function<void()>& pause,
                                  const TrieDiffOptions& diff, const std::function<void(const ObjectId&, const HeldClasses&)>& learn) {
  AvailabilitySurvey survey;
  std::vector<ObjectId> held_elsewhere;
  peers.assign(sources.size(), {});
  for (size_t i = 0; i < sources.size(); ++i) {
    ++survey.peers_asked;
    UnionSource here(mine);
    Recorded there(*sources[i]);
    std::vector<ObjectId> lacks;
    std::vector<ObjectId> holds;
    try {
      const auto cost = diff_tries(
          here, there,
          [&](const TrieDifference& difference) {
            if (difference.left && !difference.right) {
              if (referenced.contains(difference.id)) lacks.push_back(difference.id);
            } else if (!difference.left && difference.right) {
              // Referenced and lacking here, or the peer's own garbage: kept apart below.
              holds.push_back(difference.id);
            } else if (learn && difference.left && difference.right) {
              const auto ours = HeldLedger::classes_of(*difference.left);
              const auto theirs = HeldLedger::classes_of(*difference.right);
              if (HeldLedger::join(ours, theirs) != ours) learn(difference.id, theirs);
            }
          },
          pause, diff);
      survey.rounds += cost.rounds;
      survey.nodes_asked += cost.prefixes;
    } catch (const MaintenanceStopping&) {
      throw;
    } catch (const std::exception& error) {
      ++survey.peers_failed;
      peers[i].why = error.what();
      continue;
    }
    std::sort(lacks.begin(), lacks.end());
    peers[i].answered = true;
    peers[i].root = there.root_hash();
    peers[i].lacks = std::move(lacks);
    held_elsewhere.insert(held_elsewhere.end(), holds.begin(), holds.end());
    // Of what the peer holds and this node does not, what is referenced: `missing_here`
    // is exactly the referenced ids this node lacks.
    std::sort(holds.begin(), holds.end());
    std::set_intersection(holds.begin(), holds.end(), missing_here.begin(), missing_here.end(), std::back_inserter(peers[i].holds));
  }
  sort_unique(held_elsewhere);
  std::set_difference(missing_here.begin(), missing_here.end(), held_elsewhere.begin(), held_elsewhere.end(),
                      std::back_inserter(survey.peers_failed ? survey.unknown : survey.unavailable));
  return survey;
}

}  // namespace dagda::ledger
