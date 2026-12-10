//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "dagda/store/io_pressure.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_source.h"
#include "dannan/sched/class_waits.h"
#include "dannan/sched/work.h"
#include "dannan/status/log.h"

// Admission of work on this node's devices (requirements S11, S20 and
// section 7 item 4; Macha's cluster/data_work.hpp): the DATA credit arbiter,
// which hands DATA work byte credit by class, and the device I/O reserve,
// which keeps a share of the device's concurrent operations that only
// control work may take. CONTROL never enters the DATA credit arbiter; it
// enters the reserve, whose DATA share leaves it room.
namespace dagda::store {

/// Macha's dht.data_credit_no_progress_deadline_ms default.
inline constexpr std::chrono::milliseconds default_no_progress{120000};

/// Provenance and bounds for DATA-plane work (Macha's DataWorkContext): a
/// class other than control, a deadline on the injected time, a cancellation,
/// and a no-progress budget distinct from the deadline: slow work is not
/// cancelled, but work not moving at all fails. The counter is shared by a
/// pipeline's workers, so progress anywhere re-arms the window.
class DataWorkContext : public dannan::sched::WorkContext {
 public:
  /// Throws std::invalid_argument for the control frame: control work never
  /// enters the DATA arbiter (law 1).
  explicit DataWorkContext(dannan::sched::FrameType frame = dannan::sched::FrameType::loader, uint64_t quantum_bytes = 0,
                           dannan::contract::TimePoint deadline = {}, std::atomic_bool* cancelled = nullptr, const std::atomic_uint64_t* progress = nullptr,
                           std::chrono::milliseconds no_progress_budget = {});

  /// Present only when the caller supplied both a counter and a budget.
  const std::atomic_uint64_t* progress() const noexcept { return _no_progress_budget.count() ? _progress : nullptr; }
  /// How long the work may go without progress; zero for none.
  std::chrono::milliseconds no_progress_budget() const noexcept { return _no_progress_budget; }
  /// The bytes the caller works in at a time; zero when it did not say.
  uint64_t quantum_bytes() const noexcept { return _quantum_bytes; }

 private:
  uint64_t _quantum_bytes = 0;
  const std::atomic_uint64_t* _progress = nullptr;
  std::chrono::milliseconds _no_progress_budget{};
};

/// Macha's figures, "viewer" named foreground as Dannan names the class.
struct DataResourceStats {
  /// The credit there is, in bytes.
  uint64_t capacity_bytes = 0;
  /// Of it, what only foreground work may take.
  uint64_t foreground_reserve_bytes = 0;
  /// Credit held now.
  uint64_t used_bytes = 0;
  /// The most held at once.
  uint64_t peak_used_bytes = 0;
  /// Foreground leases given.
  uint64_t foreground_admissions = 0;
  /// Loader leases given.
  uint64_t loader_admissions = 0;
  /// Speculative leases given.
  uint64_t speculative_admissions = 0;
  /// Foreground requests that had to wait.
  uint64_t foreground_waits = 0;
  /// Loader requests that had to wait.
  uint64_t loader_waits = 0;
  /// Speculative requests that had to wait.
  uint64_t speculative_waits = 0;
  /// Waits a stop, a cancellation or a deadline ended; no_progress_failures are counted apart.
  uint64_t cancelled_waits = 0;
  /// Background effort ceiling and its use (loader and speculative leases).
  uint64_t background_limit = 0;
  /// Loader and speculative leases held now.
  uint64_t background_active = 0;
  /// The most of them held at once.
  uint64_t peak_background_active = 0;
  /// Device pressure, so an operator can see why a loader slowed.
  bool device_pressured = false;
  /// The device's mean service time, in microseconds.
  uint64_t device_service_us = 0;
  /// Its worst of late, in microseconds.
  uint64_t device_worst_us = 0;
  /// Actual over expected service time, percent (100: as expected for the
  /// operations' size).
  uint64_t device_slowdown_percent = 0;
  /// How often the device came under pressure.
  uint64_t device_pressure_onsets = 0;
  /// Work the pressure gate turned away; with the onsets, tells a
  /// deliberately throttled loader from an unwell node.
  uint64_t pressure_refusals = 0;
  /// Waits that gave up with no release anywhere in the arbiter.
  uint64_t no_progress_failures = 0;
};

/// Event-driven byte admission at blocking DATA resource boundaries (Macha's
/// DataResourceArbiter). Lower classes may borrow all capacity except the
/// foreground reserve, and a waiting foreground request closes lower-class
/// admission until it is served. Admission also consults measured device
/// service time and refuses loader and speculative work while the disk is
/// slow; foreground work is never refused for pressure (law 2), and under
/// pressure min_background leases are still admitted, so background work
/// trickles rather than stops (laws 3 and 4). CONTROL does not enter it.
///
/// Every wait has a deadline: the work's own, or, without one, the
/// no-progress window, which any release anywhere re-arms, so only a wholly
/// stalled arbiter gives up. Deadlines are on the injected time; a time
/// source that moves other than with the steady clock calls time_advanced().
/// Thread-safe.
class DataResourceArbiter {
 public:
  /// Credit held, given back when it goes.
  class Lease {
   public:
    /// Holds nothing.
    Lease() = default;
    /// Not copied: credit is given back once.
    Lease(const Lease&) = delete;
    /// Not copied: credit is given back once.
    Lease& operator=(const Lease&) = delete;
    /// Takes the other's credit, leaving it none.
    Lease(Lease&& other) noexcept;
    /// Gives back its own credit and takes the other's.
    Lease& operator=(Lease&& other) noexcept;
    /// Gives the credit back.
    ~Lease() { reset(); }
    /// Gives the credit back now; nothing when it holds none.
    void reset();
    /// Whether it holds credit.
    explicit operator bool() const noexcept { return _owner != nullptr; }
    /// The bytes it was given for.
    uint64_t bytes() const noexcept { return _bytes; }

   private:
    friend class DataResourceArbiter;
    Lease(DataResourceArbiter& owner, dannan::sched::FrameType frame, uint64_t bytes) : _owner(&owner), _frame(frame), _bytes(bytes) {}
    DataResourceArbiter* _owner = nullptr;
    dannan::sched::FrameType _frame = dannan::sched::FrameType::speculative;
    uint64_t _bytes = 0;
  };

  /// `foreground_recently_active` answers whether a foreground user is
  /// present though it holds no credit now (playback holds none between
  /// extents): the node's activity clock over its quiet window. Called under
  /// the arbiter's lock; it must not re-enter. Null: credit alone decides.
  /// `background_concurrency` caps concurrent loader and speculative leases
  /// (zero: no cap). Throws std::invalid_argument unless 0 < reserve <
  /// capacity and the no-progress window is positive (no wait is unbounded).
  DataResourceArbiter(uint64_t capacity_bytes, uint64_t foreground_reserve_bytes, uint64_t background_concurrency,
                      std::chrono::milliseconds no_progress_deadline, std::function<bool()> foreground_recently_active = {},
                      std::optional<dannan::status::ScopedLogger> logger = std::nullopt,
                      const dannan::contract::TimeSource& time = dannan::contract::steady_time_source());
  /// Not copied.
  DataResourceArbiter(const DataResourceArbiter&) = delete;
  /// Not copied.
  DataResourceArbiter& operator=(const DataResourceArbiter&) = delete;

  /// The monitor it observed calls it no more.
  ~DataResourceArbiter();

  /// Set once, when the node's DATA store opens, before it admits work. A waiter the
  /// device's pressure turned away looks again when the monitor leaves pressure.
  void observe_device(DiskServiceMonitor* monitor, uint64_t min_background_under_pressure);
  /// How much longer a foreground user counts as present with nothing held, or none
  /// when it does not: the end of `foreground_recently_active`'s window, so a waiter
  /// turned away for that user looks again when the window closes, though nothing is
  /// released. Called under the arbiter's lock; it must not re-enter. Set once, before
  /// the arbiter admits work. Unset, such a waiter looks again every
  /// `presence_poll`, so no refusal outlasts its cause by more.
  void foreground_presence_ends(std::function<std::optional<std::chrono::milliseconds>()> present_for);
  /// How often such a waiter looks again when nothing says when the user's presence ends.
  static constexpr std::chrono::milliseconds presence_poll{100};

  /// Waits for credit to the work's deadline or the no-progress window;
  /// nothing when it gives up, is cancelled, or the arbiter stops. Nothing at
  /// once for more than the class may ever hold. Throws std::invalid_argument
  /// for control work. Waits on other holders' releases.
  std::optional<Lease> acquire(const DataWorkContext& work, uint64_t bytes);
  /// Admits now or never; waits on nothing.
  std::optional<Lease> try_acquire(const DataWorkContext& work, uint64_t bytes);
  /// The most a class may ever hold: the whole capacity for foreground work, what the
  /// reserve leaves for the rest.
  uint64_t class_capacity(dannan::sched::FrameType frame) const noexcept;
  /// Refuses new leases and wakes every waiter. Idempotent.
  void stop();
  /// The figures now.
  DataResourceStats stats() const;
  /// The injected time moved other than with the steady clock: deadlines are
  /// looked at again.
  void time_advanced();
  /// The time a work's deadline is set on.
  dannan::contract::TimePoint now() const { return _time.now(); }
  /// The window given at construction.
  std::chrono::milliseconds no_progress_deadline() const noexcept { return _no_progress_deadline; }

 private:
  static bool foreground(dannan::sched::FrameType frame) noexcept;
  static uint64_t charge(uint64_t bytes) noexcept { return bytes ? bytes : 1; }
  // `refused_for_pressure` says whether a refusal was the pressure gate's;
  // callers count it once per waiter.
  bool available_locked(dannan::sched::FrameType frame, uint64_t bytes, bool* refused_for_pressure) const DANNAN_REQUIRES(_mutex);
  Lease admit_locked(dannan::sched::FrameType frame, uint64_t bytes) DANNAN_REQUIRES(_mutex);
  void release(dannan::sched::FrameType frame, uint64_t bytes);

  const uint64_t _capacity_bytes;
  const uint64_t _foreground_reserve_bytes;
  const uint64_t _background_concurrency;
  const std::chrono::milliseconds _no_progress_deadline;
  const std::function<bool()> _foreground_recently_active;
  // A wait abandoned for no progress is logged here, when given.
  const std::optional<dannan::status::ScopedLogger> _logger;
  const dannan::contract::TimeSource& _time;

  mutable dannan::contract::Mutex _mutex;
  std::condition_variable_any _changed;
  // Null where no device is measured.
  const DiskServiceMonitor* _monitor DANNAN_GUARDED_BY(_mutex) = nullptr;
  std::function<std::optional<std::chrono::milliseconds>()> _foreground_present_for DANNAN_GUARDED_BY(_mutex);
  // What the monitor calls when it leaves pressure: this arbiter while it lives, so a
  // monitor that outlives it calls nothing (lock order: its mutex, then the arbiter's).
  struct Wakeup {
    std::mutex mutex;
    DataResourceArbiter* arbiter = nullptr;
  };
  const std::shared_ptr<Wakeup> _wakeup = std::make_shared<Wakeup>();
  uint64_t _min_background_under_pressure DANNAN_GUARDED_BY(_mutex) = 1;
  uint64_t _used_bytes DANNAN_GUARDED_BY(_mutex) = 0;
  uint64_t _lower_used_bytes DANNAN_GUARDED_BY(_mutex) = 0;
  uint64_t _lower_active DANNAN_GUARDED_BY(_mutex) = 0;
  uint64_t _peak_lower_active DANNAN_GUARDED_BY(_mutex) = 0;
  uint64_t _peak_used_bytes DANNAN_GUARDED_BY(_mutex) = 0;
  bool _stopping DANNAN_GUARDED_BY(_mutex) = false;
  uint64_t _foreground_admissions DANNAN_GUARDED_BY(_mutex) = 0;
  uint64_t _loader_admissions DANNAN_GUARDED_BY(_mutex) = 0;
  uint64_t _speculative_admissions DANNAN_GUARDED_BY(_mutex) = 0;
  uint64_t _pressure_refusals DANNAN_GUARDED_BY(_mutex) = 0;
  // Who waits, by class, and how each wait ended.
  dannan::sched::ClassWaits _waits DANNAN_GUARDED_BY(_mutex);
};

/// What a device admits at once, and how much of it only control work may
/// take (section 7 item 4). New: Macha has no such reserve.
struct IoReserveOptions {
  /// Device operations in flight at once, every class together.
  size_t slots = 8;
  /// Of those, how many DATA work may never take: always free for control
  /// work (state journals, claims, head commits, CONTROL objects), so a
  /// loader saturating DATA cannot queue a commit behind it.
  size_t control_reserve = 2;
};

/// The reserve's figures: the bounds, what is in flight now, and counts since the start.
struct IoReserveStats {
  /// Operations admitted at once.
  size_t slots = 0;
  /// Of those, what DATA may never take.
  size_t control_reserve = 0;
  /// DATA slots held now.
  size_t data_in_flight = 0;
  /// Control slots held now.
  size_t control_in_flight = 0;
  /// The most DATA slots held at once.
  size_t peak_data_in_flight = 0;
  /// The most control slots held at once.
  size_t peak_control_in_flight = 0;
  /// DATA slots given.
  uint64_t data_admissions = 0;
  /// Control slots given.
  uint64_t control_admissions = 0;
  /// Admissions that had to wait for a slot, by class.
  uint64_t data_waits = 0;
  /// As data_waits, for control work.
  uint64_t control_waits = 0;
  /// Waits that ended without a slot (deadline, cancellation, stop).
  uint64_t data_refusals = 0;
  /// As data_refusals, for control work.
  uint64_t control_refusals = 0;
};

/// The device I/O reserve: a count of operations in flight on the node's
/// devices, of which DATA work holds at most `slots - control_reserve` and
/// control work any free one. A control request never waits behind DATA:
/// while one waits, DATA admission is closed, and DATA can never fill the
/// reserve. So a control operation waits at most for other control work, and
/// shares the device with at most the DATA share's operations: that is the
/// bound a commit or a claim sees under a saturating loader. A slot is held
/// across one device operation only, never across a peer's answer.
///
/// One per node, over the devices its stores share (the state path, the
/// control store and the DATA backends), as Macha's monitor is one per pool.
/// Every wait has a deadline. Thread-safe.
class IoReserve {
 public:
  /// One operation's place on the device, given back when it goes.
  class Slot {
   public:
    /// Holds nothing.
    Slot() = default;
    /// Not copied: a place is given back once.
    Slot(const Slot&) = delete;
    /// Not copied: a place is given back once.
    Slot& operator=(const Slot&) = delete;
    /// Takes the other's place, leaving it none.
    Slot(Slot&& other) noexcept : _owner(std::exchange(other._owner, nullptr)), _control(other._control) {}
    /// Gives back its own place and takes the other's.
    Slot& operator=(Slot&& other) noexcept;
    /// Gives the place back.
    ~Slot() { reset(); }
    /// Gives the place back now; nothing when it holds none.
    void reset();
    /// Whether it holds a place.
    explicit operator bool() const noexcept { return _owner != nullptr; }

   private:
    friend class IoReserve;
    Slot(IoReserve& owner, bool control) : _owner(&owner), _control(control) {}
    IoReserve* _owner = nullptr;
    bool _control = false;
  };

  /// Throws std::invalid_argument for no slots, or a reserve that leaves
  /// DATA none (discipline 5: a share smaller than one operation is not a
  /// share).
  explicit IoReserve(IoReserveOptions options = {}, const dannan::contract::TimeSource& time = dannan::contract::steady_time_source());
  /// Not copied.
  IoReserve(const IoReserve&) = delete;
  /// Not copied.
  IoReserve& operator=(const IoReserve&) = delete;

  /// A DATA slot: waits up to `wait`, or to the work's deadline if sooner,
  /// and while control work waits. Nothing when cancelled, past either, or
  /// stopped.
  std::optional<Slot> data(const DataWorkContext& work, std::chrono::milliseconds wait);
  /// data() with no wait.
  std::optional<Slot> try_data(const DataWorkContext& work);
  /// A control slot: any free slot, the reserve included; waits only behind
  /// other control work, up to `wait`.
  std::optional<Slot> control(std::chrono::milliseconds wait);
  /// control() with no wait.
  std::optional<Slot> try_control();

  /// Refuses new slots and wakes every waiter. Idempotent.
  void stop();
  /// The figures now.
  IoReserveStats stats() const;
  /// The most slots DATA may hold at once.
  size_t data_share() const noexcept { return _options.slots - _options.control_reserve; }
  /// The injected time moved other than with the steady clock: deadlines are looked at again.
  void time_advanced();

 private:
  void release(bool control);

  const IoReserveOptions _options;
  const dannan::contract::TimeSource& _time;
  mutable dannan::contract::Mutex _mutex;
  std::condition_variable_any _changed;
  size_t _data DANNAN_GUARDED_BY(_mutex) = 0;
  size_t _control DANNAN_GUARDED_BY(_mutex) = 0;
  bool _stopping DANNAN_GUARDED_BY(_mutex) = false;
  IoReserveStats _stats DANNAN_GUARDED_BY(_mutex);
  dannan::sched::ClassWaits _waits DANNAN_GUARDED_BY(_mutex);
};

/// DATA credit and a DATA device slot, held together across one device
/// operation, never across a peer's answer.
struct DataAdmission {
  /// The credit; none without an arbiter.
  std::optional<DataResourceArbiter::Lease> credit;
  /// The device slot; none without a reserve.
  std::optional<IoReserve::Slot> io;
};

/// The wait of a caller that named no deadline.
inline constexpr std::optional<std::chrono::milliseconds> no_caller_deadline = std::nullopt;

/// Admits DATA work of `frame` for `bytes` on this node's devices: credit,
/// then a slot. `wait` is the caller's own deadline, each waited for up to it;
/// zero tries once. With no_caller_deadline the credit wait runs under the
/// arbiter's no-progress window, as Macha's does, and the slot is waited for
/// one such window. An object larger than its class may ever hold is charged the
/// whole of that, so it is admitted alone. A null arbiter or reserve admits at once. Nothing when
/// either refuses. Throws std::invalid_argument for the control frame.
std::optional<DataAdmission> admit_data(DataResourceArbiter* credit, IoReserve* io, dannan::sched::FrameType frame, uint64_t bytes,
                                        std::optional<std::chrono::milliseconds> wait, std::atomic_bool* cancelled = nullptr);
/// A control slot, waited for up to `wait`; an empty slot when there is no
/// reserve.
std::optional<IoReserve::Slot> admit_control(IoReserve* io, std::chrono::milliseconds wait);

}  // namespace dagda::store
