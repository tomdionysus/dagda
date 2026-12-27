//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "dagda/export.h"

// How many good copies the cluster holds of each object, counted before anything changes. Each
// node's manifest (manifest.h) already lists every object it holds, whether each opened, and what
// the node claims; this reads one manifest from every node, all taken with the cluster stopped, and
// no disk of any node. It says which claimed objects have fewer copies than wanted, by name.
namespace dagda::migrate {

/// What a count is made against.
struct DAGDA_EXPORT CopyCountOptions {
  /// The good copies wanted of a claimed DATA object. Zero: two, or one where one node is counted.
  uint64_t data_copies = 0;
  /// The good copies wanted of a claimed CONTROL object. Zero: two, or one where one node is counted.
  uint64_t control_copies = 0;
  /// Every line as it is found; nothing: only the report.
  std::function<void(std::string_view)> say{};
  /// How many lines of each kind the report keeps; all are counted and said.
  size_t keep = 4096;
};

/// What one node holds of one class.
struct DAGDA_EXPORT NodeCopies {
  /// The node's id, as its manifest gives it.
  std::string node;
  /// The objects it holds a good copy of.
  uint64_t held = 0;
  /// The objects something claims that it holds no good copy of. Not a fault: no node need hold all.
  uint64_t lacking = 0;
  /// The copies that did not open, or are not where the store would look for them.
  uint64_t bad = 0;
};

/// What the cluster holds of one class, DATA or CONTROL.
struct DAGDA_EXPORT ClassCopies {
  /// "DATA" or "CONTROL".
  std::string name;
  /// The good copies wanted of each claimed object.
  uint64_t wanted = 0;
  /// How many claimed objects have each number of good copies.
  std::map<uint64_t, uint64_t> claimed;
  /// How many objects no node claims have each number of good copies. Garbage by every node's record.
  std::map<uint64_t, uint64_t> unclaimed;
  /// Claimed objects no node holds a good copy of.
  uint64_t lost = 0;
  /// Claimed objects with a good copy, and fewer than wanted.
  uint64_t few = 0;
  /// Each node, in the order its manifest was given.
  std::vector<NodeCopies> nodes;
};

/// The count's result.
struct DAGDA_EXPORT CopyCountReport {
  /// The DATA objects.
  ClassCopies data;
  /// The CONTROL objects.
  ClassCopies control;
  /// A line for each claimed object lost or with too few copies, naming it and the nodes that hold it.
  std::vector<std::string> faults;
  /// A line for each copy that is no good, naming the node. Not a fault while enough others are good.
  std::vector<std::string> bad_copies;
  /// What a node's pass could not check, so no count can be trusted past it.
  std::vector<std::string> not_checked;
  /// How many faults there are, kept in `faults` or not.
  uint64_t fault_count = 0;
  /// How many things were not checked, kept in `not_checked` or not.
  uint64_t not_checked_count = 0;

  /// Every claimed object has the copies wanted, and everything was checked.
  bool passed() const noexcept { return fault_count == 0 && not_checked_count == 0; }
  /// Whether a fault, a bad copy or a thing not checked holds `text`.
  bool names(std::string_view text) const;
  /// A line a class and node.
  std::string summary() const;
};

/// Counts the copies in one manifest from each node of a cluster. A copy counts only where the pass
/// opened it under the state's own layout; the cache is no copy. A claim is counted as the node would
/// read it at its next start, its claims journal replayed. Throws MigrationRefused for no manifest,
/// two of one node, one that names no node, manifests of different cluster keys or domains, or more
/// copies wanted than nodes; ManifestDamaged for a manifest that is not whole. Reads the manifests'
/// device alone; memory grows with the copies and the claims, some tens of bytes for each. Thread-safe.
DAGDA_EXPORT CopyCountReport count_copies(const std::vector<std::filesystem::path>& manifests, const CopyCountOptions& options = {});

}  // namespace dagda::migrate
