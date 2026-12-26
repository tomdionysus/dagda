//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>

#include "dagda/export.h"
#include "dannan/contract/time_source.h"

namespace dagda::contract {

/// The time one thread of background work may take from the classes above it: while they are
/// present it earns `share` of the time that passes, banked to `burst`, and pays for what it
/// really used; a run past what it had is a debt, never more than `burst`. With nothing above it, it is not limited,
/// owes nothing and banks nothing. One owner; not thread-safe.
class DAGDA_EXPORT TimeBudget {
 public:
  using Duration = std::chrono::nanoseconds;
  /// Starts with nothing banked. `burst` is the most it banks, above zero.
  explicit TimeBudget(Duration burst);

  /// Time has passed to `now`, with `share` (0 to 1) promised and the classes above present or not.
  void earn(dannan::contract::TimePoint now, double share, bool contended);
  /// The work ran for `used`. Free while nothing above it is present.
  void spend(Duration used);
  /// Whether nothing is owed, so work may start: with nothing banked it may, and owes what it uses.
  /// Always, while nothing above is present.
  bool open() const { return !_contended || _left >= Duration::zero(); }
  /// How long until it is open at the share last given; zero when it is, Duration::max() when that
  /// share is nothing.
  Duration wait() const;
  /// What a stage may use with `stages` still to run, itself among them: an equal part of what is
  /// left, so none is starved and what one leaves goes to the next. Duration::max() when not limited.
  Duration slice(unsigned stages) const;
  /// All that was ever charged: the time the work took beside the classes above it.
  Duration spent() const { return _spent; }

 private:
  const Duration _burst;
  Duration _left{};
  Duration _spent{};
  double _share = 0.0;
  bool _contended = false;
  bool _started = false;
  dannan::contract::TimePoint _at{};
};

}  // namespace dagda::contract
