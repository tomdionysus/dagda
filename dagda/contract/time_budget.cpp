//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/contract/time_budget.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dagda::contract {

TimeBudget::TimeBudget(Duration burst) : _burst(burst) {
  if (burst <= Duration::zero()) throw std::invalid_argument("a time budget's burst is above zero");
}

void TimeBudget::earn(dannan::contract::TimePoint now, double share, bool contended) {
  // Only time the classes above were present throughout: they were at its start and still are.
  const auto passed = _started && _contended ? std::max(Duration::zero(), std::chrono::duration_cast<Duration>(now - _at)) : Duration::zero();
  _at = _started ? std::max(_at, now) : now;  // A time read before other work never earns that work's span twice.
  _started = true;
  _contended = contended;
  _share = std::clamp(share, 0.0, 1.0);
  if (!contended) {
    _left = Duration::zero();
    return;
  }
  // In doubles and bounded before the cast: a node may have slept for days.
  const double earned = static_cast<double>(passed.count()) * _share;
  _left = Duration(static_cast<Duration::rep>(std::min(static_cast<double>(_burst.count()), static_cast<double>(_left.count()) + earned)));
}

void TimeBudget::spend(Duration used) {
  if (!_contended || used <= Duration::zero()) return;
  _spent += used;
  // Bounded before the subtraction, so no length of run overflows it.
  _left = std::max(-_burst, _left - std::min(used, 2 * _burst));
}

TimeBudget::Duration TimeBudget::wait() const {
  if (open()) return Duration::zero();
  const double needed = std::ceil(static_cast<double>(-_left.count()) / _share);
  if (needed >= static_cast<double>(Duration::max().count())) return Duration::max();
  return Duration(static_cast<Duration::rep>(needed));
}

TimeBudget::Duration TimeBudget::slice(unsigned stages) const {
  if (!_contended) return Duration::max();
  return std::max(Duration::zero(), _left) / std::max(1U, stages);
}

}  // namespace dagda::contract
