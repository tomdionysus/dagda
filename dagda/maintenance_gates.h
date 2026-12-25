//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

#include "dagda/export.h"
#include "dagda/ledger/collector.h"
#include "dannan/contract/time_source.h"

namespace dagda {

// The node loop's two destructive gates, Macha's (service/maintenance.cpp at f0597a4):
// garbage is marked only once metadata has converged (`garbage_due = !busy &&
// !metadata_dirty`, :575), and the sweep waits out a quiet window, `foreground_quiet`
// long, that any node event, any move of a space's committed generation (:347-362) and
// the pass that rebuilt the inventory (:649-652: "never consumed destructively in the
// pass that built it") start again. The window puts a sweep off and never cancels it: one
// refused for `longest_hold` is due at the next pass, and stays due until one has run. The
// pass that built the inventory is never that pass. Owned by the maintenance thread; not
// thread-safe.
class DAGDA_EXPORT MaintenanceGates {
 public:
  // The windows a sweep may be put off by when no longest hold is given.
  static constexpr int hold_windows = 10;

  explicit MaintenanceGates(std::chrono::milliseconds quiet) : MaintenanceGates(quiet, quiet * hold_windows) {}
  MaintenanceGates(std::chrono::milliseconds quiet, std::chrono::milliseconds longest_hold) : _quiet(quiet), _longest_hold(longest_hold) {}

  // Seen at the start of each pass: the node's event count and the sum of its spaces'
  // committed generations. A change from the last pass starts the quiet window; the
  // first observation only records.
  void observe(dannan::contract::TimePoint now, uint64_t events, uint64_t generations) {
    if (_observed && (events != _events || generations != _generations)) _quiet_until = now + _quiet;
    _observed = true;
    _events = events;
    _generations = generations;
  }

  // The pass rebuilt the inventory: it is not swept until the window has passed.
  void rebuilt_inventory(dannan::contract::TimePoint now) {
    _quiet_until = now + _quiet;
    _built_at = now;
  }

  // A sweep ran: the next is put off afresh.
  void swept() { _refused_since.reset(); }

  // What this pass may do. Asked only when a sweep is wanted: the first refusal by the
  // window starts the hold's bound.
  ledger::PassDue due(dannan::contract::TimePoint now, bool busy, bool metadata_dirty) {
    const bool quiet = now >= _quiet_until;
    if (!quiet && !_refused_since) _refused_since = now;
    const bool overdue = _refused_since && now - *_refused_since >= _longest_hold && (!_built_at || now > *_built_at);
    ledger::PassDue out;
    out.busy = busy;
    out.garbage_due = !busy && !metadata_dirty;
    out.gc_due = !busy && (quiet || overdue);
    return out;
  }

  dannan::contract::TimePoint quiet_until() const noexcept { return _quiet_until; }

 private:
  const std::chrono::milliseconds _quiet;
  const std::chrono::milliseconds _longest_hold;
  bool _observed = false;
  uint64_t _events = 0;
  uint64_t _generations = 0;
  dannan::contract::TimePoint _quiet_until{};
  std::optional<dannan::contract::TimePoint> _refused_since;
  std::optional<dannan::contract::TimePoint> _built_at;
};

}  // namespace dagda
