//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <optional>
#include <string>

#include "dagda/export.h"
#include "dagda/lease/lease.h"
#include "dannan/contract/thread_safety.h"

// The epoch fence (plan, "Store: leases and claimed collections"; requirement
// E9, new: Macha never checks one). Every action taken under a lease carries
// the lease's epoch, and the receiver refuses one lower than the highest it
// knows for that lease. Two holders can coexist for one absence window; the
// fence is what keeps the stale one from acting. An equal epoch is the
// holder's own and is admitted.
namespace dagda::lease {

// A receiver's answer to an action, as evidence: admitted or not, the
// highest epoch the receiver knew for the lease when it decided, and why.
struct DAGDA_EXPORT FenceDecision {
  bool admitted = false;
  uint64_t highest = 0;
  std::string why;
};

// The pure check: an action under `epoch` against the lease record the
// receiver holds (none: anything is admitted).
DAGDA_EXPORT FenceDecision fence(const std::optional<Lease>& known, uint64_t epoch);

struct DAGDA_EXPORT EpochFenceOptions {
  // The lease names kept: names can come from peers, so past this the least
  // recently admitted or observed is forgotten. Non-zero.
  size_t max_names = 1 << 20;
};

// A receiver's fence over many leases: the highest epoch it has admitted or
// seen in a record, per lease name. It forgets on restart; a receiver that
// restarts raises it again from the records it holds (observe). A name evicted
// past the bound is forgotten the same way, as a restart forgets it.
// Thread-safe; waits on nothing.
class DAGDA_EXPORT EpochFence {
 public:
  EpochFence() = default;
  // Throws std::invalid_argument for a zero bound.
  explicit EpochFence(EpochFenceOptions options);

  // Admits an action under `epoch` unless a higher one is known; an admitted
  // epoch raises the floor.
  FenceDecision admit(const std::string& name, uint64_t epoch);
  // Raises the floor from a lease record this node holds (a takeover it has
  // merged), before any action under it arrives.
  void observe(const std::string& name, const Lease& lease);
  // The floor: empty for a lease nothing is known of.
  std::optional<uint64_t> highest(const std::string& name) const;
  // The names kept, at most the bound.
  size_t size() const;

 private:
  struct Entry {
    uint64_t highest = 0;
    std::list<std::string>::iterator recent;
  };

  // The entry for `name`, made the most recent, evicting the least recent past the bound.
  Entry& touch_locked(const std::string& name) DANNAN_REQUIRES(_mutex);

  const size_t _max_names = EpochFenceOptions{}.max_names;
  mutable dannan::contract::Mutex _mutex;
  std::map<std::string, Entry, std::less<>> _highest DANNAN_GUARDED_BY(_mutex);
  // Most recent first.
  std::list<std::string> _recent DANNAN_GUARDED_BY(_mutex);
};

}  // namespace dagda::lease
