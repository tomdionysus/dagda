//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/heads/register_spaces.h"

namespace dagda::heads {

bool RegisterSpaces::try_add(const SpaceId& space, std::shared_ptr<const RegisterMap> map) {
  dannan::contract::Lock lock(_mutex);
  return _maps.try_emplace(space, std::move(map)).second;
}

std::shared_ptr<const RegisterMap> RegisterSpaces::find(const SpaceId& space) const {
  dannan::contract::Lock lock(_mutex);
  const auto found = _maps.find(space);
  return found == _maps.end() ? nullptr : found->second;
}

std::vector<RegisterSpaces::Entry> RegisterSpaces::snapshot() const {
  dannan::contract::Lock lock(_mutex);
  return {_maps.begin(), _maps.end()};
}

}  // namespace dagda::heads
