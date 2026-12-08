//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "dagda/export.h"
#include "dagda/heads/register_map.h"
#include "dagda/heads/sealed_file.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/sched/work.h"

namespace dagda::heads {

/// The register spaces opened on this node through the context's registers(), each with the
/// map it was opened with: what a register call reads its space through, and what the node's
/// collector asks of every register space (RegisterReachability). The node owns one and hands
/// it to both; it holds no space, only the maps.
///
/// Thread-safe; every operation waits on its own lock alone.
class DAGDA_EXPORT RegisterSpaces {
 public:
  /// Every operation is thread-safe.
  static constexpr dannan::sched::ThreadSafety safety = dannan::sched::ThreadSafety::thread_safe;

  /// One space and its map.
  using Entry = std::pair<SpaceId, std::shared_ptr<const RegisterMap>>;

  /// Keeps `map` for `space` unless the space has one already, which stays: the first options a
  /// space was opened with here are its map's. True when `map` was kept.
  bool try_add(const SpaceId& space, std::shared_ptr<const RegisterMap> map) DANNAN_EXCLUDES(_mutex);
  /// The map `space` was opened with here; null for none.
  std::shared_ptr<const RegisterMap> find(const SpaceId& space) const DANNAN_EXCLUDES(_mutex);
  /// Every space and its map, in id order, as they stand now.
  std::vector<Entry> snapshot() const DANNAN_EXCLUDES(_mutex);

 private:
  mutable dannan::contract::Mutex _mutex;
  std::map<SpaceId, std::shared_ptr<const RegisterMap>> _maps DANNAN_GUARDED_BY(_mutex);
};

}  // namespace dagda::heads
