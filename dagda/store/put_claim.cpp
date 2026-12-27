//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/put_claim.h"

namespace dagda::store {

PutClaimed claim_put(ClaimLocks&, contract::ClaimStore&, contract::RetentionClass, const ObjectId&, const contract::PutClaim&,
                     const dannan::contract::TimeSource&, dannan::contract::TimePoint) {
  return PutClaimed::stands;
}

}  // namespace dagda::store
