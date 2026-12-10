//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/lease/fence.h"

#include <algorithm>
#include <stdexcept>

namespace dagda::lease {

using dannan::contract::Lock;

namespace {

FenceDecision decide(uint64_t highest, uint64_t epoch) {
  if (epoch < highest) return {false, highest, "epoch " + std::to_string(epoch) + " is below the lease's epoch " + std::to_string(highest)};
  return {true, std::max(highest, epoch), "epoch " + std::to_string(epoch) + " is the lease's"};
}

}  // namespace

FenceDecision fence(const std::optional<Lease>& known, uint64_t epoch) { return decide(known ? known->epoch : 0, epoch); }

EpochFence::EpochFence(EpochFenceOptions options) : _max_names(options.max_names) {
  if (!_max_names) throw std::invalid_argument("epoch fence max_names must be non-zero");
}

EpochFence::Entry& EpochFence::touch_locked(const std::string& name) {
  const auto found = _highest.find(name);
  if (found != _highest.end()) {
    _recent.splice(_recent.begin(), _recent, found->second.recent);
    return found->second;
  }
  // The least recent name is forgotten, as a restart forgets every name: an
  // action under it is then judged as one under a lease never seen, and the
  // floor rises again from the records this node holds.
  if (_highest.size() >= _max_names) {
    _highest.erase(_recent.back());
    _recent.pop_back();
  }
  _recent.push_front(name);
  auto& entry = _highest[name];
  entry.recent = _recent.begin();
  return entry;
}

FenceDecision EpochFence::admit(const std::string& name, uint64_t epoch) {
  Lock lock(_mutex);
  auto& entry = touch_locked(name);
  auto decision = decide(entry.highest, epoch);
  if (epoch > entry.highest) entry.holder = NodeId{};
  entry.highest = decision.highest;
  return decision;
}

FenceDecision EpochFence::admit(const std::string& name, uint64_t epoch, const NodeId& holder) {
  Lock lock(_mutex);
  auto& entry = touch_locked(name);
  auto decision = decide(entry.highest, epoch);
  if (!decision.admitted) return decision;
  if (epoch == entry.highest && entry.holder != NodeId{} && entry.holder != holder)
    return {false, entry.highest, "epoch " + std::to_string(epoch) + " is another holder's, " + dannan::identity::to_string(entry.holder)};
  entry.highest = epoch;
  entry.holder = holder;
  return decision;
}

void EpochFence::observe(const std::string& name, const Lease& lease) {
  Lock lock(_mutex);
  auto& entry = touch_locked(name);
  if (lease.epoch < entry.highest) return;
  // A release names no holder, and nobody acts at the epoch it ended at.
  if (lease.epoch > entry.highest || entry.holder == NodeId{}) entry.holder = lease.holder;
  entry.highest = lease.epoch;
}

std::optional<uint64_t> EpochFence::highest(const std::string& name) const {
  Lock lock(_mutex);
  const auto found = _highest.find(name);
  if (found == _highest.end()) return std::nullopt;
  return found->second.highest;
}

size_t EpochFence::size() const {
  Lock lock(_mutex);
  return _highest.size();
}

}  // namespace dagda::lease
