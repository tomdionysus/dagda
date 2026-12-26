//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>

#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_source.h"
#include "dannan/sched/class_waits.h"
#include "dannan/sched/work.h"

namespace dagda::store {

/// @brief Dannan's ClassWaits with an order within each class: the DATA credit arbiter's waits.
///
/// A class's waiters are admitted in the order they came (the maintainer's ruling,
/// 2026-12-15). One that does not fit holds back later, smaller waiters of its class
/// until it fits or its own bound ends it, so smaller work coming and going cannot pass
/// it over; a head that leaves without admission passes the queue to the next at once.
/// Across classes the caller's rules still decide (a waiting foreground request closes
/// the lower classes, law 2), so the order is the class, then arrival.
///
/// Dannan 0.16.0's ClassWaits orders its own waits, and the device slots are on it. The
/// arbiter stays on this one for what Dannan's does not give, the count of heads that
/// left unadmitted, until Dannan's counts it. Not thread-safe by itself: every call is
/// made holding the one lock the caller passes in, which also guards these figures.
class OrderedWaits {
 public:
  using Outcome = dannan::sched::ClassWaits::Outcome;
  using Bounds = dannan::sched::ClassWaits::Bounds;

  /// @param time the source the bounds' deadlines are on; must outlive this. No default:
  /// the owner injects it.
  explicit OrderedWaits(const dannan::contract::TimeSource* time) : _time(time) {}

  /// @brief Waits until this waiter heads its class's queue and `available()`.
  ///
  /// As ClassWaits::wait: a stop, a cancel or a passed deadline is looked at first;
  /// `available()`, `first_wait()` and `before_sleep(lock)` are called holding the lock;
  /// `stopping()` ends the wait as gave_up; the waiter has left the queue by the time
  /// this returns; `changed` is notified by the caller on each release. A waiter is
  /// admitted at once only when nobody of its class waits; otherwise it joins the
  /// queue's tail, and `available()` is asked only of the head.
  template <typename Lock, typename Changed, typename Stopping, typename Available, typename FirstWait, typename BeforeSleep>
  Outcome wait(Lock& lock, Changed& changed, dannan::sched::WorkClass work, const Bounds& bounds, Stopping stopping, Available available, FirstWait first_wait,
               BeforeSleep before_sleep) DANNAN_NO_THREAD_SAFETY_ANALYSIS {
    auto& queue = _queues[index(work)];
    std::optional<uint64_t> ticket;
    auto window_start = _time->now();
    auto seen = _releases;
    const auto heads = [&] { return ticket ? queue.front() == *ticket : queue.empty(); };
    // Leaves the queue; the next waiter, now perhaps its head, looks at once.
    const auto leave = [&](bool expired) {
      if (!ticket) return;
      if (expired && queue.front() == *ticket) ++_head_expiries;
      queue.erase(std::find(queue.begin(), queue.end(), *ticket));
      --_waiting[index(work)];
      changed.notify_all();
    };
    for (;;) {
      const auto now = _time->now();
      const bool ended = stopping() || (bounds.cancelled && bounds.cancelled->load(std::memory_order_relaxed));
      if (ended || (bounds.deadline != dannan::contract::TimePoint{} && now >= bounds.deadline)) {
        leave(!ended);
        ++_gave_up;
        changed.notify_all();
        return Outcome::gave_up;
      }
      if (heads() && available()) {
        if (ticket) {
          queue.pop_front();
          --_waiting[index(work)];
          changed.notify_all();
        }
        return Outcome::admitted;
      }
      if (!ticket) {
        ticket = _next_ticket++;
        queue.push_back(*ticket);
        ++_waiting[index(work)];
        ++_waits[index(work)];
        first_wait();
      }
      if (before_sleep(lock)) continue;
      auto until = bounds.deadline;
      if (until == dannan::contract::TimePoint{} && bounds.no_progress.count() > 0) {
        if (_releases != seen) {
          seen = _releases;
          window_start = now;
        } else if (now - window_start >= bounds.no_progress) {
          leave(true);
          ++_no_progress;
          changed.notify_all();
          return Outcome::no_progress;
        }
        until = window_start + bounds.no_progress;
      }
      if (until == dannan::contract::TimePoint{} && bounds.cancellation_poll.count() == 0) {
        changed.wait(lock.native());
        continue;
      }
      std::chrono::nanoseconds slice = std::chrono::hours(24);
      if (until != dannan::contract::TimePoint{}) slice = std::max<std::chrono::nanoseconds>(until - now, std::chrono::milliseconds(1));
      if (bounds.cancellation_poll.count() > 0) slice = std::min<std::chrono::nanoseconds>(slice, bounds.cancellation_poll);
      // A source that is not the real clock moves without waking this: look often.
      slice = std::min<std::chrono::nanoseconds>(slice, _time->wake_within(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::hours(24))));
      changed.wait_for(lock.native(), slice);
    }
  }

  /// @brief Something was given back: restarts every no-progress window.
  void released() noexcept { ++_releases; }

  /// @brief Waiters of the class now: its queue's length.
  uint64_t waiting(dannan::sched::WorkClass work) const noexcept { return _waiting[index(work)]; }
  /// @brief Waits of the class begun, ever.
  uint64_t waits(dannan::sched::WorkClass work) const noexcept { return _waits[index(work)]; }
  /// @brief Waits that ended without admission for a stop, a cancel or a deadline.
  uint64_t gave_up() const noexcept { return _gave_up; }
  /// @brief Waits that ended with nothing released anywhere for a whole window.
  uint64_t no_progress() const noexcept { return _no_progress; }
  /// @brief Heads of a queue that left it unadmitted at their deadline or window, passing it on.
  uint64_t head_expiries() const noexcept { return _head_expiries; }
  /// @brief waits() for every class, indexed by WorkClass.
  const std::array<uint64_t, 4>& all_waits() const noexcept { return _waits; }

 private:
  static constexpr size_t index(dannan::sched::WorkClass work) noexcept { return static_cast<size_t>(work); }

  const dannan::contract::TimeSource* const _time;
  std::array<std::deque<uint64_t>, 4> _queues;
  uint64_t _next_ticket = 0;
  std::array<uint64_t, 4> _waiting{};
  std::array<uint64_t, 4> _waits{};
  uint64_t _gave_up = 0;
  uint64_t _no_progress = 0;
  uint64_t _head_expiries = 0;
  uint64_t _releases = 0;
};

}  // namespace dagda::store
