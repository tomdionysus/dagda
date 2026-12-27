//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "dagda/export.h"
#include "dagda/ledger/held_ledger.h"
#include "dannan/membership/node_record.h"

// How many copies an object is kept in and which nodes may hold one, from the classes it was
// written under (design 4.1). Pure: no locks, no I/O.
namespace dagda::store {

/// A class as placement needs it.
struct DAGDA_EXPORT PlacedClass {
  /// Its name in the domain.
  std::string name;
  /// Copies kept of each object; at least one.
  size_t copies = 3;
  /// The capability a node needs to hold one; empty, any storing node.
  std::string capability;
  /// Equal when all three are.
  bool operator==(const PlacedClass&) const = default;
};

/// Copies wanted among the nodes that have one capability.
struct DAGDA_EXPORT CopiesWanted {
  /// How many.
  size_t copies = 0;
  /// The capability its holders need; empty, any storing node.
  std::string capability;
  /// Equal when both are.
  bool operator==(const CopiesWanted&) const = default;
};

/// What an object wants.
struct DAGDA_EXPORT ObjectWants {
  /// The sets of copies it is held in, one for each capability, sorted by it; never empty. An object
  /// of two classes is held for each: a node that is among the owners of any set keeps its copy.
  std::vector<CopiesWanted> sets;
  /// Whether a copy on a node that is no owner may go once every owner has one. Not for an object
  /// that may be of a class not known here: it may be copied to more nodes, and leaves none.
  bool surplus_goes = false;
};

/// The rule of one domain: its classes, and which of them an unclassed write is of.
class DAGDA_EXPORT ClassRule {
 public:
  /// `copies` is the count of an object no class of `classes` speaks for, at least one. `stored_kind`
  /// names the class of an object written with none; when `classes` has it not, such an object is
  /// kept in `copies`, on any storing node.
  explicit ClassRule(size_t copies, std::vector<PlacedClass> classes = {}, std::string stored_kind = {});
  /// What an object of `classes` wants. Of two classes that need the same capability the greater
  /// count holds, and serves both.
  ObjectWants of(const ledger::HeldClasses& classes) const;
  /// Whether every object is kept in the same copies whatever its classes: the domain declares none.
  bool plain() const noexcept { return _classes.empty(); }

 private:
  const PlacedClass* find(const std::string& name) const;

  const size_t _copies;
  const std::vector<PlacedClass> _classes;
  const std::string _stored_kind;
};

/// One set of an object's copies, placed.
struct DAGDA_EXPORT PlacedSet {
  /// The nodes that may hold a copy, in rank order: the first `copies` the owners, the rest fallbacks.
  std::vector<dannan::membership::NodeRecord> order;
  /// The copies wanted; more than `order` has when too few nodes can hold one.
  size_t copies = 0;
};

/// Whether a node has a capability, which is never empty.
using HasCapability = std::function<bool(const dannan::membership::NodeRecord&, const std::string&)>;

/// Places `key` for each set of `wants` over `candidates`, the nodes that store DATA, as data_order
/// ranks them. Every node with the same candidates and wants finds the same.
DAGDA_EXPORT std::vector<PlacedSet> place_sets(std::span<const uint8_t> key, const ObjectWants& wants,
                                               const std::vector<dannan::membership::NodeRecord>& candidates, const HasCapability& has_capability);

/// The owners of every set, each node once, in order.
DAGDA_EXPORT std::vector<dannan::membership::NodeRecord> owners_of(const std::vector<PlacedSet>& sets);

}  // namespace dagda::store
