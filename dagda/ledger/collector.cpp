//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/ledger/collector.h"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

#include "dagda/store/slow_stage.h"

namespace dagda::ledger {
namespace {

using contract::RetentionClass;

std::string flag(std::string_view name, bool value) { return std::string(name) + (value ? "=1" : "=0"); }

// Whether a retirement's grace has run at `now_ns` on this node's clock. One
// never stamped never has.
bool matured(int64_t retired_at_ns, int64_t now_ns, int64_t grace_ns) {
  return retired_at_ns > 0 && now_ns >= retired_at_ns && now_ns - retired_at_ns >= grace_ns;
}

int64_t grace_ns(std::chrono::milliseconds grace) { return std::chrono::duration_cast<std::chrono::nanoseconds>(grace).count(); }

std::string joined_ids(const std::vector<contract::Garbage>& refs) {
  std::vector<std::string> hex;
  for (const auto& ref : refs) hex.push_back(store::to_string(ref.id));
  std::sort(hex.begin(), hex.end());
  std::string joined;
  for (const auto& id : hex) joined += (joined.empty() ? "" : ",") + id;
  return joined;
}

// What neither inventory names may go: an object either refers to is live.
contract::IdLookup live_in(const InventoryStep& step, RetentionClass kind) {
  if (!step.previous) return step.inventory->lookup(kind);
  return contract::IdLookup(
      [now = step.inventory->lookup(kind), before = step.previous->lookup(kind)](const ObjectId& id) { return now.contains(id) || before.contains(id); });
}

}  // namespace

Collector::Collector(contract::ObjectLedger& ledger, contract::ReachabilityProvider& provider, store::StoragePool& data, store::LocalStore& control,
                     UnreferencedSince& data_sightings, UnreferencedSince& control_sightings, CollectorOptions options, CollectorServices services,
                     store::PersistentBlockCache* cache, Trace trace)
    : _ledger(ledger),
      _provider(provider),
      _data(data),
      _control(control),
      _data_sightings(data_sightings),
      _control_sightings(control_sightings),
      _options(options),
      _services(std::move(services)),
      _cache(cache),
      _trace(std::move(trace)),
      _builder(provider, _services.logger) {}

void Collector::trace(std::string_view kind, const std::string& detail) const {
  if (_trace) _trace(kind, detail);
}

// A sweep slice can add sightings every pass; the table is written when a
// sweep completes and otherwise at most twice a minute. A sighting lost to a
// crash is taken again, which only delays that object's deletion.
void Collector::save_sightings(UnreferencedSince& sightings, dannan::contract::TimePoint& saved, bool complete) {
  const auto now = _services.time.now();
  if (!complete && now - saved < std::chrono::seconds(30)) return;
  saved = now;
  sightings.save();
}

void Collector::collect_tombstones(const InventoryStep& step) {
  const auto& inventory = *step.inventory;
  // Built in this pass: only what the inventory before it holds the same goes.
  std::set<contract::Garbage> before, stale_before;
  std::set<contract::GarbageBatch> batches_before;
  if (step.previous) {
    before.insert(step.previous->garbage().begin(), step.previous->garbage().end());
    stale_before.insert(step.previous->stale_garbage().begin(), step.previous->stale_garbage().end());
    batches_before.insert(step.previous->batches().begin(), step.previous->batches().end());
  }
  const auto agreed = [&](const auto& earlier, const auto& candidate) { return !step.previous || earlier.contains(candidate); };
  const auto now_ns = static_cast<int64_t>(_services.wall.unix_ms()) * 1'000'000;
  const auto grace = grace_ns(_options.garbage_grace);
  contract::GarbageCollection collection;
  for (const auto& candidate : inventory.stale_garbage())
    if (agreed(stale_before, candidate)) collection.erase.push_back(candidate);
  std::vector<ObjectId> matured_ids;
  for (const auto& candidate : inventory.garbage()) {
    // A zero retirement time is one never stamped: ineligible until the
    // owner stamps it, which grants it a full grace from then.
    if (candidate.retired_at_ns == 0) collection.stamp.push_back(candidate);
    if (!matured(candidate.retired_at_ns, now_ns, grace) || !agreed(before, candidate)) continue;
    // A matured retirement no longer protects the object from the sweep. Its
    // bytes are not deleted here: the sweep's age check and remove spares an
    // object reaffirmed since, even if this inventory is stale. A cache copy
    // is disposable and goes now.
    matured_ids.push_back(candidate.id);
    collection.erase.push_back(candidate);
  }
  for (const auto& batch : inventory.batches())
    if (matured(batch.retired_at_ns, now_ns, grace) && agreed(batches_before, batch)) collection.matured_batches.push_back(batch.id);
  // A head known since the build may have written again what these retire.
  if (step.rebuilt && _provider.known_generation() > inventory.generation()) {
    collection.erase.clear();
    collection.matured_batches.clear();
    matured_ids.clear();
  }
  if (_cache)
    for (const auto& id : matured_ids) _cache->remove(id);
  _services.observations.add("maintenance.tombstones.collected", matured_ids.size());
  if (!collection.erase.empty()) trace("tombstones", "erase=[" + joined_ids(collection.erase) + "]");
  // Macha's pass stamps nothing, so its trace has no word for this.
  if (!collection.stamp.empty()) trace("tombstones", "stamp=[" + joined_ids(collection.stamp) + "]");
  _provider.collect_garbage(collection);
}

contract::PassFacts Collector::facts(const PassDue& due, const InventoryStep& inventory) const {
  contract::PassFacts out;
  out.garbage_due = due.garbage_due;
  out.gc_due = due.gc_due;
  out.busy = due.busy;
  out.gc_waiting_for_event = due.gc_waiting_for_event;
  out.rebuilt_inventory = inventory.rebuilt;
  out.earlier_inventory = inventory.previous != nullptr;
  out.held_back_inventory = inventory.held_back;
  return out;
}

void Collector::trace_gate(std::string_view gate, const contract::GateVerdict& verdict) const {
  trace(gate, (verdict.permitted ? "open " : "shut ") + verdict.conditions);
}

InventoryStep Collector::inventory_step(const std::function<void()>& pause, bool may_rebuild) {
  InventoryStep out;
  const auto started = _services.time.now();
  // The horizon this pass reads: the ledger's, as published.
  out.inventory = _ledger.inventory();
  const auto generation = _provider.generation();
  const bool stale = !out.inventory || !out.inventory->complete() || out.inventory->generation() != generation;
  if (!stale) return out;
  if (out.inventory) {
    const auto wait = may_rebuild && _services.share_wait ? _services.share_wait() : std::chrono::nanoseconds{};
    if (wait.count() > 0) out.retry_at = started + wait;
    out.held_back = !may_rebuild || out.retry_at;
    if (out.held_back) return out;
  }
  struct Paid {
    const CollectorServices& services;
    const dannan::contract::TimePoint begun;
    ~Paid() {
      if (services.share_spend) services.share_spend(services.time.now() - begun);
    }
  };
  const Paid paid{_services, started};
  if (out.inventory && out.inventory->complete()) out.previous = out.inventory;
  // The pass reads what the ledger holds, never its own copy.
  _ledger.publish(_builder.inventory(pause));
  out.inventory = _ledger.inventory();
  out.rebuilt = true;
  // Macha's line (maintenance.cpp:654-663 at 98b816d).
  if (_services.logger.enabled(dannan::status::LogLevel::all))
    _services.logger.trace(
        "DIAG maintenance-inventory generation=" + std::to_string(out.inventory->generation()) + " entries=" + std::to_string(_builder.last_entries()) +
        " extents=" + std::to_string(_builder.last_extents()) + " live=" + std::to_string(out.inventory->size(RetentionClass::data)) +
        " garbage=" + std::to_string(out.inventory->garbage().size()) + " stale_garbage=" + std::to_string(out.inventory->stale_garbage().size()) +
        " elapsed_ms=" + std::to_string(store::stage_elapsed_us(_services.time, started) / 1000));
  _services.observations.record("maintenance.inventory.build_us", store::stage_elapsed_us(_services.time, started));
  trace("inventory",
        "generation=" + std::to_string(out.inventory->generation()) + " live=" + std::to_string(out.inventory->size(RetentionClass::data)) +
            " control_live=" + std::to_string(out.inventory->size(RetentionClass::control)) + " garbage=" + std::to_string(out.inventory->garbage().size()) +
            " stale_garbage=" + std::to_string(out.inventory->stale_garbage().size()) + " " + flag("catalogue_complete", out.inventory->complete()));
  _services.observations.add("maintenance.inventory.live_objects", out.inventory->size(RetentionClass::data));
  return out;
}

std::string Collector::node_short() const { return dannan::identity::to_string(_services.node).substr(0, 6); }

TombstoneStep Collector::tombstone_step(const PassDue& due, const InventoryStep& inventory) {
  TombstoneStep out;
  out.gate = contract::tombstone_gate(facts(due, inventory), inventory.inventory.get());
  trace_gate("gate.tombstones", out.gate);
  if (out.gate.permitted && inventory.inventory) collect_tombstones(inventory);
  return out;
}

ReleaseStep Collector::release_step() {
  ReleaseStep out;
  out.release = _ledger.release();
  // Release is local and causal: the sole accepted head gives a complete
  // set and the clock of the claim writes it has observed. Claims from
  // branches it has not seen are not dominated by that clock and survive.
  out.head = _provider.release_head();
  if (out.head && *out.head != (out.release ? out.release->head() : contract::Hash256{})) {
    dannan::status::ObservedDuration horizon_build(_services.observations, "maintenance.release_horizon.build_us", &_services.time);
    auto built = _builder.release(*out.head);
    out.built = true;
    out.complete = built.complete;
    trace("release-horizon", std::string(built.complete ? "complete" : "incomplete") +
                                 " data_live=" + std::to_string(built.horizon->size(RetentionClass::data)) +
                                 " control_live=" + std::to_string(built.horizon->size(RetentionClass::control)));
    // Refused when incomplete: the ledger keeps the previous.
    (void)_ledger.publish(std::move(built));
    out.release = _ledger.release();
  }
  end_delete_records(out.release);
  count_unplaced(out.release);
  return out;
}

void Collector::end_delete_records(const contract::ObjectLedger::ReleaseHandle& listing) {
  if (!_services.deletes) return;
  try {
    const auto ended = _services.deletes->end(listing, _options.delete_records_budget, _services.wall.unix_ms(), _options.garbage_grace);
    _services.observations.add("retention.delete_records_ended", ended);
    if (ended) trace("delete-records", std::to_string(ended));
  } catch (const std::exception& error) {
    // One kept too long costs its room alone: the pass goes on.
    _services.logger.warn("the records of deletes cannot be looked through: " + std::string(error.what()));
  }
}

void Collector::count_unplaced(const contract::ObjectLedger::ReleaseHandle& listing) {
  if (!_services.unplaced) return;
  try {
    _services.unplaced->look(listing, _options.unplaced_budget, _services.wall.unix_ms(), _options.garbage_grace);
  } catch (const std::exception& error) {
    // A figure alone: the pass goes on.
    _services.logger.warn("the claims whose space cannot be told are not counted: " + std::string(error.what()));
  }
}

ControlStep Collector::control_step(const PassDue& due, const InventoryStep& inventory, const ReleaseStep& release) {
  ControlStep out;
  auto gate_facts = facts(due, inventory);
  gate_facts.release_view = release.head.has_value();
  gate_facts.known_generation = _provider.known_generation();
  out.gate = contract::control_gate(gate_facts, inventory.inventory.get());
  // The rule every gate keeps: a newly built inventory is used destructively in
  // the pass that built it only beside the one before it.
  if (inventory.rebuilt) trace("control-gate-in-rebuilding-pass", out.gate.permitted ? "open" : "shut");
  trace_gate("gate.control", out.gate);
  if (!out.gate.permitted) return out;
  // What another node's branch may still refer to is kept by the grace the
  // sweep applies, on this node's clock.
  if (release.release) {
    out.released = _ledger.release_unreferenced(RetentionClass::control, *release.release, _options.release_budget);
    _services.observations.add("retention.released.control", out.released);
    if (out.released) trace("release.control", std::to_string(out.released));
  }
  out.removed = control_gc_step(live_in(inventory, RetentionClass::control), _options.garbage_grace, _options.control_budget, &_control_sightings,
                                _services.wall.unix_ms(), inventory.inventory->generation());
  save_sightings(_control_sightings, _control_saved, false);
  _services.observations.add("catalogue.control_gc.removed", out.removed);
  if (out.removed) trace("control-gc", std::to_string(out.removed));
  out.pruned = _ledger.prune_unclaimed(RetentionClass::control, _options.prune_budget);
  _services.observations.add("retention.pruned.control", out.pruned);
  if (out.pruned) trace("prune.control", std::to_string(out.pruned));
  if (out.removed) _services.logger.debug("catalogue control GC removed=" + std::to_string(out.removed));
  return out;
}

void Collector::log_data_gate(const contract::GateVerdict& gate) {
  if (gate.reason == _last_skip_reason) return;
  _last_skip_reason = gate.reason;
  _services.logger.debug("garbage collection sweep node=" + node_short() +
                         (_last_skip_reason.empty() ? std::string(" enabled") : " skipped: " + _last_skip_reason));
}

DataStep Collector::data_step(const PassDue& due, const InventoryStep& inventory, const ReleaseStep& release) {
  DataStep out;
  // The sweep also catches objects that never got a retirement (a DATA put
  // whose process died before its commit). Recent and unstamped retirements
  // stay protected for the grace. Claims are checked before every delete, so
  // an inventory older than the known generation is still safe for orphans.
  auto gate_facts = facts(due, inventory);
  gate_facts.release_view = release.head.has_value();
  gate_facts.known_generation = _provider.known_generation();
  out.gate = contract::data_gate(gate_facts, inventory.inventory.get());
  trace_gate("gate.data", out.gate);
  log_data_gate(out.gate);
  // A retirement carries its own deadline. Unretired bytes may be the data
  // half of a publication with no reference yet, so they wait one retry
  // window; a zero grace must not collapse it.
  out.orphan_grace = std::max(_options.garbage_grace, _options.retry_window);
  if (!out.gate.permitted) return out;

  if (release.release) {
    out.released = _ledger.release_unreferenced(RetentionClass::data, *release.release, _options.release_budget);
    _services.observations.add("retention.released.data", out.released);
    if (out.released) trace("release.data", std::to_string(out.released));
    if (out.released) _services.logger.debug("retention released DATA claims node=" + node_short() + " count=" + std::to_string(out.released));
  } else if (!_release_incomplete_logged) {
    _release_incomplete_logged = true;
    _services.logger.debug("retention release skipped: horizon incomplete");
  }
  const auto now_ms = _services.wall.unix_ms();
  const auto now_ns = static_cast<int64_t>(now_ms) * 1'000'000;
  const auto& live = *inventory.inventory;
  std::vector<ObjectId> protected_ids;
  const auto protect = [&](const contract::InventoryHorizon& horizon) {
    for (const auto& candidate : horizon.garbage())
      if (!matured(candidate.retired_at_ns, now_ns, grace_ns(_options.garbage_grace))) protected_ids.push_back(candidate.id);
  };
  protect(live);
  if (inventory.previous) protect(*inventory.previous);
  std::sort(protected_ids.begin(), protected_ids.end());
  protected_ids.erase(std::unique(protected_ids.begin(), protected_ids.end()), protected_ids.end());
  sweep_data(
      live_in(inventory, RetentionClass::data), live.size(RetentionClass::data), protected_ids, now_ms, due,
      [&] { return _provider.known_generation() > live.generation(); }, out);
  return out;
}

void Collector::sweep_data(const contract::IdLookup& live, size_t live_size, const std::vector<ObjectId>& protected_ids, uint64_t now_ms, const PassDue& due,
                           const std::function<bool()>& superseded, DataStep& out) {
  const auto started = _services.time.now();
  out.swept = _data.gc_step(
      live, protected_ids, out.orphan_grace, _options.data_budget, due.should_yield,
      [this](const ObjectId& id) {
        // Held as claimed when no claim was released here and the node may remove only that.
        return _ledger.retained(RetentionClass::data, id) || (_options.held_here && _options.held_here(id)) ||
               (_options.data_sweepable && !_options.data_sweepable(id));
      },
      &_data_sightings, now_ms, _options.garbage_grace, superseded);
  save_sightings(_data_sightings, _data_saved, out.swept.complete);
  if (out.swept.bytes) trace("gc", "reclaimed_bytes=" + std::to_string(out.swept.bytes));
  _services.observations.add("maintenance.gc.examined", out.swept.objects);
  _services.observations.add("maintenance.gc.reclaimed_bytes", out.swept.bytes);
  const auto step_us = store::stage_elapsed_us(_services.time, started);
  _services.observations.record("maintenance.gc.step_us", step_us);
  // Objects examined, reclaimed or not.
  if (out.swept.objects) _services.observations.record("maintenance.gc.per_object_ns", step_us * 1000 / out.swept.objects);
  store::log_slow_stage(_services.logger, _services.time, "garbage-collect", started,
                        "reclaimed_bytes=" + std::to_string(out.swept.bytes) + " objects=" + std::to_string(out.swept.objects));
  // Macha's lines (maintenance.cpp:1062-1078 at 98b816d).
  if (out.swept.deferred || out.swept.objects || out.swept.yielded)
    _services.logger.debug("garbage collection sweep node=" + node_short() + " objects=" + std::to_string(out.swept.objects) +
                           " bytes=" + std::to_string(out.swept.bytes) + " deferred=" + std::to_string(out.swept.deferred ? 1 : 0) +
                           " yielded=" + std::to_string(out.swept.yielded ? 1 : 0) + " complete=" + std::to_string(out.swept.complete ? 1 : 0) +
                           " live=" + std::to_string(live_size) + " protected=" + std::to_string(protected_ids.size()));
  if (out.swept.bytes) _services.logger.debug("garbage collection reclaimed " + std::to_string(out.swept.bytes) + " local bytes");
  out.pruned = _ledger.prune_unclaimed(RetentionClass::data, _options.prune_budget);
  _services.observations.add("retention.pruned.data", out.pruned);
  if (out.pruned) trace("prune.data", std::to_string(out.pruned));
}

PassReport Collector::claims_pass(const PassDue& due, const std::function<bool()>& superseded) {
  if (!_options.data_sweepable) throw std::logic_error("a pass on the claims alone needs data_sweepable");
  DataStep step;
  step.gate = contract::claims_gate(facts(due, {}));
  trace_gate("gate.claims", step.gate);
  log_data_gate(step.gate);
  step.orphan_grace = std::max(_options.garbage_grace, _options.retry_window);
  // No state is listed, so none ends; those past the grace are counted all the same.
  end_delete_records(nullptr);
  if (step.gate.permitted) sweep_data({}, 0, {}, _services.wall.unix_ms(), due, superseded, step);
  PassReport report;
  report.data = std::move(step.gate);
  report.swept_data = step.swept;
  report.pruned_data = step.pruned;
  return report;
}

PassReport Collector::pass(const PassDue& due) {
  PassReport report;
  if (!due.garbage_due && !due.gc_due) return report;
  const auto inventory = inventory_step(due.pause);
  report.rebuilt_inventory = inventory.rebuilt;
  report.tombstones = tombstone_step(due, inventory).gate;
  const auto release = release_step();
  auto control = control_step(due, inventory, release);
  report.control = std::move(control.gate);
  report.released_control = control.released;
  report.removed_control = control.removed;
  report.pruned_control = control.pruned;
  auto data = data_step(due, inventory, release);
  report.data = std::move(data.gate);
  report.released_data = data.released;
  report.swept_data = data.swept;
  report.pruned_data = data.pruned;
  return report;
}

size_t Collector::control_gc_step(const contract::IdLookup& live, std::chrono::milliseconds grace, size_t budget, UnreferencedSince* sightings,
                                  uint64_t now_unix_ms, std::optional<uint64_t> generation) {
  if (!budget) return 0;
  // Publication is data before metadata, so a future state's CONTROL objects
  // are briefly unreferenced, and time is no fence: the state may move on
  // between staging and a pass. An unreferenced object survives the epoch
  // in which GC first sees (or re-affirms) it; only a later epoch orphans it.
  const auto epoch = _provider.control_epoch();
  if (!epoch) return 0;
  const auto since_epoch = std::chrono::duration_cast<std::chrono::milliseconds>(_services.time.now() - epoch->since);
  const auto staged_since_epoch = since_epoch + std::chrono::milliseconds(1);

  // Held as claimed when no claim was released here and the node may remove only that.
  const auto held = [this](const ObjectId& id) {
    return _ledger.retained(RetentionClass::control, id) || (_options.held_here && _options.held_here(id)) ||
           (_options.control_sweepable && !_options.control_sweepable(id));
  };
  size_t removed = 0;
  // Past every check of time and epoch: the claims and holds once more, under the mark that keeps a
  // claim arriving before the unlink from finding it present (Macha's claim_deletion, catalogue.cpp:2650).
  const auto remove = [&](const ObjectId& id, std::chrono::milliseconds untouched) {
    const auto deletion = _data.claim_locks().deletion(id, [&] { return held(id); });
    if (deletion.claimed()) return;
    if (_options.before_control_removal) _options.before_control_removal(id);
    if (!_control.remove_if_older_than(id, untouched)) return;
    _unreferenced_epoch.erase(id);
    if (sightings) sightings->forget(id);
    ++removed;
    if (_options.control_removed) _options.control_removed(id);
  };
  // Due sooner than the grace, once every member says nothing there keeps it.
  std::vector<ObjectId> candidates;
  bool exhausted = false;
  for (size_t operations = 0; operations < budget && !exhausted; ++operations) {
    const auto id = _control.next_object(_control_cursor, exhausted);
    if (!id) continue;

    if (live.contains(*id)) {
      if (sightings) sightings->forget(*id);
      _unreferenced_epoch.erase(*id);
      continue;
    }
    if (sightings && held(*id)) {
      sightings->forget(*id);
      continue;
    }
    const bool waited = !sightings || sightings->matured(*id, now_unix_ms, grace);

    const bool sooner = !waited && _options.control_sooner && _options.control_unkept && sightings->matured(*id, now_unix_ms, _options.retry_window) &&
                        _options.control_sooner(*id);

    // A content-addressed object may be reused by the current publication;
    // put() touches it, so any object touched since the epoch began stays.
    if (!_control.older_than(*id, staged_since_epoch)) {
      (void)_provider.within_control_epoch(epoch->sequence, [&] { _unreferenced_epoch[*id] = epoch->sequence; });
      continue;
    }

    // A head accepted since `live` was taken may name this object before its claim is
    // here. Asked outside the epoch, which the owner may hold its own lock for.
    if ((waited || sooner) && generation && _provider.known_generation() > *generation) break;

    // Held in its epoch, so GC never races a new one and deletes what it
    // staged.
    (void)_provider.within_control_epoch(epoch->sequence, [&] {
      auto [seen, inserted] = _unreferenced_epoch.emplace(*id, epoch->sequence);
      if (inserted || seen->second == epoch->sequence) return;
      if (waited)
        remove(*id, grace);
      else if (sooner)
        candidates.push_back(*id);
    });
  }
  if (!candidates.empty()) {
    std::vector<ObjectId> unkept;
    try {
      unkept = _options.control_unkept(candidates);
    } catch (const std::exception& error) {
      _services.logger.debug(std::string("cannot ask the members about unreferenced CONTROL objects: ") + error.what());
    }
    for (const auto& id : candidates) {
      if (std::find(unkept.begin(), unkept.end(), id) == unkept.end()) continue;
      // Asked for a while: what was accepted since may name it.
      if (generation && _provider.known_generation() > *generation) break;
      (void)_provider.within_control_epoch(epoch->sequence, [&] { remove(id, _options.retry_window); });
    }
  }
  if (exhausted && sightings) sightings->pass_complete();
  if (exhausted && removed) (void)_control.compact_packs();
  return removed;
}

}  // namespace dagda::ledger
