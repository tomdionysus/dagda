//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/repair.h"

#include <algorithm>
#include <stdexcept>
#include <string>

#include "dagda/store/slow_stage.h"
#include "dannan/contract/thread_safety.h"

namespace dagda::store {

using dannan::contract::TimePoint;

// The claim walk's restorer: presence costs nothing, and only a missing
// claimed object, which may be fetched, needs an extent of credit.
class Repair::Restorer final : public ledger::ClaimRestorer {
 public:
  Restorer(DistributedStore& store, double& credit, uint64_t extent, const RepairTrace& trace)
      : _store(store), _credit(credit), _extent(extent), _trace(trace) {}
  Outcome restore(contract::RetentionClass type, const ObjectId& id) override {
    const std::string walked = std::string(type == contract::RetentionClass::data ? "data " : "control ") + to_string(id);
    const auto trace = [&](const char* outcome) {
      if (_trace) _trace("claim-walk", walked + " " + outcome);
    };
    if (_credit < static_cast<double>(_extent)) {
      trace("waiting-for-credit");
      return Outcome::waiting_for_credit;
    }
    const bool restored = type == contract::RetentionClass::data ? _store.ensure_local(id, false) : _store.ensure_control_local(id);
    trace(restored ? "restored" : "not-restored");
    if (!restored) return Outcome::not_restored;
    _credit = std::max(0.0, _credit - static_cast<double>(_extent));
    return Outcome::restored;
  }

 private:
  DistributedStore& _store;
  double& _credit;
  const uint64_t _extent;
  const RepairTrace& _trace;
};

// A throw from either stage must still charge the turn, or its time is never paid for.
Repair::Turn::~Turn() { _repair.finish(*this); }

namespace {
// The most repair's own budget banks or owes.
constexpr std::chrono::seconds own_budget_burst{5};
// The least a turn is charged, so a turn shorter than the clock's step still costs.
constexpr std::chrono::milliseconds least_turn{1};
}  // namespace

Repair::Repair(dannan::Context& context, DistributedStore& store, AvailabilityService& availability, contract::ObjectLedger& ledger, RepairOptions options,
               dannan::status::ActivityClocks* activity, contract::TimeBudget* budget)
    : _context(context),
      _activity(activity ? *activity : context.activity()),
      _store(store),
      _availability(availability),
      _ledger(ledger),
      _options(options),
      _logger(context.logger("dagda.repair")),
      _time(options.time ? *options.time : context.time().source()),
      _own_budget(own_budget_burst),
      _budget(budget ? *budget : _own_budget),
      _promised(options.share.background_reserved),
      _data_walk(contract::RetentionClass::data, &context.observations()),
      _control_walk(contract::RetentionClass::control, &context.observations()),
      _cpu(options.cpu) {
  contract::check(_options.share);
  if (_options.slice.count() <= 0) throw std::invalid_argument("repair's slice is above zero");
}

Repair::~Repair() = default;

bool Repair::peer_foreground_active() const {
  const auto self = _context.identity().id();
  for (const auto& view : _context.telemetry().views(_options.peer_window)) {
    if (!view.fresh || view.telemetry.node_id() == self) continue;
    for (const auto& entry : view.telemetry.traffic()) {
      const auto frame = dannan::sched::decode_frame_type(entry.frame_class);
      if (frame && dannan::sched::work_class(*frame) == dannan::sched::WorkClass::foreground && (entry.in_bytes_per_s || entry.out_bytes_per_s)) return true;
    }
  }
  return false;
}

bool Repair::higher_class_active(const Turn& turn) const {
  auto& activity = _activity;
  return activity.recently_active(dannan::sched::WorkClass::foreground, _options.foreground_quiet) ||
         activity.recently_active(dannan::sched::WorkClass::loader, _options.foreground_quiet) ||
         (turn._reading == PeerReading::as_begun ? turn._peer : peer_foreground_active());
}

RepairGates Repair::gates() const {
  RepairGates out;
  out.ran = _ran.load(std::memory_order_relaxed);
  out.share = _gated_share.load(std::memory_order_relaxed);
  out.quiescent = _gated_quiescent.load(std::memory_order_relaxed);
  out.credit = _gated_credit.load(std::memory_order_relaxed);
  out.last_credit_bytes = _last_credit.load(std::memory_order_relaxed);
  if (const auto owing = _owing.load(std::memory_order_relaxed); owing & 0x100U) out.owing = static_cast<RepairOwing>(owing & 0xFFU);
  out.data_walk_per_mille = _data_walk_at.load(std::memory_order_relaxed);
  out.control_walk_per_mille = _control_walk_at.load(std::memory_order_relaxed);
  if (const auto last = _last_gate.load(std::memory_order_relaxed); last & 0x100U) {
    out.last = static_cast<RepairGate>((last >> 4) & 0xFU);
    out.paced_by = static_cast<uint8_t>(last & 0xFU);
  }
  return out;
}

double Repair::bandwidth() const {
  double out = _store.estimated_network_bps();
  if (out <= 0.0) out = static_cast<double>(_options.initial_bandwidth);
  if (_options.max_bandwidth) out = std::min(out, static_cast<double>(_options.max_bandwidth));
  return out;
}

uint64_t Repair::burst() const {
  const auto extent = static_cast<double>(_options.extent_size);
  auto window = static_cast<double>(_options.max_window_bytes);
  // Under the node's transfer pool, with room for four extents beyond the window: a pool of no
  // bound (a test's own Context) holds nothing and sets no cap.
  if (const auto pool = static_cast<double>(_context.buffers()->bound()); pool > 0) window = std::min(window, pool - 4.0 * extent);
  const auto bound = std::max(extent, window);
  return static_cast<uint64_t>(std::min(bound, std::max(extent, bandwidth() * 5.0)));
}

RepairCredit Repair::earn_credit(TimePoint now, std::optional<std::chrono::milliseconds> when_no_time_passed) {
  // Credit: the link's rate, banked to a burst. The whole of it while nothing of a higher
  // class is present, here or at a peer; while something is, its fraction or the share it is
  // promised, and the budget holds its turns besides (the maintainer, 2026-11-19 and 2026-12-25).
  // Whatever the rest of the process uses, never less than that share.
  _promised = contract::background_share(_options.share, backlog());
  const auto paced = paced_by();
  accrue(now, paced != 0);
  const double link = bandwidth();
  double seconds = _last ? std::chrono::duration<double>(now - *_last).count() : 0.0;
  _last = now;
  if (seconds <= 0.0 && when_no_time_passed) seconds = std::chrono::duration<double>(*when_no_time_passed).count();
  const double cpu_scale = _cpu.scale(seconds, _options.cpu_target);
  const double fraction = paced ? _options.idle_bandwidth_fraction : 1.0;
  const double rate = link * std::max(fraction * cpu_scale, _promised);
  _credit = std::min(static_cast<double>(burst()), _credit + rate * std::max(0.0, seconds));
  return {credit(), rate, seconds};
}

bool Repair::survey(const std::function<void()>& pause) {
  // Never the first: until there is one, repair knows nothing.
  const auto asked = _time.now();
  if (const auto paced = paced_by(); _availability.snapshot() && !may_start(asked, paced)) {
    _availability.defer(asked + turn_wait(asked, paced));
    return false;
  }
  struct Paid {
    Repair& repair;
    const TimePoint begun;
    ~Paid() {
      const auto now = repair._time.now();
      // Asked every pass, and nearly always with nothing to do: only a walk is charged.
      if (now - begun < least_turn || !repair.paced_by()) return;
      repair.accrue(now, true);
      repair._budget.spend(now - begun);
    }
  };
  const Paid paid{*this, _time.now()};
  return _availability.refresh(pause);
}

uint8_t Repair::paced_by() const {
  uint8_t out = 0;
  auto& activity = _activity;
  if (activity.recently_active(dannan::sched::WorkClass::foreground, _options.foreground_quiet)) out |= paced_by_foreground;
  if (activity.recently_active(dannan::sched::WorkClass::loader, _options.foreground_quiet)) out |= paced_by_loader;
  if (peer_foreground_active()) out |= paced_by_peer_foreground;
  return out;
}

contract::BackgroundBacklog Repair::backlog() const {
  auto out = _space;
  const auto last = _availability.snapshot();
  if (!last) return out;
  out.objects = last->copies.objects;
  if (_quiescent && quiet_on(lists())) return out;
  out.below_copies = last->copies.below;
  out.last_copy = last->copies.last_copy;
  return out;
}

bool Repair::quiet_on(const RepairLists& lists) const {
  return lists.inventory == _quiescent_lists[0] && lists.pull == _quiescent_lists[1] && lists.lacks == _quiescent_lists[2];
}

bool Repair::may_start(TimePoint now, uint8_t paced) {
  accrue(now, paced != 0);
  return _budget.open();
}

std::chrono::milliseconds Repair::turn_wait(TimePoint now, uint8_t paced) {
  accrue(now, paced != 0);
  return std::chrono::ceil<std::chrono::milliseconds>(_budget.wait());
}

bool Repair::should_yield(Turn& turn) {
  const auto now = _time.now();
  if (!higher_class_active(turn)) {
    turn._contended_from.reset();
    return false;
  }
  if (!turn._contended_from) {
    turn._contended_from = now;
    turn._ends = now;
  }
  return now >= turn._ends;
}

void Repair::finish(Turn& turn) {
  if (!turn._contended_from || !higher_class_active(turn)) return;
  const auto now = _time.now();
  accrue(now, true);
  _budget.spend(std::max<contract::TimeBudget::Duration>(now - *turn._contended_from, least_turn));
}

void Repair::note_gate(RepairGate gate, uint8_t paced) {
  _last_credit.store(credit(), std::memory_order_relaxed);
  _last_gate.store(static_cast<uint16_t>(0x100U | (static_cast<unsigned>(gate) << 4) | (paced & 0xFU)), std::memory_order_relaxed);
  switch (gate) {
    case RepairGate::ran:
      _ran.fetch_add(1, std::memory_order_relaxed);
      break;
    case RepairGate::share:
      _gated_share.fetch_add(1, std::memory_order_relaxed);
      break;
    case RepairGate::quiescent:
      _gated_quiescent.fetch_add(1, std::memory_order_relaxed);
      break;
    case RepairGate::credit:
      _gated_credit.fetch_add(1, std::memory_order_relaxed);
      break;
  }
}

Repair::Turn Repair::begin_turn(TimePoint now, uint8_t paced, PeerReading reading, unsigned stages) {
  accrue(now, paced != 0);
  const bool peer = (paced & paced_by_peer_foreground) != 0;
  if (!paced) return Turn(*this, reading, peer, std::nullopt, {});
  const auto length = std::max<contract::TimeBudget::Duration>(_options.slice, _budget.slice(stages));
  return Turn(*this, reading, peer, now, now + std::chrono::duration_cast<TimePoint::duration>(length));
}

RepairWalks Repair::claim_walks(Turn&) {
  RepairWalks out;
  const auto extent = std::max<uint64_t>(1, _options.extent_size);
  Restorer restorer(_store, _credit, extent, _options.trace);
  for (auto* walk : {&_data_walk, &_control_walk}) {
    const auto step = walk->step(_ledger, restorer);
    out.examined += step.examined;
    out.missing += step.missing;
    out.restored += step.restored;
    out.waiting_for_credit = out.waiting_for_credit || step.waiting_for_credit;
    out.unfinished = out.unfinished || step.unfinished;
  }
  _walks_restored = out.restored;
  // Ids are hashes, spread evenly: the first bytes of the last one handed out say how far.
  const auto place = [](const ledger::ClaimWalk& walk) -> uint32_t {
    const auto& after = walk.cursor().after;
    return after ? static_cast<uint32_t>(((uint32_t{after->bytes[0]} << 8) | after->bytes[1]) * 1000U >> 16) : 0U;
  };
  _data_walk_at.store(place(_data_walk), std::memory_order_relaxed);
  _control_walk_at.store(place(_control_walk), std::memory_order_relaxed);
  return out;
}

RepairLists Repair::lists() const {
  RepairLists out;
  out.inventory = _ledger.inventory();
  out.pull = _availability.missing_here();
  out.lacks = _availability.peer_lacks();
  out.unavailable = [this](const ObjectId& id) { return _availability.unavailable(id); };
  out.holds = _availability.peer_holds();
  return out;
}

RepairResult Repair::transfer(Turn& turn, const RepairLists& lists) {
  const auto started = _time.now();
  auto out = _store.repair_step(lists, credit(), RepairWindow{burst()}, [&] { return should_yield(turn); });
  // Split by whether a higher class was present as the step ended: repair idle
  // against repair on its share.
  const std::string load = higher_class_active(turn) ? "loaded" : "idle";
  auto& observations = _context.observations();
  observations.record("maintenance.repair.step_us." + load, stage_elapsed_us(_time, started));
  observe(out, load);
  observations.add("maintenance.repair.retained_repairs", _walks_restored);
  log_slow_stage(_logger, _time, "network-repair", started,
                 "bytes=" + std::to_string(out.bytes_transferred) + " retained_repairs=" + std::to_string(_walks_restored) +
                     " push_examined=" + std::to_string(out.push_examined) + " pull_examined=" + std::to_string(out.pull_examined) +
                     " remote_ops=" + std::to_string(out.remote_operations) + " in_flight=" + std::to_string(out.in_flight) +
                     " complete=" + std::to_string(out.complete ? 1 : 0) + " yielded=" + std::to_string(out.yielded ? 1 : 0));
  _walks_restored = 0;
  spend(out);
  return out;
}

void Repair::spend(const RepairResult& out) {
  const double floor = std::min(0.0, _credit);
  _credit = std::max(floor, _credit - static_cast<double>(out.credit_spent)) - static_cast<double>(out.overdrawn);
}

void Repair::observe(const RepairResult& out, const std::string& load) {
  auto& observations = _context.observations();
  observations.add("maintenance.repair.bytes." + load, out.bytes_transferred);
  observations.add("maintenance.repair.push_examined." + load, out.push_examined);
  observations.add("maintenance.repair.pull_examined." + load, out.pull_examined);
}

RepairResult Repair::drain(std::chrono::milliseconds deadline) {
  auto out = _store.repair_drain(deadline);
  spend(out);
  // What landed is recorded as a step's is, split by whether a higher class is present.
  observe(out, paced_by() ? "loaded" : "idle");
  return out;
}

RepairSettled Repair::settle(const RepairWalks& walks, const RepairResult& step) {
  const auto owes = [&](RepairOwing owing, RepairSettled settled) {
    _owing.store(static_cast<uint16_t>(0x100U | static_cast<unsigned>(owing)), std::memory_order_relaxed);
    return settled;
  };
  if (step.credit_limited) return owes(RepairOwing::credit, RepairSettled::credit);
  if (step.yielded) return owes(RepairOwing::higher_class, RepairSettled::yielded);
  if (step.in_flight) return owes(RepairOwing::in_flight, RepairSettled::more_work);
  if (!step.complete) return owes(RepairOwing::pass, RepairSettled::more_work);
  if (walks.restored) return owes(RepairOwing::restored, RepairSettled::more_work);
  if (step.bytes_transferred) return owes(RepairOwing::landed, RepairSettled::more_work);
  if (walks.unfinished) return owes(RepairOwing::claim_walk, RepairSettled::more_work);
  if (walks.waiting_for_credit) return owes(RepairOwing::claim_credit, RepairSettled::waiting_for_credit);
  _credit = std::min(0.0, _credit);
  return owes(RepairOwing::nothing, RepairSettled::quiescent);
}

RepairPass Repair::pass(std::stop_token stop, unsigned stages) {
  RepairPass out;
  const auto now = _time.now();
  (void)earn_credit(now);
  out.surveyed = survey([&stop] {
    if (stop.stop_requested()) throw MaintenanceStopping{};
  });
  out.paced_by = paced_by();
  const auto begun = _time.now();
  const auto note = [&](RepairGate gate) {
    out.gate = gate;
    out.credit = credit();
    note_gate(gate, out.paced_by);
  };

  const auto current = lists();
  const auto events = _context.events().total();
  if (_quiescent) {
    const bool retry_due = _quiescent_until && now >= *_quiescent_until;
    if (!retry_due && events == _quiescent_events && quiet_on(current)) {
      note(RepairGate::quiescent);
      return out;
    }
    _quiescent = false;
  }
  if (!stages || !may_start(begun, out.paced_by)) {
    note(RepairGate::share);
    return out;
  }
  auto turn = begin_turn(begun, out.paced_by, PeerReading::each_time, stages);
  const auto walks = claim_walks(turn);
  out.restored = walks.restored;
  out.step = transfer(turn, current);
  if (out.step.credit_limited) {
    // The credit accrued by the next pass covers the next extent.
    note(RepairGate::credit);
    return out;
  }
  note(RepairGate::ran);
  if (settle(walks, out.step) == RepairSettled::quiescent) {
    // Nothing to do: quiet until an event, until the survey's lists change, or until the
    // first object the pass left on a retry is due.
    _quiescent = true;
    _quiescent_until.reset();
    if (out.step.retry_in) _quiescent_until = now + *out.step.retry_in;
    _quiescent_events = events;
    _quiescent_lists[0] = current.inventory;
    _quiescent_lists[1] = current.pull;
    _quiescent_lists[2] = current.lacks;
  }
  return out;
}

}  // namespace dagda::store
