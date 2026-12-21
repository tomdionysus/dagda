//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "dagda/export.h"
#include "dagda/store/object_id.h"
#include "dagda/store/remove.h"
#include "dannan/sched/walk.h"
#include "dannan/sched/work.h"

// What a node's DATA pool holds that nothing accounts for, listed for a host that wants the space
// before the collector's grace has run. The list deletes nothing: the host passes what it chooses to
// the instant delete (remove.h), which checks each object again.
namespace dagda::store {

/// The most objects one page lists, whatever the caller asks.
inline constexpr size_t unreferenced_page_limit = 4096;

/// One page asked of a node's unreferenced objects.
struct DAGDA_EXPORT UnreferencedQuery {
  std::optional<ObjectId> after;  ///< The page starts past this id; none for the first.
  size_t limit = 1024;            ///< The most objects listed, held to 1..unreferenced_page_limit.
  /// Only objects untouched for at least this long; none for the node's own orphan grace, the longer
  /// of its garbage grace and its collector's retry window. Never less than the retry window: younger
  /// bytes may be the data half of a publication whose commit is still to come.
  std::optional<std::chrono::milliseconds> older_than;
};

/// One object this node holds, named by nothing and claimed by no one.
struct DAGDA_EXPORT UnreferencedObject {
  ObjectId id{};                     ///< The object.
  uint64_t bytes = 0;                ///< Its plaintext size.
  std::chrono::milliseconds age{0};  ///< How long its most recently touched copy here has been untouched.
};

/// A page of them, in id order.
using UnreferencedPage = dannan::sched::Page<UnreferencedObject, ObjectId>;

/// What a listing found. `finished`: the page is sound. Otherwise it is empty, is not complete() and
/// `why` says what stopped it.
struct DAGDA_EXPORT UnreferencedEvidence {
  bool finished = false;                    ///< The page was made whole, against a current inventory.
  std::string why;                          ///< What refused or stopped it; empty when finished.
  std::chrono::milliseconds older_than{0};  ///< The age asked of every object, after the default and the floor.
  /// The objects. Stopped at Stop::end, nothing is left after them; at Stop::budget, ask again after `next`.
  UnreferencedPage page{{}, {}, dannan::sched::Stop::cancelled};
};

/// What unreferenced_here() waits on: the claims' index and the DATA device's, never an object's bytes.
inline constexpr dannan::sched::Waits unreferenced_here_waits = dannan::sched::Waits::state_device | dannan::sched::Waits::data_device;
/// This node's half: one page of the DATA objects held in `replica` that its published inventory does
/// not refer to, that have no retirement pending (it has its own deadline), that no claim holds, and
/// whose every copy here has been untouched for `query.older_than`. Refused unless an inventory is
/// published, complete and, as `replica.currency` says, current, asked before the walk and again after
/// it. With no owner registered (InventoryCurrency::owned) only objects once claimed here and since
/// released are listed, as the collector sweeps no others. Walks every id held once for each page, in
/// memory bounded by the page. `stop`, asked as it walks, ends it unfinished with the reason it gives.
/// Waits as unreferenced_here_waits says. Thread-safe.
DAGDA_EXPORT UnreferencedEvidence unreferenced_here(const RemoveReplica& replica, const UnreferencedQuery& query,
                                                    const std::function<std::optional<std::string>()>& stop = {});

}  // namespace dagda::store
