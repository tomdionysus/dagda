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
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "dagda/contract/id_lookup.h"
#include "dagda/contract/stopping.h"
#include "dagda/export.h"
#include "dagda/ledger/held_ledger.h"
#include "dagda/ledger/trie_diff.h"
#include "dagda/ledger/trie_union.h"
#include "dannan/identity/node_id.h"

// Which referenced objects some reachable node holds, found by diffing this
// node's held trie against each peer's (requirement L8; Macha's
// ledger/availability, replication by diff). The path table over a
// namespace that Macha builds on it is Macha's.
//
// Primitives: no locks, no threads; I/O only through what they are given.
namespace dagda::ledger {

using contract::MaintenanceStopping;

// Whether this node holds a DATA object.
using HeldFn = std::function<bool(const ObjectId&)>;

// What the reachable nodes hold between them.
struct DAGDA_EXPORT AvailabilitySurvey {
  // Referenced, and held by no node asked; sorted, unique.
  std::vector<ObjectId> unavailable;
  // Referenced, not held here or by any peer that answered, while some peer
  // did not answer: whether that peer holds them is not known. Sorted,
  // unique.
  std::vector<ObjectId> unknown;
  size_t peers_asked = 0;
  size_t peers_failed = 0;
  // Diff cost: rounds of questions, and prefixes asked about.
  size_t rounds = 0;
  uint64_t nodes_asked = 0;

  bool is_unavailable(const ObjectId&) const;
  bool is_unknown(const ObjectId&) const;
};

// One peer's part in a survey. `answered`: the diff ran to the end, and
// `root` is the held trie it was of. `lacks`: what is referenced, held here
// and not by the peer, sorted. `holds`: what is referenced, lacking here and
// held by the peer, sorted. `why`: why a peer did not answer.
struct DAGDA_EXPORT PeerDiff {
  bool answered = false;
  Hash256 root{};
  std::vector<ObjectId> lacks;
  std::vector<ObjectId> holds;
  /// What the peer says of the classes of what `holds` lists, sorted by id: only the objects that
  /// are not of their stored kind's class alone.
  std::vector<ObjectClasses> classes;
  std::string why;
};

// Per peer, what is referenced, held here and lacking on that peer, as of a
// survey; a peer missing from the map could not say. What repair pushes.
struct DAGDA_EXPORT PeerLacks {
  // The inventory's generation: the lists say nothing about an object
  // referenced since.
  uint64_t generation = 0;
  std::map<dannan::identity::NodeId, std::shared_ptr<const std::vector<ObjectId>>> lacks;
  // Every extent-hosting peer answered.
  bool complete = false;
};

// Per peer, what is referenced, lacking here and held by that peer, as of a
// survey; a peer missing from the map could not say. With PeerLacks it gives
// each object short of its copies the peers that hold it: how many copies it
// has, and where repair fetches one.
struct DAGDA_EXPORT PeerHolds {
  // The inventory's generation, as PeerLacks'.
  uint64_t generation = 0;
  std::map<dannan::identity::NodeId, std::shared_ptr<const std::vector<ObjectId>>> holds;
  /// The classes of what the lists name, as the peers that hold each object say between them
  /// (joined_classes). An object it does not name is of its stored kind's class alone.
  std::shared_ptr<const std::vector<ObjectClasses>> classes = std::make_shared<const std::vector<ObjectClasses>>();
  // Every extent-hosting peer answered.
  bool complete = false;
  /// The classes of `id`, which some list names.
  HeldClasses classes_of(const ObjectId& id) const;
};

/// What the peers that hold each object say of its classes between them (HeldLedger::join), sorted by
/// id: only the objects that some holder says are not of their stored kind's class alone. A node that
/// lacks an object reads its class here before it asks for the bytes.
DAGDA_EXPORT std::vector<ObjectClasses> joined_classes(std::span<const PeerDiff> peers);

// How many of the referenced objects are short of copies.
struct DAGDA_EXPORT CopyCount {
  // Referenced.
  size_t objects = 0;
  // Held by some reachable node, and by fewer than wanted; those on their last copy among them.
  size_t below = 0;
  // Held by one reachable node alone, where more than one is wanted.
  size_t last_copy = 0;
};

// The count, from the lists a survey made and without another walk. `hosts` is how many peers
// host extents, those that did not answer among them; `replication` is the copies an object is
// placed on. No more are wanted than there are nodes to hold them, this one included: with a node
// away, what is on all the rest is short of nothing that repair could give it. A peer lacking an
// object is no shortage by itself, since with more nodes than copies most lack it. A peer that
// could not answer counts as holding everything: only a shortage that was seen is one. What no
// node holds is not counted, for no repair can mend it. `pause`, if given, is called as it goes.
DAGDA_EXPORT CopyCount count_copies(size_t objects, const PeerLacks& lacks, const PeerHolds& holds, size_t hosts, size_t replication,
                                    const std::function<void()>& pause = {});

/// The same where each object has a count of its own: `wanted` says how many copies one is placed on.
DAGDA_EXPORT CopyCount count_copies(size_t objects, const PeerLacks& lacks, const PeerHolds& holds, size_t hosts,
                                    const std::function<size_t(const ObjectId&)>& wanted, const std::function<void()>& pause = {});

// The survey from trie diffs: this node's held trie against each peer's.
// `missing_here` (sorted) is what is referenced that this node lacks; what an
// answering peer holds of it is available. The rest is unavailable when every
// peer answered and unknown otherwise. `peers` gets one entry per source, in
// order; a source that fails is not asked again in this survey. `pause`, if
// given, is called between rounds. `diff` bounds each peer's diff: a peer past
// its budget, or answering outside what was asked, fails as one that could not answer.
//
// `learn`, if given, is called for each object held here and by the peer, referenced or not, whose
// classes (HeldLedger::join) the peer's record adds to: with what the peer says. It is called as the
// diff finds them, so also for a peer that fails after; what it said stands.
DAGDA_EXPORT AvailabilitySurvey survey_by_diff(const std::shared_ptr<const TrieUnion>& mine, const std::vector<ObjectId>& missing_here,
                                               const contract::IdLookup& referenced, std::span<TrieSource* const> sources, std::vector<PeerDiff>& peers,
                                               const std::function<void()>& pause = {}, const TrieDiffOptions& diff = {},
                                               const std::function<void(const ObjectId&, const HeldClasses&)>& learn = {});

// For a survey some peer could not finish: what `last` found held by no
// reachable node stays so in `next`, less what this node now holds, and is no
// longer unknown.
DAGDA_EXPORT void keep_unavailable(AvailabilitySurvey& next, const AvailabilitySurvey& last, const HeldFn& held);

}  // namespace dagda::ledger
