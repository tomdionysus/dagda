//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//
#pragma once

#include <atomic>
#include <thread>
#include <utility>

#include "dannan/contract/thread_safety.h"

namespace dagda::heads {

/// The fence between one watch's notices and its withdrawal: once close() returns, the notice is
/// not run again. Each notice is delivered through run(), as its own posted closure; close() waits
/// for a notice of this watch running on another thread to return, and never for one it is called
/// from. run() is never called with another of Dagda's locks held. close() is called with none held but
/// the caught-up tracker's hold, which is taken before a gate and never inside one: a notice that needs
/// it posts. Its mutex is an I/O mutex: a consumer's notice may do I/O, so a region that
/// does none may not wait on it. Thread-safe.
class WatchGate {
 public:
  /// Runs `notice` unless closed. Waits as locks: on close(), or on this watch's notice on another
  /// thread.
  template <class F>
  void run(F&& notice) DANNAN_EXCLUDES(_mutex) {
    dannan::contract::Lock lock(_mutex);
    if (_closed.load(std::memory_order_acquire)) return;
    _running.store(std::this_thread::get_id(), std::memory_order_release);
    struct Clear {
      std::atomic<std::thread::id>& running;
      ~Clear() { running.store(std::thread::id{}, std::memory_order_release); }
    } clear{_running};
    std::forward<F>(notice)();
  }

  /// Nothing more is run once it returns. Waits as locks, for this watch's notice running on another
  /// thread; called from inside that notice, it waits on nothing. Idempotent.
  void close() DANNAN_EXCLUDES(_mutex) {
    if (_running.load(std::memory_order_acquire) == std::this_thread::get_id()) {
      // From inside the notice, on the thread that holds the gate: nothing to wait for.
      _closed.store(true, std::memory_order_release);
      return;
    }
    dannan::contract::Lock lock(_mutex);
    _closed.store(true, std::memory_order_release);
  }

  bool closed() const noexcept { return _closed.load(std::memory_order_acquire); }

 private:
  dannan::contract::IoMutex _mutex;
  std::atomic<bool> _closed{false};
  // The thread running the notice, none between notices: how close() knows it is called from it.
  std::atomic<std::thread::id> _running{};
};

}  // namespace dagda::heads
