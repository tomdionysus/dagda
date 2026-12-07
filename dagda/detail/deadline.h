//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <atomic>
#include <boost/asio/strand.hpp>
#include <chrono>
#include <functional>
#include <memory>

#include "dagda/export.h"
#include "dannan/context.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_wait.h"

namespace dagda::detail {

// A TimeWait on the node's clock, `fn` at `after` from now, on a strand of the node's executor of
// its own. Dannan 0.12's TimeWait orders its own handlers only on a strand: its poll() makes its
// timer while cancel()'s handler reads it, and on an io context of several threads, as a node's
// can be, the two ran at once (TSan, 0.5.0's CI). Waits on nothing.
inline std::shared_ptr<dannan::contract::TimeWait> start_wait(dannan::Time& time, std::chrono::milliseconds after, std::function<void()> fn) {
  return dannan::contract::TimeWait::start(boost::asio::make_strand(time.executor()), time.source(), time.source().now() + after, std::move(fn));
}

// A deadline on the node's clock for one asynchronous call: whichever comes first, the call's
// answer or the deadline, answers, and the other is dropped. The wait is cancelled the moment
// the call answers, so it never outlives the call it bounds. Dannan 0.12's Time::after leaves a
// wait polling the node's time source until it fires, after the node has stopped too, and a
// test's clock can be gone by then (TSan, D5's gate, 2026-11-24). Thread-safe; waits on nothing.
class DAGDA_EXPORT Deadline : public std::enable_shared_from_this<Deadline> {
 public:
  static std::shared_ptr<Deadline> make() { return std::shared_ptr<Deadline>(new Deadline()); }

  // Starts the wait: `late` runs once, on the node's executor, at `deadline` from now, unless the
  // call answered first.
  void arm(dannan::Time& time, std::chrono::milliseconds deadline, std::function<void()> late) {
    auto wait = start_wait(time, deadline, [self = shared_from_this(), late = std::move(late)] {
      if (self->answer()) late();
    });
    dannan::contract::Lock lock(_mutex);
    if (_answered.load())
      wait->cancel();
    else
      _wait = std::move(wait);
  }

  // True exactly once, to whichever answers first; the wait is cancelled then.
  bool answer() {
    if (_answered.exchange(true)) return false;
    std::shared_ptr<dannan::contract::TimeWait> wait;
    {
      dannan::contract::Lock lock(_mutex);
      wait = std::move(_wait);
    }
    if (wait) wait->cancel();
    return true;
  }
  bool answered() const noexcept { return _answered.load(); }

 private:
  Deadline() = default;
  std::atomic<bool> _answered{false};
  dannan::contract::Mutex _mutex;
  std::shared_ptr<dannan::contract::TimeWait> _wait DANNAN_GUARDED_BY(_mutex);
};

}  // namespace dagda::detail
