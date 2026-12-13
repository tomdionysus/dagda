//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "dagda/export.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/net/client.h"
#include "dannan/net/session.h"

namespace dagda::contract {

/// Counts the outcomes given to the waits that share it, so that one thread can take the answers of
/// several calls as they come. Thread-safe.
class CallArrivals {
 public:
  /// One more outcome was given.
  void note() {
    {
      std::lock_guard lock(_mutex);
      ++_count;
    }
    _noted.notify_all();
  }
  /// How many were given so far. Waits on nothing.
  size_t count() const {
    std::lock_guard lock(_mutex);
    return _count;
  }
  /// Waits until more than `seen` were given: while a call that shares this is outstanding, at most
  /// that call's deadline, or until a stop.
  void wait_past(size_t seen) const {
    std::unique_lock lock(_mutex);
    _noted.wait(lock, [&] { return _count > seen; });
  }

 private:
  mutable std::mutex _mutex;
  mutable std::condition_variable _noted;
  size_t _count = 0;
};

/// One call's outcome, given once: by the call's completion, or by a stop before it. A waiter
/// sleeps until one of them gives it, and wakes for nothing else.
class DAGDA_EXPORT CallWait {
 public:
  CallWait() = default;
  /// `arrivals`, when given, is told once the outcome is.
  explicit CallWait(std::shared_ptr<CallArrivals> arrivals) : _arrivals(std::move(arrivals)) {}

  /// The first outcome given stands; a later one is dropped.
  void give(dannan::net::CallOutcome outcome) {
    {
      std::lock_guard lock(_mutex);
      if (_outcome) return;
      _outcome = std::move(outcome);
    }
    _given.notify_all();
    if (_arrivals) _arrivals->note();
  }
  /// Whether an outcome has been given. Waits on nothing.
  bool given() const {
    std::lock_guard lock(_mutex);
    return _outcome.has_value();
  }
  /// Waits until given. The call's own deadline, or a stop, gives it.
  dannan::net::CallOutcome wait() {
    std::unique_lock lock(_mutex);
    _given.wait(lock, [&] { return _outcome.has_value(); });
    return *_outcome;
  }
  /// Waits at most `bound`; nothing when not given by then.
  std::optional<dannan::net::CallOutcome> wait_for(std::chrono::milliseconds bound) {
    std::unique_lock lock(_mutex);
    if (!_given.wait_for(lock, bound, [&] { return _outcome.has_value(); })) return std::nullopt;
    return *_outcome;
  }

 private:
  const std::shared_ptr<CallArrivals> _arrivals;
  mutable std::mutex _mutex;
  std::condition_variable _given;
  std::optional<dannan::net::CallOutcome> _outcome;
};

/// The calls to peers a component is waiting on, so that a stop ends them (law 4: a stop never waits
/// out a call to a peer that does not answer). A stop gives each waiter its outcome itself, as
/// stopping, and cancels the call: no waiter polls a flag, and none depends on an executor running
/// to hear of the stop (a simulated world steps its executor only when its test does).
///
/// Thread-safe; nothing here waits.
class DAGDA_EXPORT InFlightCalls {
 public:
  /// `stopping` is the failure a waiter is given when the stop ends its call.
  explicit InFlightCalls(std::string stopping) : _stopping(std::move(stopping)) {}

  /// Registers a call placed and its wait. Already stopped: the wait is given the stop at once and
  /// the call cancelled.
  void add(const std::shared_ptr<dannan::net::CallHandle>& call, const std::shared_ptr<CallWait>& wait) DANNAN_EXCLUDES(_mutex) {
    {
      dannan::contract::Lock lock(_mutex);
      if (!_stopped) {
        _calls.emplace(wait.get(), std::make_pair(call, wait));
        return;
      }
    }
    end(call, wait);
  }
  /// The wait has its outcome.
  void remove(const std::shared_ptr<CallWait>& wait) DANNAN_EXCLUDES(_mutex) {
    dannan::contract::Lock lock(_mutex);
    _calls.erase(wait.get());
  }
  /// Ends every call registered, and every one registered after. Idempotent.
  void stop() DANNAN_EXCLUDES(_mutex) {
    std::vector<std::pair<std::shared_ptr<dannan::net::CallHandle>, std::shared_ptr<CallWait>>> calls;
    {
      dannan::contract::Lock lock(_mutex);
      _stopped = true;
      for (auto& [_, call] : _calls) calls.push_back(std::move(call));
      _calls.clear();
    }
    for (const auto& [call, wait] : calls) end(call, wait);
  }
  /// Whether stop() has been called.
  bool stopped() const DANNAN_EXCLUDES(_mutex) {
    dannan::contract::Lock lock(_mutex);
    return _stopped;
  }
  /// What a waiter is given when the stop ends its call.
  const std::string& stopping() const noexcept { return _stopping; }

 private:
  void end(const std::shared_ptr<dannan::net::CallHandle>& call, const std::shared_ptr<CallWait>& wait) const {
    if (wait) wait->give(dannan::net::CallOutcome{std::nullopt, _stopping, {}});
    if (call) call->cancel();
  }

  const std::string _stopping;
  mutable dannan::contract::Mutex _mutex;
  bool _stopped DANNAN_GUARDED_BY(_mutex) = false;
  std::map<const CallWait*, std::pair<std::shared_ptr<dannan::net::CallHandle>, std::shared_ptr<CallWait>>> _calls DANNAN_GUARDED_BY(_mutex);
};

}  // namespace dagda::contract
