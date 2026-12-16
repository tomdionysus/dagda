//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

#include "dannan/contract/time_source.h"
#include "dannan/status/log.h"

namespace dagda::store {

// How long a maintenance stage has taken, on the clock its pass runs on: the one `started` was
// read from. A clock a test holds still reads nothing.
inline uint64_t stage_elapsed_us(const dannan::contract::TimeSource& time, dannan::contract::TimePoint started) {
  return static_cast<uint64_t>(std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::microseconds>(time.now() - started).count()));
}

// Macha's slow-stage line: a stage of 50 ms or more, at the log's most verbose level.
inline void log_slow_stage(const dannan::status::ScopedLogger& logger, const dannan::contract::TimeSource& time, std::string_view stage,
                           dannan::contract::TimePoint started, const std::string& detail = {}) {
  const auto elapsed_ms = stage_elapsed_us(time, started) / 1000;
  if (elapsed_ms < 50 || !logger.enabled(dannan::status::LogLevel::all)) return;
  logger.trace("DIAG maintenance-stage stage=" + std::string(stage) + " elapsed_ms=" + std::to_string(elapsed_ms) + (detail.empty() ? "" : " " + detail));
}

}  // namespace dagda::store
