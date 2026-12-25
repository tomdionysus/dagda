//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/contract/time_budget.h"

#include <algorithm>
#include <stdexcept>

namespace dagda::contract {

TimeBudget::TimeBudget(Duration burst) : _burst(burst) {
  if (burst <= Duration::zero()) throw std::invalid_argument("a time budget's burst is above zero");
}

void TimeBudget::earn(dannan::contract::TimePoint now, double share, bool contended) {
  const auto passed = _started ? std::max(Duration::zero(), std::chrono::duration_cast<Duration>(now - _at)) : Duration::zero();
  _started = true;
  _at = now;
  _contended = contended;
  if (!contended) {
    _left = Duration::zero();
    return;
  }
  // In doubles and bounded before the cast: a node may have slept for days.
  const double earned = static_cast<double>(passed.count()) * std::clamp(share, 0.0, 1.0);
  _left = Duration(static_cast<Duration::rep>(std::min(static_cast<double>(_burst.count()), static_cast<double>(_left.count()) + earned)));
}

void TimeBudget::spend(Duration used) {
  if (_contended) _left -= std::max(Duration::zero(), used);
}

TimeBudget::Duration TimeBudget::slice(unsigned stages) const {
  if (!_contended) return Duration::max();
  return std::max(Duration::zero(), _left) / std::max(1U, stages);
}

}  // namespace dagda::contract
