//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <functional>
#include <span>

#include "dagda/contract/claim_store.h"
#include "dagda/export.h"
#include "dagda/store/object_id.h"
#include "dagda/store/object_lock.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_source.h"

namespace dagda::store {

/// What became of a put's claim on one holder.
enum class PutClaimed : uint8_t {
  stands,    ///< Made, or there already: the bytes may follow. Durable, unless the put is deferred.
  closed,    ///< The number was closed and its claims released here: put again under a new one.
  deleting,  ///< A delete had the object until the end: try again later.
  late,      ///< `late` answered true: whoever asked no longer waits.
};

/// Claims every one of `ids` for the put that is about to store them, on this holder: before the bytes, so that no
/// delete passes its check between the two. An object need not be here yet, and a claim whose bytes
/// then fail to land does no harm; it goes when its number is closed. Short of `stands`, some of the
/// ids may have been claimed, which does no harm either. Waits for a delete that has the
/// object marked, at most until `end`, then on the claims' journal; the object's claim guard is let go
/// before it returns, so it is never held across the DATA device. A holder's one way to claim for a
/// put, its own copy's and a peer's. A `deferred` put's claims are durable once its barrier has called
/// ClaimStore::sync_claims(). `late`, when given, is asked under the objects' claim guard just before their claim is
/// made, and a true answer ends it: a peer's request can wait for the guard past the end its sender gave it. It must
/// not wait. Thread-safe.
DAGDA_EXPORT PutClaimed claim_put(ClaimLocks& locks, contract::ClaimStore& claims, contract::RetentionClass object_class, std::span<const ObjectId> ids,
                                  const contract::PutClaim& claim, const dannan::contract::TimeSource& time, dannan::contract::TimePoint end,
                                  bool deferred = false, const std::function<bool()>& late = {}) DANNAN_EXCLUDES(dannan::contract::no_io);
/// The same for one object.
DAGDA_EXPORT PutClaimed claim_put(ClaimLocks& locks, contract::ClaimStore& claims, contract::RetentionClass object_class, const ObjectId& id,
                                  const contract::PutClaim& claim, const dannan::contract::TimeSource& time, dannan::contract::TimePoint end,
                                  bool deferred = false, const std::function<bool()>& late = {}) DANNAN_EXCLUDES(dannan::contract::no_io);

}  // namespace dagda::store
