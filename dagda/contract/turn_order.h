//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "dagda/export.h"
#include "dannan/contract/time_source.h"

namespace dagda::contract {

/// The groups of background work that share one maintenance thread and its TimeBudget. `inventory`:
/// the build of what is referenced, outside a collector's pass.
enum class BackgroundGroup : uint8_t { inventory, collector, repair, local };

/// Whose turn it is on that budget. The groups ask in a fixed order, so once one long run has put
/// the budget in debt the first of them would find it open again and the others never would: the
/// group refused longest goes first instead. One owner; not thread-safe.
class DAGDA_EXPORT TurnOrder {
 public:
  using Duration = std::chrono::nanoseconds;
  /// `lapse`: a refused group that has not asked again for this long has nothing to run and holds
  /// nobody back. Above zero, or std::invalid_argument.
  explicit TurnOrder(Duration lapse);

  /// Whether `group` may run now. Always while not `contended`. Otherwise only when the budget is
  /// `open` and no other group has been refused longer; a refusal is remembered until it runs.
  bool take(BackgroundGroup group, dannan::contract::TimePoint now, bool contended, bool open);

 private:
  struct Refused {
    uint64_t order = 0;
    dannan::contract::TimePoint asked{};
  };
  const Duration _lapse;
  uint64_t _refusals = 0;
  std::array<std::optional<Refused>, 4> _refused;
};

}  // namespace dagda::contract
