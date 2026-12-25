//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>

#include "dagda/export.h"

namespace dagda::contract {

/// The share of a node each class of work below user access is promised while user access is
/// present, as fractions of its time, bandwidth and CPU. User access goes first, to a point:
/// a class's reserved share is never zero, and rises with what waits, to its bound. An idle
/// node gives them all of it, whatever these say.
struct DAGDA_EXPORT WorkShareOptions {
  /// Background work's (collection, repair, rebalance, scrub, verify, compaction), always.
  double background_reserved = 0.10;
  /// The most background work's rises to.
  double background_bound = 0.50;
  /// Bulk writes', always.
  double loader_reserved = 0.10;
  /// The most bulk writes' rises to. With both at their bounds user access keeps the rest.
  double loader_bound = 0.25;
  /// The bulk writes waiting, in bytes, at which their share is at its bound.
  uint64_t loader_full_queue_bytes = 256ULL * 1024 * 1024;
  /// Free space below this fraction of the node's limit is short: garbage then counts.
  double free_space_short = 0.10;
};

/// What background work has waiting, as last surveyed.
struct DAGDA_EXPORT BackgroundBacklog {
  /// The referenced objects known here.
  uint64_t objects = 0;
  /// Of them, those with fewer copies than they should have.
  uint64_t below_copies = 0;
  /// Of those, the ones down to their last copy.
  uint64_t last_copy = 0;
  /// The collector has a sweep to finish, which may free something.
  bool garbage = false;
  /// The node's free bytes under its limit.
  uint64_t free_bytes = 0;
  /// The node's limit; 0: none, so space is never short.
  uint64_t limit_bytes = 0;
};

/// Throws std::invalid_argument naming the field unless every reserved share is above zero and at
/// most its bound, the bounds together leave user access something, the queue is not zero and
/// free_space_short is a fraction.
DAGDA_EXPORT void check(const WorkShareOptions& options);

/// Background work's share: its bound while any object is on its last copy; otherwise from the
/// reserve towards the bound by the larger of the fraction of objects below their copies and, while
/// there is garbage, how far free space has run into free_space_short.
DAGDA_EXPORT double background_share(const WorkShareOptions& options, const BackgroundBacklog& backlog);

/// Bulk writes' share with `queued_bytes` of them waiting: from the reserve to the bound at
/// loader_full_queue_bytes.
DAGDA_EXPORT double loader_share(const WorkShareOptions& options, uint64_t queued_bytes);

}  // namespace dagda::contract
