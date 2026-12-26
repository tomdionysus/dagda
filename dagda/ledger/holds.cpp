//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/ledger/holds.h"

namespace dagda::ledger {

bool Holds::held(const store::ObjectId&) const { return false; }

size_t Holds::size() const {
  dannan::contract::Lock lock(_mutex);
  return _count.size();
}

std::vector<store::ObjectId> Holds::add(std::set<store::ObjectId>&, std::span<const store::ObjectId>) { return {}; }

void Holds::drop(const std::set<store::ObjectId>&) noexcept {}

}  // namespace dagda::ledger
