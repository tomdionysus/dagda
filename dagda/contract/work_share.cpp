//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/contract/work_share.h"

#include <algorithm>
#include <stdexcept>

namespace dagda::contract {
namespace {

double fraction(uint64_t part, uint64_t whole) { return whole ? std::min(1.0, static_cast<double>(part) / static_cast<double>(whole)) : 0.0; }

double between(double reserved, double bound, double need) { return reserved + (bound - reserved) * need; }

// How far free space has run into what is short: 0 at the threshold, 1 with none left.
double space_need(const WorkShareOptions& options, const BackgroundBacklog& backlog) {
  if (!backlog.garbage_bytes || !backlog.limit_bytes || options.free_space_short <= 0.0) return 0.0;
  return std::max(0.0, 1.0 - fraction(backlog.free_bytes, backlog.limit_bytes) / options.free_space_short);
}

// Written so that a NaN is refused.
void require(bool held, const char* why) {
  if (!held) throw std::invalid_argument(why);
}

}  // namespace

void check(const WorkShareOptions& options) {
  require(options.background_reserved > 0.0, "background_reserved must be above zero: background work always has a share");
  require(options.background_bound >= options.background_reserved, "background_bound must be at least background_reserved");
  require(options.loader_reserved > 0.0, "loader_reserved must be above zero: bulk writes always have a share");
  require(options.loader_bound >= options.loader_reserved, "loader_bound must be at least loader_reserved");
  require(options.background_bound + options.loader_bound < 1.0, "background_bound and loader_bound together must leave user access a share");
  require(options.loader_full_queue_bytes > 0, "loader_full_queue_bytes must be above zero");
  require(options.free_space_short >= 0.0 && options.free_space_short <= 1.0, "free_space_short is a fraction, 0 to 1");
}

double background_share(const WorkShareOptions& options, const BackgroundBacklog& backlog) {
  if (backlog.last_copy) return options.background_bound;
  const auto need = std::max(fraction(backlog.below_copies, backlog.objects), space_need(options, backlog));
  return between(options.background_reserved, options.background_bound, need);
}

double loader_share(const WorkShareOptions& options, uint64_t queued_bytes) {
  return between(options.loader_reserved, options.loader_bound, fraction(queued_bytes, options.loader_full_queue_bytes));
}

}  // namespace dagda::contract
