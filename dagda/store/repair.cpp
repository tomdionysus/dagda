//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/repair.h"

#include <algorithm>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dagda/store/slow_stage.h"
#include "dannan/contract/thread_safety.h"

namespace dagda::store {

using dannan::contract::TimePoint;

// The claim walk's restorer: presence costs nothing. A missing claimed object may
// be fetched, so it waits for an extent of credit, and then costs the bytes that came.
class Repair::Restorer final : public ledger::ClaimRestorer {
 public:
  // `missing`: takes the CONTROL claims not brought back.
  Restorer(DistributedStore& store, double& credit, uint64_t extent, std::chrono::milliseconds fetch, const RepairTrace& trace, std::set<ObjectId>& missing)
      : _store(store), _credit(credit), _extent(extent), _fetch(fetch), _trace(trace), _missing(missing) {}
  Outcome restore(contract::RetentionClass type, const ObjectId& id) override {
    const std::string walked = std::string(type == contract::RetentionClass::data ? "data " : "control ") + to_string(id);
    const auto trace = [&](const char* outcome) {
      if (_trace) _trace("claim-walk", walked + " " + outcome);
    };
    if (type == contract::RetentionClass::control) _missing.insert(id);
    if (_credit < static_cast<double>(_extent)) {
      trace("waiting-for-credit");
      return Outcome::waiting_for_credit;
    }
    bool restored = false;
    uint64_t came = 0;
    if (type == contract::RetentionClass::data) {
      restored = _store.ensure_local(id, false);
      if (restored) came = _store.data_size(id);
    } else {
      const auto local = _store.ensure_control_local_in_turn(id, _fetch);
      restored = local.held;
      came = local.bytes;
    }
    _credit = std::max(0.0, _credit - static_cast<double>(came));
    trace(restored ? "restored" : "not-restored");
    if (!restored) return Outcome::not_restored;
    if (type == contract::RetentionClass::control) _missing.erase(id);
    return Outcome::restored;
  }

 private:
  DistributedStore& _store;
  double& _credit;
  const uint64_t _extent;
  const std::chrono::milliseconds _fetch;
  const RepairTrace& _trace;
  std::set<ObjectId>& _missing;
};

// A throw from either stage must still charge the turn, or its time is never paid for.
Repair::Turn::~Turn() { _repair.finish(*this); }

namespace {
// The most repair's own budget banks or owes.
constexpr std::chrono::seconds own_budget_burst{5};
// The least a turn is charged, so a turn shorter than the clock's step still costs.
constexpr std::chrono::milliseconds least_turn{1};
// Listing the missing CONTROL objects rests this many times what it took: a tenth of the time.
constexpr int control_list_rest = 9;
}  // namespace

Repair::Repair(dannan::Context& context, DistributedStore& store, AvailabilityService& availability, contract::ObjectLedger& ledger, RepairOptions options,
               dannan::status::ActivityClocks* activity, contract::TimeBudget* budget, NamedControlSource named_control, AvailabilityService* control)
    : _context(context),
      _activity(activity ? *activity : context.activity()),
      _store(store),
      _availability(availability),
      _control_survey(control),
      _ledger(ledger),
      _options(options),
      _named_control(std::move(named_control)),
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
  if (_options.control_fetch.count() <= 0) throw std::invalid_argument("repair's bound on a CONTROL fetch is above zero");
  if (_options.control_retry_floor.count() <= 0 || _options.control_retry_ceiling < _options.control_retry_floor)
    throw std::invalid_argument("repair's CONTROL retry floor is above zero and no more than its ceiling");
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

ControlMissing Repair::control_missing() const noexcept {
  return {_control_missing.load(std::memory_order_relaxed), _control_basis.load(std::memory_order_relaxed)};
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
  bool peers_asked = false;
  for (auto* survey : {&_availability, _control_survey}) {
    if (!survey) continue;
    const auto asked = _time.now();
    // Never the first: until there is one, repair knows nothing.
    if (const auto paced = paced_by(); survey->snapshot() && !may_start(asked, paced)) {
      survey->defer(asked + turn_wait(asked, paced));
      continue;
    }
    const Paid paid{*this, _time.now()};
    peers_asked = survey->refresh(pause) || peers_asked;
  }
  return peers_asked;
}

std::optional<TimePoint> Repair::survey_due() const noexcept {
  auto due = _availability.due();
  if (const auto control = _control_survey ? _control_survey->due() : std::nullopt) due = due ? std::min(*due, *control) : *control;
  return due;
}

void Repair::list_control(const std::function<void()>& pause) {
  const auto begun = _time.now();
  if (_control_list && begun < _control_list_due) return;
  const auto inventory = _ledger.inventory();
  // A store still being seeded cannot say what it lacks.
  if (const auto seeded = _ledger.held_view(contract::RetentionClass::control); !seeded.identity.complete || !seeded.trie) return;
  const auto named = _named_control ? _named_control(!inventory || !inventory->complete(), pause) : nullptr;
  const bool beside = named && named->spaces > 0;
  // With neither there is nothing to list, unless one listed before has gone.
  if (!inventory && !beside && !_control_list) return;
  // Taken after the heads were read, so what a commit stored before its head is not listed as missing.
  const auto view = _ledger.held_view(contract::RetentionClass::control);
  if (!view.identity.complete || !view.trie) return;
  // Looking has its rest too, whatever it finds: heads that cannot be read whole are read again each time.
  const auto rest = [&] {
    const auto ended = _time.now();
    _control_list_due = ended + (ended - begun) * control_list_rest;
  };
  if (_control_list && inventory == _control_inventory && named == _control_named && view.identity == _control_identity) return rest();
  std::vector<ObjectId> missing;
  if (inventory) missing = inventory->not_held(contract::RetentionClass::control, view.trie->parts(), pause);
  if (beside) {
    std::copy_if(named->objects.begin(), named->objects.end(), std::back_inserter(missing), [&](const ObjectId& id) { return !view.held(id); });
    std::sort(missing.begin(), missing.end());
    missing.erase(std::unique(missing.begin(), missing.end()), missing.end());
  }
  if (!_control_list || missing != *_control_list) {
    _control_list = std::make_shared<const std::vector<ObjectId>>(std::move(missing));
    _refill_next = 0;
  }
  _control_inventory = inventory;
  _control_named = named;
  _control_identity = view.identity;
  std::erase_if(_walked_missing, view.held);
  auto basis = ControlBasis::none;
  // An undeclared space may name what its codec does not say, so no count beside one is whole.
  if (inventory || beside) basis = inventory && inventory->complete() && !beside ? ControlBasis::complete : ControlBasis::incomplete;
  _control_basis.store(basis, std::memory_order_relaxed);
  count_control();
  rest();
}

void Repair::count_control() {
  uint64_t out = _control_list ? _control_list->size() : 0;
  for (const auto& id : _walked_missing)
    if (!_control_list || !std::binary_search(_control_list->begin(), _control_list->end(), id)) ++out;
  _control_missing.store(out, std::memory_order_relaxed);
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
  const bool quiet = _quiescent && quiet_on(lists());
  for (const auto* survey : {&_availability, _control_survey}) {
    const auto last = survey ? survey->snapshot() : nullptr;
    if (!last) continue;
    out.objects += last->copies.objects;
    if (quiet) continue;
    out.below_copies += last->copies.below;
    out.last_copy += last->copies.last_copy;
  }
  return out;
}

bool Repair::quiet_on(const RepairLists& lists) const {
  return lists.inventory == _quiescent_lists[0] && lists.pull == _quiescent_lists[1] && lists.lacks == _quiescent_lists[2] &&
         _control_list == _quiescent_lists[3] && (_control_survey ? _control_survey->peer_lacks() : nullptr) == _quiescent_lists[4];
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
  Restorer restorer(_store, _credit, extent, _options.control_fetch, _options.trace, _walk_missing);
  for (auto* walk : {&_data_walk, &_control_walk}) {
    const auto step = walk->step(_ledger, restorer);
    out.examined += step.examined;
    out.missing += step.missing;
    out.restored += step.restored;
    out.waiting_for_credit = out.waiting_for_credit || step.waiting_for_credit;
    out.unfinished = out.unfinished || step.unfinished;
    if (walk == &_control_walk && !step.unfinished && !step.waiting_for_credit) {
      // A whole round: what it did not bring back is what is missing now.
      _walked_missing = std::exchange(_walk_missing, {});
      // One noted before the walk stopped for credit may have come since, by another way.
      std::erase_if(_walked_missing, [&](const ObjectId& id) { return _ledger.held(contract::RetentionClass::control, id); });
      count_control();
    }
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

RepairRefill Repair::refill_control(Turn& turn) {
  RepairRefill out;
  const auto started = _time.now();
  const auto membership = _context.events().count(dannan::status::NodeEvents::membership);
  if (membership != _refill_membership) {
    // Whoever came may have what nobody had.
    _refill_membership = membership;
    _refill_retry.succeeded();
    _refill_due = started;
  }
  if (_refill_due && started >= *_refill_due) {
    _refill_due.reset();
    _refill_missed.clear();
    _refill_next = 0;
  }
  const auto self = _context.identity().id();
  const auto present = _context.nodes().active();
  const bool alone = std::none_of(present.begin(), present.end(), [&](const auto& peer) { return peer.id != self; });
  const size_t listed = _control_list ? _control_list->size() : 0;
  while (!alone && _refill_next < listed) {
    const auto& id = (*_control_list)[_refill_next];
    if (_refill_missed.contains(id)) {
      ++_refill_next;
      continue;
    }
    if (credit() == 0) {
      out.waiting_for_credit = true;
      break;
    }
    // A silent peer costs each object its part of the bound, whoever sends it in the end, so a step is
    // held to one fetch's bound besides, passed by the last fetch at most.
    if (out.asked >= refill_bound || (out.asked && (should_yield(turn) || _time.now() - started >= _options.control_fetch))) {
      out.unfinished = true;
      break;
    }
    ++out.asked;
    ++_refill_next;
    const auto local = _store.ensure_control_local_in_turn(id, _options.control_fetch);
    // What came is paid for whether or not it was kept; past the credit it is owed.
    out.bytes += local.bytes;
    _credit -= static_cast<double>(local.bytes);
    if (local.held) {
      ++out.fetched;
      if (_options.trace) _options.trace("control-refill", to_string(id) + " fetched");
    } else {
      _refill_missed.insert(id);
      note_control_miss(id, local);
      if (_options.trace) _options.trace("control-refill", to_string(id) + " not-fetched");
    }
  }
  if (!out.unfinished && !out.waiting_for_credit) {
    // The round is whole. The claims' walk is made again with what no peer gave.
    if ((alone && listed) || !_refill_missed.empty() || !_walked_missing.empty()) {
      const auto now = _time.now();
      if (!_refill_due) {
        const auto policy = dannan::sched::RetryPolicy::unbounded(_options.control_retry_floor, _options.control_retry_ceiling);
        _refill_due = now + _refill_retry.failed(policy, now).value_or(_options.control_retry_ceiling);
      }
      out.retry_in = std::max(std::chrono::milliseconds(1), std::chrono::ceil<std::chrono::milliseconds>(*_refill_due - now));
    } else {
      _refill_retry.succeeded();
      _refill_due.reset();
    }
  }
  auto& observations = _context.observations();
  observations.add("maintenance.repair.control_asked", out.asked);
  observations.add("maintenance.repair.control_fetched", out.fetched);
  observations.add("maintenance.repair.control_bytes", out.bytes);
  log_slow_stage(_logger, _time, "control-refill", started,
                 "listed=" + std::to_string(listed) + " asked=" + std::to_string(out.asked) + " fetched=" + std::to_string(out.fetched) +
                     " bytes=" + std::to_string(out.bytes));
  return out;
}

RepairPush Repair::push_control(Turn& turn, PushPart part) {
  RepairPush out;
  const auto lacks = _control_survey ? _control_survey->peer_lacks() : nullptr;
  const auto inventory = _ledger.inventory();
  const auto unnamed = _control_survey ? _control_survey->unnamed() : nullptr;
  if (!lacks || (!inventory && !unnamed)) return out;
  const auto started = _time.now();
  const auto self = _context.identity().id();
  const auto named = inventory ? inventory->lookup(contract::RetentionClass::control) : contract::IdLookup();

  // The peers that answered the survey and are present.
  std::vector<std::pair<dannan::membership::NodeRecord, const std::vector<ObjectId>*>> peers;
  for (auto& node : _context.nodes().active()) {
    if (node.id == self) continue;
    if (const auto found = lacks->lacks.find(node.id); found != lacks->lacks.end() && found->second) peers.emplace_back(std::move(node), found->second.get());
  }
  std::erase_if(_lanes, [&](const auto& lane) { return !lacks->lacks.contains(lane.first); });
  const auto membership = _context.events().count(dannan::status::NodeEvents::membership);
  const bool moved = membership != _lanes_membership;
  _lanes_membership = membership;
  for (const auto& [peer, list] : peers) {
    auto& lane = _lanes[peer.id];
    if (const auto& now_listed = lacks->lacks.at(peer.id); lane.list != now_listed) {
      lane.list = now_listed;
      lane.next[0] = lane.next[1] = 0;
      lane.pending.clear();
      lane.refused.clear();
    }
    if (!lane.earlier || started - lane.earlier_at >= _options.control_retry_ceiling) {
      // The nearest holder has had its time with what was listed then and is listed still.
      lane.overdue = std::exchange(lane.earlier, lane.list);
      lane.earlier_at = started;
      lane.next[0] = lane.next[1] = 0;
      lane.pending.clear();
      lane.refused.clear();
    }
    if (moved) lane.retry.succeeded();
    if (lane.due && (moved || started >= *lane.due)) {
      lane.due.reset();
      lane.resting = false;
      lane.pending.insert(lane.pending.end(), lane.refused.begin(), lane.refused.end());
      lane.refused.clear();
    }
  }

  // Whether `a` is nearer the object than `b` is: every holder works out the same one.
  const auto nearer = [](const dannan::identity::NodeId& a, const dannan::identity::NodeId& b, const ObjectId& id) {
    for (size_t i = 0; i < a.bytes.size(); ++i)
      if (a.bytes[i] != b.bytes[i]) return (a.bytes[i] ^ id.bytes[i]) < (b.bytes[i] ^ id.bytes[i]);
    return false;
  };
  // The part an object goes in; none when another holder sends it, or it does not count.
  const auto part_of = [&](const Lane& lane, const ObjectId& id) -> std::optional<PushPart> {
    const bool anyone = lane.overdue && std::binary_search(lane.overdue->begin(), lane.overdue->end(), id);
    size_t copies = 1;
    for (const auto& [peer, list] : peers) {
      if (std::binary_search(list->begin(), list->end(), id)) continue;
      if (!anyone && nearer(peer.id, self, id)) return std::nullopt;
      ++copies;
    }
    if (!named.contains(id) && !(unnamed && unnamed(id))) return std::nullopt;
    return copies < _options.control_copies ? PushPart::short_of_copies : PushPart::rest;
  };

  constexpr size_t look_every = 4096;
  const auto which = static_cast<size_t>(part);
  const auto spent = [&] { return should_yield(turn) || _time.now() - started >= _options.control_fetch; };
  bool stopped = false;
  bool worked = false;
  for (bool more = true; more && !stopped;) {
    more = false;
    // A batch for each peer in turn, so one with much to come does not hold back the others.
    for (const auto& [peer, list] : peers) {
      auto& lane = _lanes.at(peer.id);
      if (lane.resting) continue;
      if (worked && spent()) {
        stopped = out.unfinished = true;
        break;
      }
      std::vector<ObjectId> batch;
      std::erase_if(lane.pending, [&](const ObjectId& id) {
        if (batch.size() >= push_batch) return false;
        const auto goes = part_of(lane, id);
        if (goes == part) batch.push_back(id);
        return !goes || *goes == part;
      });
      for (auto& next = lane.next[which]; next < list->size() && batch.size() < push_batch;) {
        const auto& id = (*list)[next++];
        if (part_of(lane, id) == part) batch.push_back(id);
        if (next % look_every == 0 && spent()) {
          stopped = out.unfinished = true;
          break;
        }
      }
      if (batch.empty()) {
        if (stopped) break;
        continue;
      }
      if (credit() == 0) {
        lane.pending.insert(lane.pending.end(), batch.begin(), batch.end());
        out.waiting_for_credit = stopped = true;
        break;
      }
      worked = more = true;
      // Half of what the link takes in the batch's time, so the batch ends inside it.
      const auto fits = static_cast<uint64_t>(bandwidth() * std::chrono::duration<double>(_options.control_fetch).count() / 2.0);
      const auto sent = _store.push_control_to(peer, batch, std::max<uint64_t>(1, std::min(credit(), fits)), _options.control_fetch);
      out.asked += batch.size();
      out.sent += sent.objects_sent;
      out.bytes += sent.bytes;
      _credit -= static_cast<double>(sent.bytes);
      if (_options.trace)
        _options.trace("control-push",
                       dannan::identity::to_string(peer.id) + " asked=" + std::to_string(batch.size()) + " sent=" + std::to_string(sent.objects_sent));
      if (sent.objects_sent) lane.retry.succeeded();
      const auto& again = sent.answered ? sent.refused : batch;
      lane.pending.insert(lane.pending.end(), sent.left.begin(), sent.left.end());
      lane.refused.insert(lane.refused.end(), again.begin(), again.end());
      lane.resting = !sent.answered || lane.refused.size() >= push_refused_bound;
      if (!again.empty() && !lane.due) {
        const auto now = _time.now();
        const auto policy = dannan::sched::RetryPolicy::unbounded(_options.control_retry_floor, _options.control_retry_ceiling);
        lane.due = now + lane.retry.failed(policy, now).value_or(_options.control_retry_ceiling);
      }
      if (stopped) break;
    }
  }
  const auto ended = _time.now();
  for (const auto& [peer, list] : peers) {
    if (list->empty()) continue;
    const auto& lane = _lanes.at(peer.id);
    auto due = lane.earlier_at + std::chrono::duration_cast<TimePoint::duration>(_options.control_retry_ceiling);
    if (lane.due) due = std::min(due, *lane.due);
    const auto wait = std::max(std::chrono::milliseconds(1), std::chrono::ceil<std::chrono::milliseconds>(due - ended));
    out.retry_in = out.retry_in ? std::min(*out.retry_in, wait) : wait;
  }
  auto& observations = _context.observations();
  observations.add("maintenance.repair.control_sent", out.sent);
  observations.add("maintenance.repair.control_sent_bytes", out.bytes);
  log_slow_stage(_logger, _time, "control-push", started,
                 "asked=" + std::to_string(out.asked) + " sent=" + std::to_string(out.sent) + " bytes=" + std::to_string(out.bytes));
  return out;
}

void Repair::note_control_miss(const ObjectId& id, const ControlLocal& local) {
  const auto now = _time.now();
  if (_refill_warned && now - *_refill_warned < std::chrono::minutes(1)) return;
  _refill_warned = now;
  _logger.warn("repair cannot source a CONTROL object a head here names object=" + to_string(id) + " peers_asked=" + std::to_string(local.asked.size()) +
               " lacking=" + std::to_string(local.lacking.size()) + " silent=" + std::to_string(local.given_up.size()) +
               " missing=" + std::to_string(_control_missing.load(std::memory_order_relaxed)) + " last_failure=" + local.why);
}

RepairLists Repair::lists() const {
  RepairLists out;
  out.inventory = _ledger.inventory();
  out.pull = _availability.missing_here();
  out.lacks = _availability.peer_lacks();
  out.unavailable = [this](const ObjectId& id) { return _availability.unavailable(id); };
  out.holds = _availability.peer_holds();
  out.unnamed = _availability.unnamed();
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

RepairSettled Repair::settle(const RepairWalks& walks, const RepairResult& step, const RepairRefill& refill, const RepairPush& push) {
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
  if (refill.fetched || refill.unfinished) return owes(RepairOwing::refill, RepairSettled::more_work);
  if (push.sent || push.unfinished) return owes(RepairOwing::push, RepairSettled::more_work);
  if (walks.unfinished) return owes(RepairOwing::claim_walk, RepairSettled::more_work);
  if (refill.waiting_for_credit) return owes(RepairOwing::refill_credit, RepairSettled::waiting_for_credit);
  if (push.waiting_for_credit) return owes(RepairOwing::push_credit, RepairSettled::waiting_for_credit);
  if (walks.waiting_for_credit) return owes(RepairOwing::claim_credit, RepairSettled::waiting_for_credit);
  _credit = std::min(0.0, _credit);
  return owes(RepairOwing::nothing, RepairSettled::quiescent);
}

RepairPass Repair::pass(std::stop_token stop, unsigned stages) {
  RepairPass out;
  const auto now = _time.now();
  (void)earn_credit(now);
  const auto pause = [&stop] {
    if (stop.stop_requested()) throw MaintenanceStopping{};
  };
  out.surveyed = survey(pause);
  list_control(pause);
  out.paced_by = paced_by();
  const auto begun = _time.now();
  const auto note = [&](RepairGate gate) {
    out.gate = gate;
    out.credit = credit();
    note_gate(gate, out.paced_by);
  };

  const auto current = lists();
  const auto control_lacks = _control_survey ? _control_survey->peer_lacks() : nullptr;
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
  out.refill = refill_control(turn);
  out.push = push_control(turn, PushPart::short_of_copies);
  out.step = transfer(turn, current);
  if (out.step.complete && !out.step.in_flight && !out.push.unfinished && !out.push.waiting_for_credit) {
    const auto first = std::exchange(out.push, push_control(turn, PushPart::rest));
    out.push.asked += first.asked;
    out.push.sent += first.sent;
    out.push.bytes += first.bytes;
  }
  if (out.step.credit_limited) {
    // The credit accrued by the next pass covers the next extent.
    note(RepairGate::credit);
    return out;
  }
  note(RepairGate::ran);
  if (settle(walks, out.step, out.refill, out.push) == RepairSettled::quiescent) {
    // Nothing to do: quiet until an event, until the survey's lists change, or until the
    // first object the pass left on a retry, of either class, is due.
    _quiescent = true;
    _quiescent_until.reset();
    if (out.step.retry_in) _quiescent_until = now + *out.step.retry_in;
    for (const auto& retry_in : {out.refill.retry_in, out.push.retry_in}) {
      if (!retry_in) continue;
      const auto due = now + *retry_in;
      _quiescent_until = _quiescent_until ? std::min(*_quiescent_until, due) : due;
    }
    _quiescent_events = events;
    _quiescent_lists[0] = current.inventory;
    _quiescent_lists[1] = current.pull;
    _quiescent_lists[2] = current.lacks;
    _quiescent_lists[3] = _control_list;
    _quiescent_lists[4] = control_lacks;
  }
  return out;
}

}  // namespace dagda::store
