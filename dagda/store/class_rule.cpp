//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/class_rule.h"

#include <utility>

namespace dagda::store {

ClassRule::ClassRule(size_t copies, std::vector<PlacedClass> classes, std::string stored_kind)
    : _copies(copies), _classes(std::move(classes)), _stored_kind(std::move(stored_kind)) {}

const PlacedClass* ClassRule::find(const std::string&) const { return nullptr; }

ObjectWants ClassRule::of(const ledger::HeldClasses&) const { return {.sets = {{_copies, {}}}, .surplus_goes = true}; }

std::vector<PlacedSet> place_sets(std::span<const uint8_t>, const ObjectWants&, const std::vector<dannan::membership::NodeRecord>&, const HasCapability&) {
  return {};
}

std::vector<dannan::membership::NodeRecord> owners_of(const std::vector<PlacedSet>&) { return {}; }

}  // namespace dagda::store
