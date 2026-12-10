//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/lease/local_records.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <utility>

#include "dagda/lease/lease_space.h"

namespace dagda::lease {

namespace {

// What a name with no record reads as: released at the floor, or nothing known.
std::optional<Lease> absent(uint64_t epoch_floor) {
  if (epoch_floor == 0) return std::nullopt;
  return Lease{NodeId{}, epoch_floor, 0};
}

}  // namespace

std::optional<Lease> LocalLeaseRecords::read(const std::string& scope, const std::string& name) const {
  dannan::contract::Lock lock(_mutex);
  const auto found = _scopes.find(scope);
  if (found == _scopes.end()) return std::nullopt;
  const auto* entry = found->second.table.find(name);
  return entry ? entry->lease : absent(found->second.epoch_floor);
}

void LocalLeaseRecords::join(const std::string& scope, const std::string& name, const Lease& proposed, std::chrono::milliseconds,
                             boost::asio::any_io_executor executor, JoinDone done) {
  Joined joined;
  {
    dannan::contract::Lock lock(_mutex);
    auto& held = _scopes[scope];
    const auto* entry = held.table.find(name);
    const auto before = entry ? entry->lease : absent(held.epoch_floor);
    if (released(proposed)) {
      if (entry && entry->lease->epoch < proposed.epoch) {
        held.epoch_floor = std::max(held.epoch_floor, proposed.epoch);
        (void)held.table.erase(name);
        joined.standing = absent(held.epoch_floor);
      } else {
        joined.standing = before;
      }
    } else if (!entry && held.table.size() >= LeaseSpace::max_leases) {
      joined.standing = before;
      joined.failure = "this node holds " + std::to_string(held.table.size()) + " leases, the most it takes a new name at";
    } else if (entry && entry->lease->epoch >= proposed.epoch) {
      joined.standing = before;
    } else {
      auto granted = proposed;
      // A maximum of 2^64 - 1 epochs is not reached by adding one to a floor.
      granted.epoch = std::max(granted.epoch, held.epoch_floor + 1);
      joined.standing = held.table.join(LeaseEntry{name, granted, 0, std::nullopt, 0}).lease;
    }
  }
  boost::asio::post(executor, [done = std::move(done), joined = std::move(joined)]() mutable { done(std::move(joined)); });
}

}  // namespace dagda::lease
