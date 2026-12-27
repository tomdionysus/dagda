//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <vector>

#include "dagda/export.h"
#include "dagda/store/object_id.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_source.h"

namespace dagda::store {

// A per-object mutex a writer holds across that object's device I/O, so
// waiting for it is waiting on that I/O: a no-I/O region may not take it.
// Keeps the mutex alive and held for the guard's lifetime.
class DAGDA_EXPORT ObjectLock {
 public:
  explicit ObjectLock(std::shared_ptr<dannan::contract::IoMutex> mutex) DANNAN_EXCLUDES(dannan::contract::no_io)
      : _mutex(std::move(mutex)), _guard(_mutex->native()) {}
  ObjectLock(const ObjectLock&) = delete;
  ObjectLock& operator=(const ObjectLock&) = delete;

 private:
  std::shared_ptr<dannan::contract::IoMutex> _mutex;
  std::lock_guard<std::mutex> _guard;
};

// One store's per-object mutexes, so physical work on unrelated objects does
// not serialise behind the store's index mutex. An entry lives while someone
// holds its mutex and is forgotten after. Thread-safe; waits on nothing.
class DAGDA_EXPORT ObjectLocks {
 public:
  std::shared_ptr<dannan::contract::IoMutex> mutex(const ObjectId& id) const {
    dannan::contract::Lock lock(_map_mutex);
    if (auto found = _mutexes.find(id); found != _mutexes.end()) {
      if (auto existing = found->second.lock()) return existing;
      _mutexes.erase(found);
    }
    auto created = std::make_shared<dannan::contract::IoMutex>();
    _mutexes[id] = created;
    if (_mutexes.size() > sweep_above) std::erase_if(_mutexes, [](const auto& item) { return item.second.expired(); });
    return created;
  }

 private:
  static constexpr size_t sweep_above = 4096;
  mutable dannan::contract::Mutex _map_mutex;
  mutable std::map<ObjectId, std::weak_ptr<dannan::contract::IoMutex>> _mutexes DANNAN_GUARDED_BY(_map_mutex);
};

class ClaimLocks;

// A delete's leave to go (Macha 0.92.4): `claimed()` when a claim stood at the
// check, so the delete must not go; otherwise the id is marked until this goes.
class DAGDA_EXPORT ClaimDeletion {
 public:
  ClaimDeletion() = default;
  ClaimDeletion(ClaimDeletion&& other) noexcept : _locks(other._locks), _id(other._id), _claimed(other._claimed) { other._locks = nullptr; }
  ClaimDeletion& operator=(ClaimDeletion&&) = delete;
  ClaimDeletion(const ClaimDeletion&) = delete;
  ClaimDeletion& operator=(const ClaimDeletion&) = delete;
  inline ~ClaimDeletion();
  bool claimed() const noexcept { return _claimed; }

 private:
  friend class ClaimLocks;
  ClaimLocks* _locks = nullptr;
  ObjectId _id{};
  bool _claimed = false;
};

// One node's guard over each object's claims against its copy, so no claim
// lands between a delete's check that none stands and the delete. A claim's
// presence check and its journal write hold the object's stripe. A delete holds
// it only to check and to mark the id, then unlinks under the mark alone, so a
// claim path never waits on the DATA device: a claim that arrives meanwhile
// finds the mark and treats the object as not present. Striped by the id's
// first byte; a batch takes its stripes in ascending order, so two batches never
// deadlock. Holders wait on the state device. Thread-safe.
class DAGDA_EXPORT ClaimLocks {
 public:
  // A batch may hold every stripe at once, so the count stays well under the 64 locks a thread
  // may hold before TSan's deadlock detector gives up.
  static constexpr size_t stripes = 32;

  class Guard {
   public:
    Guard(Guard&&) noexcept = default;
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;
    // The stripes it holds.
    size_t held() const noexcept { return _held.size(); }

   private:
    friend class ClaimLocks;
    Guard() = default;
    std::vector<std::unique_lock<std::mutex>> _held;
  };

  // Under the id's stripe: whether a delete has it.
  bool deleting(const ObjectId& id) const {
    dannan::contract::Lock lock(_deleting_mutex);
    return _deleting.contains(id);
  }

  // Under the id's stripe: marks it until the result goes.
  ClaimDeletion begin_deleting(const ObjectId& id) {
    {
      dannan::contract::Lock lock(_deleting_mutex);
      _deleting.insert(id);
    }
    ClaimDeletion out;
    out._locks = this;
    out._id = id;
    return out;
  }

  /// Waits, holding no stripe, until no delete has the id; false once `time` is at `end` and one still
  /// has. Another may mark it as this returns: the caller looks again under the stripe.
  bool await_delete(const ObjectId& id, const dannan::contract::TimeSource& time, dannan::contract::TimePoint end) DANNAN_EXCLUDES(dannan::contract::no_io) {
    dannan::contract::Lock lock(_deleting_mutex);
    ++_waiting;
    bool gone = !_deleting.contains(id);
    for (auto now = time.now(); !gone && now < end; now = time.now()) {
      const auto left = std::max(std::chrono::duration_cast<std::chrono::milliseconds>(end - now), std::chrono::milliseconds(1));
      // A source that is not the real clock moves without waking this: look often.
      _undeleted.wait_for(lock.native(), time.wake_within(left));
      gone = !_deleting.contains(id);
    }
    --_waiting;
    return gone;
  }

  /// How many wait in await_delete() now.
  size_t waiting() const {
    dannan::contract::Lock lock(_deleting_mutex);
    return _waiting;
  }

  // Takes the id's stripe, asks `claimed`, and marks it if not; the stripe is
  // let go before this returns. Waits on what `claimed` waits on.
  template <typename Check>
  ClaimDeletion deletion(const ObjectId& id, Check&& claimed) DANNAN_EXCLUDES(dannan::contract::no_io) {
    const auto guard = lock(std::span<const ObjectId>(&id, 1));
    if (claimed()) {
      ClaimDeletion out;
      out._claimed = true;
      return out;
    }
    return begin_deleting(id);
  }

  // Ids a batch holds its stripes for at once: one claim journal frame's worth,
  // as Macha's retention writes them, so the guard parts cost no extra journal sync.
  static constexpr size_t batch_ids = 65536;

  // Calls `step` on `ids` a sub-batch at a time, each under its stripes alone
  // and in stripe order, so a large publication holds only part of the guard
  // at a time and others get through between. Stops at the first step that
  // returns false, and returns false; what earlier steps did stands, a claim
  // being safe to have made and safe to make again.
  template <typename Step>
  bool in_batches(std::span<const ObjectId> ids, Step&& step, size_t batch = batch_ids) DANNAN_EXCLUDES(dannan::contract::no_io) {
    std::vector<ObjectId> sorted(ids.begin(), ids.end());
    std::sort(sorted.begin(), sorted.end(), [](const ObjectId& a, const ObjectId& b) {
      const auto stripe_a = a.bytes[0] % stripes;
      const auto stripe_b = b.bytes[0] % stripes;
      return stripe_a != stripe_b ? stripe_a < stripe_b : a < b;
    });
    for (size_t begin = 0; begin < sorted.size(); begin += batch) {
      const std::span<const ObjectId> part(sorted.data() + begin, std::min(batch, sorted.size() - begin));
      const auto guard = lock(part);
      if (!step(part)) return false;
    }
    return true;
  }

  // Every stripe `ids` fall in, held until the guard goes.
  Guard lock(std::span<const ObjectId> ids) DANNAN_EXCLUDES(dannan::contract::no_io) {
    std::array<bool, stripes> wanted{};
    for (const auto& id : ids) wanted[id.bytes[0] % stripes] = true;
    Guard guard;
    for (size_t stripe = 0; stripe < stripes; ++stripe)
      if (wanted[stripe]) guard._held.emplace_back(_stripes[stripe].native());
    return guard;
  }

 private:
  friend class ClaimDeletion;
  void end_deleting(const ObjectId& id) noexcept {
    dannan::contract::Lock lock(_deleting_mutex);
    if (const auto found = _deleting.find(id); found != _deleting.end()) _deleting.erase(found);
    if (_waiting) _undeleted.notify_all();
  }

  std::array<dannan::contract::IoMutex, stripes> _stripes;
  mutable dannan::contract::Mutex _deleting_mutex;
  // A multiset: two deletes of one id at once each hold a mark, so the first to
  // finish does not end the second's.
  std::multiset<ObjectId> _deleting DANNAN_GUARDED_BY(_deleting_mutex);
  size_t _waiting DANNAN_GUARDED_BY(_deleting_mutex) = 0;
  std::condition_variable _undeleted;
};

inline ClaimDeletion::~ClaimDeletion() {
  if (_locks) _locks->end_deleting(_id);
}

}  // namespace dagda::store
