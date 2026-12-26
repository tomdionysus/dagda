//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/ledger/holds.h"

namespace dagda::ledger {

bool Holds::held(const store::ObjectId& id) const {
  dannan::contract::Lock lock(_mutex);
  return _count.contains(id);
}

size_t Holds::size() const {
  dannan::contract::Lock lock(_mutex);
  return _count.size();
}

std::vector<store::ObjectId> Holds::add(std::set<store::ObjectId>& mine, std::span<const store::ObjectId> ids) {
  std::vector<store::ObjectId> going;
  // Under the stripes a delete checks and marks under: it finds the hold, or its mark is found here.
  (void)_locks.in_batches(ids, [&](std::span<const store::ObjectId> part) {
    for (const auto& id : part) {
      if (_locks.deleting(id)) going.push_back(id);
      if (!mine.insert(id).second) continue;
      dannan::contract::Lock lock(_mutex);
      ++_count[id];
    }
    return true;
  });
  return going;
}

void Holds::drop(const std::set<store::ObjectId>& mine) noexcept {
  dannan::contract::Lock lock(_mutex);
  for (const auto& id : mine)
    if (const auto found = _count.find(id); found != _count.end() && --found->second == 0) _count.erase(found);
}

}  // namespace dagda::ledger
