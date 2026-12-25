//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/contract/work_share.h"

#include <gtest/gtest.h>

#include <functional>
#include <limits>
#include <stdexcept>

namespace dagda::contract {
namespace {

constexpr uint64_t gib = 1ULL << 30;

BackgroundBacklog healthy() {
  BackgroundBacklog out;
  out.objects = 1000;
  out.free_bytes = 500 * gib;
  out.limit_bytes = 1000 * gib;
  return out;
}

TEST(WorkShare, BackgroundWorkIsNeverPromisedNothing) {
  EXPECT_DOUBLE_EQ(background_share({}, {}), 0.10) << "nothing surveyed yet";
  EXPECT_DOUBLE_EQ(background_share({}, healthy()), 0.10);
}

TEST(WorkShare, OneObjectOnItsLastCopyTakesTheBoundAtOnce) {
  auto backlog = healthy();
  backlog.below_copies = 1;
  backlog.last_copy = 1;
  EXPECT_DOUBLE_EQ(background_share({}, backlog), 0.50);
}

TEST(WorkShare, TheShareRisesWithTheFractionBelowItsCopies) {
  auto backlog = healthy();
  backlog.below_copies = 500;
  EXPECT_DOUBLE_EQ(background_share({}, backlog), 0.30);
  backlog.below_copies = 1000;
  EXPECT_DOUBLE_EQ(background_share({}, backlog), 0.50);
  backlog.below_copies = 5000;  // Counts taken at two moments may disagree.
  EXPECT_DOUBLE_EQ(background_share({}, backlog), 0.50);
}

TEST(WorkShare, GarbageCountsOnlyWhenFreeSpaceRunsShort) {
  auto backlog = healthy();
  backlog.garbage_bytes = 300 * gib;
  EXPECT_DOUBLE_EQ(background_share({}, backlog), 0.10) << "space enough";
  backlog.free_bytes = 50 * gib;  // Half of the tenth that is short.
  EXPECT_DOUBLE_EQ(background_share({}, backlog), 0.30);
  backlog.free_bytes = 0;
  EXPECT_DOUBLE_EQ(background_share({}, backlog), 0.50);
  backlog.garbage_bytes = 0;
  EXPECT_DOUBLE_EQ(background_share({}, backlog), 0.10) << "a full node with nothing to free gains nothing by it";
}

TEST(WorkShare, TheLargerNeedDecides) {
  auto backlog = healthy();
  backlog.below_copies = 250;
  backlog.garbage_bytes = gib;
  backlog.free_bytes = 50 * gib;
  EXPECT_DOUBLE_EQ(background_share({}, backlog), 0.30);
}

TEST(WorkShare, ANodeWithNoLimitIsNeverShortOfSpace) {
  auto backlog = healthy();
  backlog.garbage_bytes = gib;
  backlog.free_bytes = 0;
  backlog.limit_bytes = 0;
  EXPECT_DOUBLE_EQ(background_share({}, backlog), 0.10);
}

TEST(WorkShare, BulkWritesRiseWithTheirQueueToTheirOwnBound) {
  const WorkShareOptions options;
  EXPECT_DOUBLE_EQ(loader_share(options, 0), 0.10);
  EXPECT_DOUBLE_EQ(loader_share(options, options.loader_full_queue_bytes / 2), 0.175);
  EXPECT_DOUBLE_EQ(loader_share(options, options.loader_full_queue_bytes), 0.25);
  EXPECT_DOUBLE_EQ(loader_share(options, std::numeric_limits<uint64_t>::max()), 0.25);
}

TEST(WorkShare, OptionsThatWouldStarveAClassAreRefused) {
  EXPECT_NO_THROW(check(WorkShareOptions{}));
  const auto refused = [](const std::function<void(WorkShareOptions&)>& change) {
    WorkShareOptions options;
    change(options);
    EXPECT_THROW(check(options), std::invalid_argument);
  };
  refused([](auto& o) { o.background_reserved = 0.0; });
  refused([](auto& o) { o.loader_reserved = 0.0; });
  refused([](auto& o) { o.background_bound = 0.05; });
  refused([](auto& o) { o.loader_bound = 0.05; });
  refused([](auto& o) { o.background_bound = 0.80; });  // With the loader's 0.25, nothing for user access.
  refused([](auto& o) { o.loader_full_queue_bytes = 0; });
  refused([](auto& o) { o.free_space_short = 1.5; });
  refused([](auto& o) { o.background_reserved = std::numeric_limits<double>::quiet_NaN(); });
}

}  // namespace
}  // namespace dagda::contract
