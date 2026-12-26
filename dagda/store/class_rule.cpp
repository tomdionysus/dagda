//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/class_rule.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <set>
#include <utility>

#include "dagda/store/placement.h"
#include "dannan/placement/placement.h"

namespace dagda::store {

ClassRule::ClassRule(size_t copies, std::vector<PlacedClass> classes, std::string stored_kind)
    : _copies(std::max<size_t>(copies, 1)), _classes(std::move(classes)), _stored_kind(std::move(stored_kind)) {}

const PlacedClass* ClassRule::find(const std::string& name) const {
  const auto found = std::find_if(_classes.begin(), _classes.end(), [&](const PlacedClass& known) { return known.name == name; });
  return found == _classes.end() ? nullptr : &*found;
}

ObjectWants ClassRule::of(const ledger::HeldClasses& classes) const {
  // By capability: the greatest count asked of the nodes that have it.
  std::map<std::string, size_t> sets;
  const auto want = [&](size_t copies, const std::string& capability) {
    auto& set = sets[capability];
    set = std::max({set, copies, size_t{1}});
  };
  bool all_known = !classes.unknown && (classes.stored_kind || !classes.names.empty());
  for (const auto& name : classes.names) {
    const auto* known = find(name);
    if (known) want(known->copies, known->capability);
    all_known = all_known && known;
  }
  if (classes.stored_kind) {
    const auto* known = find(_stored_kind);
    known ? want(known->copies, known->capability) : want(_copies, {});
  }
  if (!all_known) want(_copies, {});
  ObjectWants out{.sets = {}, .surplus_goes = all_known};
  for (const auto& [capability, copies] : sets) out.sets.push_back({copies, capability});
  return out;
}

std::vector<PlacedSet> place_sets(std::span<const uint8_t> key, const ObjectWants& wants, const std::vector<dannan::membership::NodeRecord>& candidates,
                                  const HasCapability& has_capability) {
  std::vector<PlacedSet> out;
  out.reserve(wants.sets.size());
  for (const auto& set : wants.sets) {
    if (set.capability.empty()) {
      out.push_back({.order = dannan::placement::by_capacity(key, candidates, set.copies, data_scheme()), .copies = set.copies});
      continue;
    }
    std::vector<dannan::membership::NodeRecord> able;
    std::copy_if(candidates.begin(), candidates.end(), std::back_inserter(able),
                 [&](const dannan::membership::NodeRecord& node) { return has_capability(node, set.capability); });
    out.push_back({.order = dannan::placement::by_capacity(key, able, set.copies, data_scheme()), .copies = set.copies});
  }
  return out;
}

std::vector<dannan::membership::NodeRecord> owners_of(const std::vector<PlacedSet>& sets) {
  std::vector<dannan::membership::NodeRecord> out;
  std::set<dannan::identity::NodeId> taken;
  for (const auto& set : sets)
    for (size_t i = 0; i < std::min(set.copies, set.order.size()); ++i)
      if (taken.insert(set.order[i].id).second) out.push_back(set.order[i]);
  return out;
}

}  // namespace dagda::store
