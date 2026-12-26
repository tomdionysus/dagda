//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/contract/turn_order.h"

#include <stdexcept>

namespace dagda::contract {

TurnOrder::TurnOrder(Duration lapse) : _lapse(lapse) {
  if (lapse <= Duration::zero()) throw std::invalid_argument("a turn order's lapse is above zero");
}

bool TurnOrder::take(BackgroundGroup group, dannan::contract::TimePoint now, bool contended, bool open) {
  auto& own = _refused.at(static_cast<size_t>(group));
  bool first = true;
  for (auto& other : _refused) {
    if (&other == &own || !other) continue;
    if (now - other->asked > _lapse)
      other.reset();
    else if (!own || other->order < own->order)
      first = false;
  }
  if (!contended || (open && first)) {
    own.reset();
    return true;
  }
  if (!own) own = Refused{++_refusals, now};
  own->asked = now;
  return false;
}

}  // namespace dagda::contract
