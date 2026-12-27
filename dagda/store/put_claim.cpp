//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/put_claim.h"

#include <span>

namespace dagda::store {

PutClaimed claim_put(ClaimLocks& locks, contract::ClaimStore& claims, contract::RetentionClass object_class, const ObjectId& id,
                     const contract::PutClaim& claim, const dannan::contract::TimeSource& time, dannan::contract::TimePoint end) {
  for (;;) {
    {
      const auto guard = locks.lock(std::span<const ObjectId>(&id, 1));
      if (!locks.deleting(id)) return claims.retain_named(object_class, {{claim.claim(), {id}}}).empty() ? PutClaimed::stands : PutClaimed::closed;
    }
    // Waited for without the guard, which the next delete's check needs; another may mark it meanwhile.
    if (!locks.await_delete(id, time, end)) return PutClaimed::deleting;
  }
}

}  // namespace dagda::store
