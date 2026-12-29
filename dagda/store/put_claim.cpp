//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/put_claim.h"

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace dagda::store {

PutClaimed claim_put(ClaimLocks& locks, contract::ClaimStore& claims, contract::RetentionClass object_class, std::span<const ObjectId> ids,
                     const contract::PutClaim& claim, const dannan::contract::TimeSource& time, dannan::contract::TimePoint end, bool deferred,
                     const std::function<bool()>& late) {
  for (;;) {
    std::optional<ObjectId> deleting;
    bool given_up = false;
    const bool stands = locks.in_batches(ids, [&](std::span<const ObjectId> part) {
      if (late && late()) {
        given_up = true;
        return false;
      }
      const auto marked = std::find_if(part.begin(), part.end(), [&](const ObjectId& id) { return locks.deleting(id); });
      if (marked != part.end()) {
        deleting = *marked;
        return false;
      }
      const std::map<contract::NamedClaim, std::vector<ObjectId>> asked{{claim.claim(), {part.begin(), part.end()}}};
      return (deferred ? claims.retain_named_deferred(object_class, asked) : claims.retain_named(object_class, asked)).empty();
    });
    if (stands) return PutClaimed::stands;
    if (given_up) return PutClaimed::late;
    if (!deleting) return PutClaimed::closed;
    // Waited for without the guard, which the next delete's check needs; another may mark it meanwhile.
    // What is claimed already is not written again.
    if (!locks.await_delete(*deleting, time, end)) return PutClaimed::deleting;
  }
}

PutClaimed claim_put(ClaimLocks& locks, contract::ClaimStore& claims, contract::RetentionClass object_class, const ObjectId& id,
                     const contract::PutClaim& claim, const dannan::contract::TimeSource& time, dannan::contract::TimePoint end, bool deferred,
                     const std::function<bool()>& late) {
  return claim_put(locks, claims, object_class, std::span<const ObjectId>(&id, 1), claim, time, end, deferred, late);
}

}  // namespace dagda::store
