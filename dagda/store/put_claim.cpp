//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/put_claim.h"

#include <algorithm>
#include <optional>
#include <span>
#include <vector>

namespace dagda::store {

PutClaimed claim_put(ClaimLocks& locks, contract::ClaimStore& claims, contract::RetentionClass object_class, std::span<const ObjectId> ids,
                     const contract::PutClaim& claim, const dannan::contract::TimeSource& time, dannan::contract::TimePoint end) {
  for (;;) {
    std::optional<ObjectId> deleting;
    const bool stands = locks.in_batches(ids, [&](std::span<const ObjectId> part) {
      const auto marked = std::find_if(part.begin(), part.end(), [&](const ObjectId& id) { return locks.deleting(id); });
      if (marked != part.end()) {
        deleting = *marked;
        return false;
      }
      return claims.retain_named(object_class, {{claim.claim(), std::vector<ObjectId>(part.begin(), part.end())}}).empty();
    });
    if (stands) return PutClaimed::stands;
    if (!deleting) return PutClaimed::closed;
    // Waited for without the guard, which the next delete's check needs; another may mark it meanwhile.
    // What is claimed already is not written again.
    if (!locks.await_delete(*deleting, time, end)) return PutClaimed::deleting;
  }
}

PutClaimed claim_put(ClaimLocks& locks, contract::ClaimStore& claims, contract::RetentionClass object_class, const ObjectId& id,
                     const contract::PutClaim& claim, const dannan::contract::TimeSource& time, dannan::contract::TimePoint end) {
  return claim_put(locks, claims, object_class, std::span<const ObjectId>(&id, 1), claim, time, end);
}

}  // namespace dagda::store
