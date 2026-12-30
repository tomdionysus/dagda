//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/heads/space.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <chrono>
#include <limits>
#include <set>
#include <thread>
#include <tuple>
#include <utility>

#include "dagda/contract/stopping.h"

namespace dagda::heads {
namespace {

using contract::MaintenanceStopping;
using dannan::contract::Lock;

// What a view served while a head stands aside says, when nothing else cut it short.
const std::string set_aside_why = "this node's own head: a merge of the heads failed, and the other stands aside until membership changes";

// Nanoseconds, from a wall clock that keeps milliseconds.
int64_t wall_ns(const dannan::contract::WallClock& wall) { return static_cast<int64_t>(wall.unix_ms()) * 1000000; }

bool newer_than(uint64_t generation, const Hash256& hash, const Record& than) {
  return generation > than.generation || (generation == than.generation && hash > than.hash);
}

// Timed on the node's clock, as everything the node measures is.
uint64_t ms_since(const dannan::contract::TimeSource& time, dannan::contract::TimePoint since) {
  return static_cast<uint64_t>(std::max<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(time.now() - since).count(), 0));
}

void raise_to(std::atomic_uint64_t& slot, uint64_t value) {
  auto seen = slot.load(std::memory_order_relaxed);
  while (value > seen && !slot.compare_exchange_weak(seen, value, std::memory_order_relaxed)) {
  }
}

dannan::status::ScopedLogger required_logger(const std::optional<dannan::status::ScopedLogger>& given) {
  if (!given) throw std::invalid_argument("a head space needs its logger");
  return *given;
}

// Makes young here what a head's changed keys hold, before this node says it has the head. False when a
// node of its tree is not here; what a value names and is not here is for the claim that follows to say.
// Throws when a CONTROL object here cannot be made young.
bool renew_changes(ClaimBarrier* claims, const TreeChanges& changes) {
  if (!claims) return true;
  auto control = changes.nodes;
  control.insert(control.end(), changes.control.begin(), changes.control.end());
  std::sort(control.begin(), control.end());
  control.erase(std::unique(control.begin(), control.end()), control.end());
  const auto absent = claims->renew_control_here(control);
  if (std::any_of(changes.nodes.begin(), changes.nodes.end(), [&](const ObjectId& id) { return std::binary_search(absent.begin(), absent.end(), id); }))
    return false;
  (void)claims->renew_data_here(changes.data);
  return true;
}

// The refusal, then the objects it is about: the first few, and how many more.
std::string refusal_naming(std::string_view refusal, const std::vector<ObjectId>& ids) {
  constexpr size_t shown = 8;
  std::string out(refusal);
  for (size_t i = 0; i < std::min(shown, ids.size()); ++i) out += (i ? ", " : ": ") + store::to_string(ids[i]);
  if (ids.size() > shown) out += " and " + std::to_string(ids.size() - shown) + " more";
  return out;
}

}  // namespace

std::optional<std::string> policy_refusal(const Policy& policy) {
  if (policy.kind == Policy::Kind::every_node || policy.kind == Policy::Kind::node_local) return std::nullopt;
  return "a head space with replicas: " + std::to_string(policy.replicas) +
         " needs holders placed per head, which is L2's work and is not built; every_node opens";
}

Space::Space(SpaceSpec spec, ReplicaOptions replica, SpaceServices services)
    : _spec(std::move(spec)), _services(std::move(services)), _time(replica.time), _costs(replica.costs), _logger(required_logger(replica.logger)) {
  if (!_services.wall) throw std::invalid_argument("a head space needs its wall clock");
  if (const auto why = policy_refusal(_spec.policy)) throw std::invalid_argument(*why);
  if (!_spec.codec) throw std::invalid_argument("a head space needs its owner's codec");
  if (!_services.read_nodes || !_services.commit_nodes) throw std::invalid_argument("a head space needs its node stores");
  _replica = std::make_unique<Replica>(std::move(replica));
  if (_replica->leave_node_author(_services.self))
    _logger.warn(
        "head space " + name() +
        " wrote until now under an author that may be a node id, as 0.5.0 and earlier had every space do; it has an author of its own from here on. Objects it "
        "claimed before stay claimed, as no space can tell those claims from another's");
  // Before anything is told of a head this node may not stand on. One that cannot be decoded here is
  // left to the first read, as below; a commit on it meets the same refusal.
  if (!_spec.values_say_references) {
    for (const auto& head : _replica->usable_head_identities()) {
      if (head.generation <= 1) continue;
      std::optional<HeadFields> fields;
      try {
        if (const auto held = _replica->materialized(head.hash)) fields = _spec.codec->head_fields(held->state);
      } catch (const contract::MaintenanceStopping&) {
        throw;
      } catch (const std::exception&) {
      }
      if (!fields) continue;
      if (const auto why = declaration_refusal(*fields)) throw std::runtime_error(*why);
    }
  }
  if (_services.seed) _services.seed->remember(_services.space, _replica->committed());
  // The owner hears of the head it opens on, so what it reports of it is said on start. A head
  // that cannot be decoded is the first read's to refuse, with its error, not the open's.
  if (_spec.on_head) {
    std::optional<State> opened;
    try {
      opened = state_of(_replica->committed());
    } catch (const DecodeError&) {
    }
    if (opened) _spec.on_head(*opened);
  }
}

void Space::enter(const dannan::sched::WorkContext& work, dannan::sched::Waits declared, std::string_view operation) const {
  if (_services.guard) (void)_services.guard->enter(work, declared, operation);
}

// ---- Reads ------------------------------------------------------------------

std::optional<SpaceView> Space::current() const {
  // Nothing is read here: a state already decoded, under a lock nothing does I/O on.
  Lock lock(_view_mutex);
  if (!_view_state) return std::nullopt;
  SpaceView view{_view_generation, _view_revision, _view_hash, _view_state, _view_short};
  view.from = _view_from;
  return view;
}

std::optional<SpaceView> Space::current(const dannan::sched::WorkContext& work) const {
  enter(work, current_waits, "heads::Space::current");
  return current();
}

void Space::follow(const HeadIdentity& at) {
  // Genesis is what a space holds before anyone has written it, so a view of it would answer reads
  // that must first ask the members.
  if (at.generation <= 1) return;
  {
    Lock lock(_view_mutex);
    if (_view_state && (_view_generation > at.generation || (_view_generation == at.generation && _view_hash == at.hash))) return;
  }
  const auto held = _replica->materialized(at.hash);
  if (!held || held->record.generation != at.generation) return;
  // cache_record never moves the view back, should a read have moved it past `at` meanwhile.
  (void)cache_record(held->record, held->state);
}

SpaceView Space::local(const dannan::sched::WorkContext& work) {
  enter(work, local_waits, "heads::Space::local");
  return local();
}

SpaceView Space::converged(const dannan::sched::WorkContext& work) {
  enter(work, converged_waits, "heads::Space::converged");
  return converged();
}

SpaceView Space::local() {
  const auto revision = _replica->heads_revision();
  {
    Lock lock(_view_mutex);
    if (_local_view && _local_view_revision == revision) return *_local_view;
  }
  if (_replica->recovery_required()) return first_shown(converged());

  std::optional<OwnHead> own;
  uint64_t chosen_at = 0;
  {
    Lock choosing(_own_mutex);
    chosen_at = _replica->heads_revision();
    const auto identities = _replica->usable_head_identities();
    if (identities.size() == 1 && identities.front().generation > 1) {
      // The head set moves far more often than the head this node reads.
      Lock lock(_view_mutex);
      if (_local_view && _local_view->hash == identities.front().hash) {
        show_locked(identities.front(), _local_view->state);
        _local_view_revision = chosen_at;
        return *_local_view;
      }
      if (_view_record && _view_state && _view_record->hash == identities.front().hash && _view_hash == _view_record->hash) {
        own = OwnHead{*_view_record, _view_state};
        show_locked(identities.front(), _view_state);
      }
    }
    if (!own && !identities.empty() && !(identities.size() == 1 && identities.front().generation <= 1)) own = stand_on_own();
  }
  if (!own) return first_shown(converged());

  // The view follows, so the witness moves with this node's own head.
  const auto& head = own->record;
  (void)cache_record(head, own->state);
  Lock lock(_view_mutex);
  SpaceView view{head.generation, _view_hash == head.hash ? _view_revision : 0, head.hash, own->state, {}};
  // A choice made since is the one to keep.
  if (_shown == head.hash) {
    _local_view = view;
    _local_view_revision = chosen_at;
  }
  return view;
}

std::optional<Space::OwnHead> Space::stand_on_own() {
  auto heads = usable_heads();
  if (heads.empty()) return std::nullopt;
  OwnHead own;
  own.record = heads.size() == 1 ? std::move(heads.front()) : own_head(heads);
  own.state = state_of(own.record);
  Lock lock(_view_mutex);
  show_locked({own.record.generation, own.record.hash}, own.state);
  return own;
}

void Space::show_locked(const HeadIdentity& head, State state) {
  if (head.generation <= 1) return;
  _shown = head.hash;
  _shown_state = std::move(state);
}

SpaceView Space::first_shown(SpaceView view) {
  Lock choosing(_own_mutex);
  Lock lock(_view_mutex);
  if (!_shown) show_locked({view.generation, view.hash}, view.state);
  return view;
}

SpaceView Space::converged() {
  auto [view, heard] = converged_view();
  view.unheard = unheard_of(heard);
  return view;
}

std::vector<NodeId> Space::unheard_of(const std::set<NodeId>& heard) const {
  if (!_services.others) return {};
  auto others = _services.others();
  const auto& away = others.away;
  std::erase_if(others.all, [&](const NodeId& id) { return heard.contains(id) && std::find(away.begin(), away.end(), id) == away.end(); });
  return std::move(others.all);
}

Space::HeardView Space::converged_view() {
  // The cached view, while it stands, is the converged answer; one a commit here installed says so from now.
  const auto taken = [&](HeardView cached) {
    if (cached.view.from != ViewFrom::held) return cached;
    std::tie(cached.view.from, cached.view.short_why) = converged_on(cached.view.hash, std::move(cached.view.short_why));
    return cached;
  };
  if (auto cached = cached_view()) return taken(std::move(*cached));
  const auto read = read_record();
  const auto& record = read.record;
  if (auto cached = cached_view()) return taken(std::move(*cached));
  {
    // A commit in between can make what was just installed look stale. That is no
    // error: the coherent state just obtained serves, and the next read refreshes.
    Lock lock(_view_mutex);
    if (_view_state && (_view_generation > record.generation || (_view_generation == record.generation && _view_hash >= record.hash))) {
      HeardView out{SpaceView{_view_generation, _view_revision, _view_hash, _view_state, _view_short}, _view_heard_from};
      if (_view_from == ViewFrom::held && _view_record && _view_record->hash == _view_hash) {
        held_to_converged_locked();
        out.view.short_why = _view_short;
      }
      out.view.from = _view_from == ViewFrom::held ? ViewFrom::converged : _view_from;
      return out;
    }
  }
  HeardView out{SpaceView{record.generation, 0, record.hash, state_of(record), read.short_why}, read.heard};
  out.view.from = read.from;
  return out;
}

std::pair<ViewFrom, std::string> Space::converged_on(const Hash256& hash, std::string short_why) {
  Lock lock(_view_mutex);
  if (_view_record && _view_record->hash == hash) {
    if (_view_from == ViewFrom::held) held_to_converged_locked();
    return {_view_from, _view_short};
  }
  // The view moved on since: this answer is labelled as the view it was would have been.
  if (_replica->set_aside_generation() == 0) return {ViewFrom::converged, std::move(short_why)};
  if (short_why.empty()) short_why = set_aside_why;
  return {ViewFrom::own_head_after_failure, std::move(short_why)};
}

void Space::held_to_converged_locked() {
  // A view a commit here installed is the converged answer, unless a head still stands aside: then it is
  // this node's own head after a merge failed, as cache_record labels a converged read.
  if (_replica->set_aside_generation() == 0) {
    _view_from = ViewFrom::converged;
    _view_aside_only = false;
    return;
  }
  _view_from = ViewFrom::own_head_after_failure;
  _view_aside = true;
  _view_aside_only = _view_short.empty();
  if (_view_short.empty()) _view_short = set_aside_why;
}

bool Space::set_aside_only(const Hash256& hash) const {
  Lock lock(_view_mutex);
  return _view_aside_only && _view_record && _view_record->hash == hash;
}

ComparedView Space::converged_by_majority(dannan::contract::TimePoint by) {
  if (_spec.policy.is_node_local() || !_services.compare) return {converged(), 1, 1};
  auto [head, compared, active, left_out] = _services.compare(by);
  // As read_uncached(): the same read, counted. Short of a majority it is the caller's to refuse.
  const auto record = maybe_reconfigure(head);
  if (_replica->recovery_required()) _replica->mark_recovered();
  SpaceView view{record.generation, 0, record.hash, state_of(record), {}};
  view.from = ViewFrom::converged;
  return {std::move(view), compared, active, std::move(left_out)};
}

ConvergedRecord Space::read_record() {
  if (auto cached = cached_record()) {
    if (cached->from == ViewFrom::held) std::tie(cached->from, cached->short_why) = converged_on(cached->record.hash, std::move(cached->short_why));
    return *cached;
  }
  // Before any peer is asked: one that speaks while the read is out may have answered it already.
  const auto heard = _services.remote ? std::optional(_services.remote().heard) : std::nullopt;
  // The view as installed: a newer one than this read's stands, with its own label.
  // The view as installed, labelled by it: a newer one than this read's stands with its own label,
  // and a converged one while a head stands aside is labelled this node's own (cache_record).
  const auto installed = [&](const Record& record, State state, std::string short_why, std::set<NodeId> heard_from, ViewFrom from) {
    ConvergedRecord out{cache_record(record, std::move(state), std::move(short_why), heard, heard_from, from)};
    Lock lock(_view_mutex);
    out.short_why = _view_short;
    out.from = _view_from;
    out.heard = out.record.hash == record.hash ? std::move(heard_from) : _view_heard_from;
    return out;
  };
  try {
    auto read = read_uncached();
    return installed(read.record, state_of(read.record), std::move(read.short_why), std::move(read.heard), read.from);
  } catch (const MaintenanceStopping&) {
    throw;
  } catch (const std::exception& error) {
    // Reads never wait for peers or for a merge: this node's own head serves, said to be no more.
    const auto heads = usable_heads();
    if (!_replica->recovery_required() && !heads.empty()) {
      const auto own = own_head(heads);
      if (own.generation > 1) {
        auto why = std::string("this node's own head, the read having failed: ") + error.what();
        noted_short(why);
        return installed(own, state_of(own), std::move(why), {}, ViewFrom::own_head_after_failure);
      }
    }
    throw;
  }
}

ConvergedRecord Space::read_base(dannan::contract::TimePoint by) {
  if (_services.converge) return _services.converge(by);
  auto heads = usable_heads();
  if (heads.empty()) throw HeadsNotReady("no head here yet, and this node has no exchange to find one");
  return {heads.size() == 1 ? std::move(heads.front()) : own_head(heads), {}};
}

// R6: a read may commit a policy and clear recovery; one cut short does neither.
ConvergedRecord Space::read_uncached(dannan::contract::TimePoint by) {
  auto read = read_base(by);
  if (!read.short_why.empty()) {
    noted_short(read.short_why);
    return read;
  }
  read.record = maybe_reconfigure(read.record);
  if (_replica->recovery_required()) _replica->mark_recovered();
  return read;
}

void Space::noted_short(const std::string& why) {
  _converged_short.fetch_add(1, std::memory_order_relaxed);
  _logger.debug("head space " + name() + " read cut short: " + why);
  Lock lock(_view_mutex);
  _converged_short_last = why;
}

std::string Space::converged_short_last() const {
  Lock lock(_view_mutex);
  return _converged_short_last;
}

Record Space::maybe_reconfigure(const Record& initial) {
  if (!_spec.reconfigure) return initial;
  const auto reconfigured = _spec.reconfigure(state_of(initial));
  if (!reconfigured) return initial;
  const State& changed = *reconfigured;
  const auto unchanged_fields = _spec.codec->head_fields(state_of(initial));
  check_declaration(&unchanged_fields, _spec.codec->head_fields(changed), *_services.read_nodes());
  // R2: no dot, so its clock equals its parent's. It goes to the active set on the
  // control frame.
  Record proposed;
  proposed.generation = initial.generation + 1;
  proposed.previous = initial.hash;
  proposed.payload = _spec.codec->encode_full(changed);
  proposed.hash = record_hash(proposed.generation, proposed.previous, proposed.payload);
  if (_services.publish_policy) {
    _services.publish_policy(proposed);
  } else {
    HistoryEntry::Body body{};
    (void)accept_locally(proposed, {}, &body);
  }
  _logger.info("metadata policy transition committed generation=" + std::to_string(proposed.generation));
  return cache_record(proposed, changed);
}

void Space::clear_stale_set_aside() const {
  if (_replica->set_aside_generation() && _services.membership_stamp && _set_aside_stamp.load(std::memory_order_acquire) != _services.membership_stamp())
    _replica->clear_set_aside();
}

void HeldHeads::add(const SpaceView& view) {
  Lock lock(_mutex);
  auto& held = _held[view.hash];
  if (held.holds++ == 0) held.view = view;
}

void HeldHeads::drop(const Hash256& head) noexcept {
  Lock lock(_mutex);
  const auto found = _held.find(head);
  if (found != _held.end() && --found->second.holds == 0) _held.erase(found);
}

std::vector<SpaceView> HeldHeads::replaced(std::span<const HeadIdentity> standing) const {
  std::vector<SpaceView> out;
  Lock lock(_mutex);
  for (const auto& [hash, held] : _held)
    if (std::none_of(standing.begin(), standing.end(), [&](const HeadIdentity& at) { return at.hash == hash; })) out.push_back(held.view);
  return out;
}

std::optional<HeadHold> Space::hold(const SpaceView& view) const {
  // Held first and looked at second: a head replaced after the look is one every later sweep finds held.
  std::optional<HeadHold> hold(std::in_place, _held, view);
  const auto standing = usable_head_identities();
  if (std::none_of(standing.begin(), standing.end(), [&](const HeadIdentity& at) { return at.hash == view.hash; })) return std::nullopt;
  return hold;
}

std::optional<Space::Kept> Space::kept() const {
  constexpr int tries = 8;
  auto before = usable_head_identities();
  for (int attempt = 0; attempt < tries; ++attempt) {
    auto held = held_beside(before);
    auto after = usable_head_identities();
    const auto same = [](const HeadIdentity& a, const HeadIdentity& b) { return a.hash == b.hash; };
    if (std::is_permutation(before.begin(), before.end(), after.begin(), after.end(), same)) return Kept{std::move(before), std::move(held)};
    before = std::move(after);
  }
  return std::nullopt;
}

std::vector<HeadIdentity> Space::usable_head_identities() const {
  clear_stale_set_aside();
  return _replica->usable_head_identities();
}

std::vector<Record> Space::usable_heads() const {
  clear_stale_set_aside();
  if (!_replica->set_aside_generation()) {
    _set_aside_count.store(0, std::memory_order_relaxed);
    return _replica->accepted_heads();
  }
  const auto all = _replica->accepted_heads().size();
  auto usable = _replica->usable_heads();
  _set_aside_count.store(all > usable.size() ? all - usable.size() : 0, std::memory_order_relaxed);
  return usable;
}

Record Space::own_head(const std::vector<Record>& heads) const {
  struct Ranked {
    std::vector<uint64_t> sequences;
    HeadClock clock;
    const Record* head;
  };
  std::vector<Ranked> ranked;
  std::optional<std::vector<NodeId>> authors;
  for (const auto& head : heads) {
    try {
      auto clock = _spec.codec->head_fields(state_of(head)).clock;
      if (!authors) authors = _replica->author_ids(_services.self, clock);
      std::vector<uint64_t> sequences;
      for (const auto& author : *authors) {
        const auto found = clock.find(author);
        sequences.push_back(found == clock.end() ? 0 : found->second);
      }
      ranked.push_back({std::move(sequences), std::move(clock), &head});
    } catch (const MaintenanceStopping&) {
      throw;
    } catch (const std::exception&) {
    }
  }
  if (ranked.empty()) return heads.front();
  std::optional<Hash256> shown;
  State shown_state;
  {
    Lock lock(_view_mutex);
    shown = _shown;
    shown_state = _shown_state;
  }
  HeadClock shown_clock;
  if (shown) shown_clock = _spec.codec->head_fields(shown_state).clock;
  // On a tie, what was shown stays shown.
  const auto keeps = [&](const Ranked& one) {
    if (!shown) return 0;
    if (one.head->hash == *shown) return 2;
    return std::all_of(shown_clock.begin(), shown_clock.end(), [&](const auto& entry) { return clock_covers(one.clock, Dot{entry.first, entry.second}); }) ? 1
                                                                                                                                                           : 0;
  };
  // R4: the lower hash then, where the preferred head takes the higher.
  const auto best = std::max_element(ranked.begin(), ranked.end(), [&](const Ranked& a, const Ranked& b) {
    if (a.sequences != b.sequences) return a.sequences < b.sequences;
    if (const auto left = keeps(a), right = keeps(b); left != right) return left < right;
    return a.head->hash > b.head->hash;
  });
  return *best->head;
}

bool Space::set_aside(const Record& head, std::string_view reason) {
  if (_services.membership_stamp) _set_aside_stamp.store(_services.membership_stamp(), std::memory_order_release);
  if (!_replica->set_aside(head.hash, _services.wall->unix_ms())) return false;
  _logger.warn("metadata head set aside until membership changes generation=" + std::to_string(head.generation) + " reason=\"" + std::string(reason) + "\"");
  return true;
}

HeadsReport Space::heads() const {
  HeadsReport out;
  out.certificates = _replica->accepted_head_certificates();
  out.usable = _replica->usable_head_identities();
  out.preferred = _replica->committed_identity();
  out.set_aside_generation = _replica->set_aside_generation();
  out.recovery_required = _replica->recovery_required();
  return out;
}

State Space::state_of(const Record& record) const {
  if (const auto held = _replica->materialized(record.hash); held && held->record.generation == record.generation && held->record.payload == record.payload)
    return held->state;
  return _spec.codec->decode_full(record.payload);
}

Record Space::cache_record(const Record& record, State state, std::string short_why, std::optional<uint64_t> heard, std::optional<std::set<NodeId>> heard_from,
                           ViewFrom from) {
  if (_spec.on_head) _spec.on_head(state);
  // The other head of a merge that failed stands aside, and this node's own serves instead.
  const bool aside = from == ViewFrom::converged && _replica->set_aside_generation() > 0;
  Lock lock(_view_mutex);
  // Reads can complete out of order; never back to an older record.
  if (_view_record && newer_than(_view_record->generation, _view_record->hash, record)) return *_view_record;
  const bool again = _view_record && _view_record->generation == record.generation && _view_record->hash == record.hash;
  if (!again || from != ViewFrom::held) {
    _view_short = std::move(short_why);
    _view_from = from;
    _view_aside = aside;
    _view_aside_only = aside && _view_short.empty();
    if (aside) {
      _view_from = ViewFrom::own_head_after_failure;
      if (_view_short.empty()) _view_short = set_aside_why;
    }
  }
  _view_record = record;
  if (heard_from) _view_heard_from = std::move(*heard_from);
  view_taken_locked();
  if (heard) _view_heard = std::max(_view_heard, *heard);
  if (!_view_state || _view_generation != record.generation || _view_hash != record.hash) {
    const bool moved = !_view_state || [&]() DANNAN_REQUIRES(_view_mutex) {
      const auto before = _spec.codec->head_fields(_view_state).root;
      const auto after = _spec.codec->head_fields(state).root;
      return before != after || !after;
    }();
    _view_state = std::move(state);
    _view_generation = record.generation;
    _view_hash = record.hash;
    if (moved) ++_view_revision;
    _available_generation.store(_view_generation, std::memory_order_release);
    _available_revision.store(_view_revision, std::memory_order_release);
  }
  return record;
}

std::optional<std::chrono::milliseconds> Space::view_age() const {
  const auto now = (_services.view_time ? _services.view_time : _time)->now();
  Lock lock(_view_mutex);
  if (!_view_record) return std::nullopt;
  return std::chrono::floor<std::chrono::milliseconds>(now - _view_taken_at);
}

void Space::view_taken_locked() {
  _view_taken_at = (_services.view_time ? _services.view_time : _time)->now();
  if (_services.view_ttl) _view_until = _view_taken_at + *_services.view_ttl;
  if (_services.remote) {
    const auto remote = _services.remote();
    _view_remote_epoch = remote.epoch;
    _view_remote_generation = remote.generation;
  }
}

bool Space::view_current_locked(uint64_t generation) const {
  if (_services.view_ttl && (_services.view_time ? _services.view_time : _time)->now() >= _view_until) return false;
  if (_replica->committed_generation() > generation) return false;
  if (_view_aside && _replica->set_aside_generation() == 0) return false;
  if (_services.remote) {
    const auto remote = _services.remote();
    if (remote.epoch != _view_remote_epoch || remote.heard != _view_heard) return false;
    // A view cut short is behind what was heard when it was read; only news past that stales it.
    if (remote.generation > (_view_short.empty() ? generation : std::max(generation, _view_remote_generation))) return false;
  }
  return true;
}

std::optional<ConvergedRecord> Space::cached_record() const {
  Lock lock(_view_mutex);
  if (!_view_record || !view_current_locked(_view_record->generation)) return std::nullopt;
  ConvergedRecord out{*_view_record, _view_short};
  out.heard = _view_heard_from;
  out.from = _view_from;
  return out;
}

// The decoded state is valid for its record but no proof the record is current: this
// honours cached_record()'s lifetime, so a missed notice eventually forces a real read.
std::optional<Space::HeardView> Space::cached_view() const {
  Lock lock(_view_mutex);
  if (!_view_record || !_view_state || _view_record->generation != _view_generation || _view_record->hash != _view_hash) return std::nullopt;
  if (!view_current_locked(_view_generation)) return std::nullopt;
  HeardView out{SpaceView{_view_generation, _view_revision, _view_hash, _view_state, _view_short}, _view_heard_from};
  out.view.from = _view_from;
  return out;
}

std::unique_ptr<OpenPut> Space::open_put() {
  HeadClock standing;
  HeadClock closed;
  const auto raise = [](HeadClock& to, const HeadClock& from) {
    for (const auto& [author, number] : from) {
      auto& at = to[author];
      at = std::max(at, number);
    }
  };
  for (const auto& head : usable_heads()) raise(standing, _spec.codec->head_fields(state_of(head)).clock);
  if (const auto facts = _replica->facts()) raise(closed, facts->closed);
  return _replica->open_put(_services.self, standing, closed);
}

// ---- The commit -------------------------------------------------------------

CommitOutcome Space::mutate_delta(const MutationFactory& mutation, size_t retries, std::optional<ExternalIdentity> identity, const TreePause& pause,
                                  const PutClosing& closing) {
  return confirmed(commit_path(mutation, retries, identity, pause, true, {}, closing));
}

// The work's deadline bounds the read a first commit stands on (a founding's survey among it).
CommitOutcome Space::mutate_delta(const dannan::sched::WorkContext& work, const MutationFactory& mutation, size_t retries,
                                  std::optional<ExternalIdentity> identity, const TreePause& pause, const PutClosing& closing) {
  enter(work, mutate_waits, "heads::Space::mutate_delta");
  return confirmed(commit_path(mutation, retries, identity, pause, true, work.deadline(), closing));
}

CommitOutcome Space::mutate(const MutationFactory& mutation, size_t retries, std::optional<ExternalIdentity> identity, const TreePause& pause,
                            const PutClosing& closing) {
  return confirmed(commit_path(mutation, retries, identity, pause, false, {}, closing));
}

CommitOutcome Space::mutate(const dannan::sched::WorkContext& work, const MutationFactory& mutation, size_t retries, std::optional<ExternalIdentity> identity,
                            const TreePause& pause, const PutClosing& closing) {
  enter(work, mutate_waits, "heads::Space::mutate");
  return confirmed(commit_path(mutation, retries, identity, pause, false, work.deadline(), closing));
}

// SpaceSpec::majority: the commit is acknowledged only once a majority hold it. Outside the
// mutation lock, so the offers to the peers hold no commit up. The commit stands here by now, so
// anything but a shortfall or a stop is CommitMayLand.
CommitOutcome Space::confirmed(CommitOutcome outcome) {
  // Asked of no majority, the commit is this node's alone when it answers: one holds it, and one had to.
  outcome.held = 1;
  outcome.needed = 1;
  outcome.members = _services.members ? std::max<size_t>(_services.members(), 1) : 1;
  if (!_spec.majority || _spec.policy.is_node_local()) return outcome;
  try {
    const auto offer = confirm_of_members(outcome.record);
    outcome.held = offer.held;
    outcome.members = offer.members;
    outcome.needed = offer.needed();
  } catch (CommitNotReplicated& error) {
    outcome.held = error.held();
    outcome.needed = error.needed();
    outcome.members = error.members();
    error._outcome = std::move(outcome);
    throw;
  } catch (const contract::MaintenanceStopping&) {
    throw;
  } catch (const std::exception& error) {
    throw CommitMayLand(std::string("the commit stands here, and its majority could not be asked: ") + error.what());
  }
  return outcome;
}

size_t Space::confirm_majority(const Record& record) { return confirm_of_members(record).held; }

MajorityOffer Space::confirm_of_members(const Record& record) {
  if (_spec.policy.is_node_local() || !_services.confirm) return {};
  auto offer = _services.confirm(record);
  if (offer.held >= offer.needed()) return offer;
  const auto why = "commit generation " + std::to_string(record.generation) + " is held by " + std::to_string(offer.held) + " of the " +
                   std::to_string(offer.needed()) + " nodes a majority of " + std::to_string(offer.members) + " members needs";
  throw CommitNotReplicated(why, std::move(offer));
}

size_t Space::confirm_majority() { return confirm_majority(replica().committed()); }

// Refused or may land, told apart: once an attempt has gone to the replica it may stand there,
// whatever ended the commit after it.
CommitOutcome Space::commit_path(const MutationFactory& make, size_t retries, const std::optional<ExternalIdentity>& identity, const TreePause& pause,
                                 bool supplied, dannan::contract::TimePoint by, const PutClosing& closing) {
  bool reached = false;
  try {
    return commit_attempts(make, retries, identity, pause, supplied, by, reached, closing);
  } catch (const CommitNotReplicated&) {
    throw;
  } catch (const MaintenanceStopping&) {
    throw;
  } catch (const std::exception& error) {
    if (!reached) throw;
    throw CommitMayLand(std::string("the commit may stand here: ") + error.what());
  }
}

CommitOutcome Space::commit_attempts(const MutationFactory& make, size_t retries, const std::optional<ExternalIdentity>& identity, const TreePause& pause,
                                     bool supplied, dannan::contract::TimePoint by, bool& reached, const PutClosing& closing) {
  Lock lock(_mutation_mutex);
  // This mutation's dot, kept across retries so an attempt that was accepted after
  // all is recognised rather than made twice.
  std::optional<Dot> dot;
  // The proposal under `dot` that the replica took, if it took one.
  std::optional<Hash256> stands;
  // Whom the read of the peers' heads that this stands on heard; none while it stands on none.
  std::optional<std::set<NodeId>> heard;
  std::vector<NodeId> unheard;
  if (identity && !identity->sequence) throw std::invalid_argument("metadata mutation identity sequence must be non-zero");

  // This node's own head, noted as shown before the edit runs: no read meanwhile goes to a head beside it.
  const auto own_now = [&] {
    Lock choosing(_own_mutex);
    return stand_on_own();
  };
  // An attempt that only finds this node restored is not counted: it has a new author after it, whom no head names.
  // Nor is one whose parent another head passed, which has its own bound.
  size_t remade = 0;
  for (size_t attempt = 0; attempt < retries;) {
    Record current;
    const bool recovering = _replica->recovery_required();
    auto own = recovering ? std::nullopt : own_now();
    if (!own || own->record.generation <= 1) {
      auto read = read_uncached(by);
      // No write stands on a read cut short (the ruling of 2026-12-13): the caller is told why.
      if (!read.short_why.empty()) throw HeadsNotReady("not written: the read of the peers' heads it would stand on was cut short: " + read.short_why);
      current = std::move(read.record);
      unheard = unheard_of(read.heard);
      heard = std::move(read.heard);
      if (recovering) _replica->mark_recovered();
      // The head read, unless local() has shown another since.
      if (auto read_head = own_now(); read_head && read_head->record.generation > 1) current = std::move(read_head->record);
    } else {
      // A mutation asks no peer and waits for no merge. With several heads here it
      // extends the one carrying this node's own latest mutation; the merge follows
      // in the background.
      current = maybe_reconfigure(own->record);
    }

    const auto parent_state = state_of(current);
    const auto parent_fields = _spec.codec->head_fields(parent_state);
    const auto covered = [&] {
      owe(current, std::nullopt);
      (void)cache_record(current, parent_state, {}, std::nullopt, heard);
      CommitOutcome out;
      out.unheard = unheard;
      out.kind = CommitOutcome::Kind::covered;
      out.record = current;
      out.dot = dot;
      out.attempts = attempt + 1;
      return out;
    };
    if (dot && clock_covers(parent_fields.clock, *dot)) {
      // The number alone says it only while this node gives each number once. Not taken yet, it is another commit's;
      // taken, and the author left since, the links say whether it was dropped for one, as far as they reach.
      const bool dropped = stands && _replica->has_left(dot->author) && _replica->history_contains(*stands) && *stands != current.hash &&
                           !_replica->history_is_ancestor(*stands, current.hash);
      if (!dropped && (stands || !_replica->leave_author_of(*dot))) return covered();
    }
    if (dot && _replica->has_left(dot->author)) {
      dot.reset();
      stands.reset();
    }
    if (identity) {
      // Already accepted (before a crash, or merged by a peer).
      const auto found = parent_fields.clock.find(identity->origin);
      if (found != parent_fields.clock.end() && found->second >= identity->sequence) return covered();
    }
    if (_services.scope_refusal) {
      if (const auto why = _services.scope_refusal()) throw std::runtime_error("this node's scope is refused: " + *why);
    }
    if (!dot) dot = _replica->reserve_mutation_dot(_services.self, parent_fields.clock);

    if (_spec.tree && !parent_fields.root) throw std::logic_error("metadata head carries no namespace tree");
    const auto reader = _services.read_nodes();
    const auto nodes = _services.commit_nodes();
    // What every holder has, for a space whose tombstones wait for them; asked here, under the
    // mutation lock, so a sweep never stands on an older table than the head it edits.
    std::optional<HeadClock> holders;
    if (_spec.sweep_after_holders) holders = _services.held_by_all ? _services.held_by_all() : std::optional<HeadClock>(parent_fields.clock);
    const MutationContext context{
        current, parent_state, parent_fields, *dot, identity, *reader, *nodes, wall_ns(*_services.wall), pause, _services.self, holders ? &*holders : nullptr};
    const auto mutation = make(parent_state);
    mutation->edit(context);
    const auto edited = _spec.codec->head_fields(mutation->state());
    if (edited.policy != parent_fields.policy || edited.floor != parent_fields.floor) throw std::runtime_error("mutation attempted to change cluster policy");
    mutation->stamp(context);
    mutation->advance_clock(context);
    mutation->apply(context);

    const auto next = mutation->state();
    check_declaration(&parent_fields, _spec.codec->head_fields(next), *nodes, pause);
    Bytes payload = _spec.codec->encode_full(next);
    if (_costs) _costs->record_bytes_encoded.fetch_add(payload.size(), std::memory_order_relaxed);
    // R1: the dot is already in the clock, and the clock in the payload, so this holds
    // only for an owner whose payload leaves its clock out. A mutation that changes
    // nothing is a new generation.
    if (current.payload == payload) {
      // A yes to what the mutation names all the same: renewed, not claimed, for the standing head's claims hold it.
      auto named = mutation->introduced(context);
      (void)renew_changes(_services.claims, TreeChanges{.nodes = {}, .data = std::move(named.data), .control = std::move(named.control)});
      CommitOutcome out;
      out.kind = CommitOutcome::Kind::unchanged;
      out.record = cache_record(current, next, {}, std::nullopt, heard);
      out.unheard = unheard;
      out.dot = dot;
      out.attempts = attempt + 1;
      return out;
    }

    Record proposed;
    proposed.generation = current.generation + 1;
    proposed.previous = current.hash;
    auto closed_puts = _replica->closed_puts_after(_replica->closed_facts(current.hash).value_or(HeadClock{}), _spec.codec->head_fields(next).clock,
                                                   closing ? closing() : std::nullopt);
    proposed.hash = record_hash(proposed.generation, proposed.previous, payload);
    if (_costs) _costs->record_bytes_hashed.fetch_add(payload.size(), std::memory_order_relaxed);
    proposed.payload = std::move(payload);

    Bytes encoded = supplied ? mutation->delta() : _spec.codec->encode_delta(parent_state, next).value_or(Bytes{});
    Bytes delta_payload;
    if (!encoded.empty() && encoded.size() < proposed.payload.size()) delta_payload = std::move(encoded);

    // This node's own claims, then the commit, both on this node alone. The caller is
    // answered from here; the peers' share is owed.
    const auto retention_started = _time->now();
    OwedClaims owed;
    try {
      owed = claim(*dot, parent_fields, _spec.codec->head_fields(next), mutation->introduced(context), *reader, *nodes, pause);
    } catch (const NodeGone& error) {
      // Nothing is published, and the next attempt writes the node again.
      _logger.warn("metadata mutation made again sequence=" + std::to_string(dot->sequence) + " attempt=" + std::to_string(attempt + 1) + "/" +
                   std::to_string(retries) + " error=" + error.what());
      if (++attempt == retries) throw;
      continue;
    }
    const auto retention_ms = ms_since(*_time, retention_started);

    try {
      CommitOutcome out;
      const auto publish_started = _time->now();
      // From here this attempt may stand, unless the replica turns it away untaken.
      const bool reached_before = reached;
      reached = true;
      // Once one of this number's proposals stands, a head that covers the number may be that one's.
      _replica->await_closed(proposed.hash, std::move(closed_puts));
      const auto became = accept_locally(proposed, delta_payload, &out.body, stands ? nullptr : &*dot, &stands);
      if (became != Replica::Own::taken) {
        reached = reached_before || stands.has_value();
        if (became != Replica::Own::parent_passed) continue;
        const bool late = by != dannan::contract::TimePoint{} && _time->now() >= by;
        if (late || remade == remakes_max) {
          // Not an attempt that failed, so not one the handler below makes again.
          attempt = retries - 1;
          throw HeadsNotReady("not written: another node's head took the place of the head this commit stood on, " + std::to_string(remade + 1) +
                              " times while it was made" + (late ? ", and its deadline has gone" : ""));
        }
        ++remade;
        _remade.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      {
        // The commit is what is shown now, unless a head past its parent already is.
        Lock viewing(_view_mutex);
        if (_shown == proposed.previous) show_locked({proposed.generation, proposed.hash}, next);
      }
      _replica->note_author_accepted(*dot);
      const auto publish_ms = ms_since(*_time, publish_started);
      _mutations.fetch_add(1, std::memory_order_relaxed);
      _retention_ms_total.fetch_add(retention_ms, std::memory_order_relaxed);
      _publish_ms_total.fetch_add(publish_ms, std::memory_order_relaxed);
      raise_to(_retention_ms_max, retention_ms);
      raise_to(_publish_ms_max, publish_ms);
      (void)cache_record(proposed, next, {}, std::nullopt, heard);
      out.unheard = unheard;
      out.claims = owed.claims;
      owe(proposed, std::move(owed));
      out.record = std::move(proposed);
      out.dot = dot;
      out.attempts = attempt + 1;
      return out;
    } catch (const HeadsNotReady& error) {
      // If the commit was accepted but what follows acceptance was interrupted, the
      // head set may already hold it: keep the dot, so the next attempt recognises it
      // rather than minting a second mutation.
      _logger.debug("metadata mutation publish failed sequence=" + std::to_string(dot->sequence) + " attempt=" + std::to_string(attempt + 1) + "/" +
                    std::to_string(retries) + " error=" + error.what());
      if (++attempt == retries) throw;
      // Macha's pace between attempts, not a wait for anything in particular.
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  throw HeadsNotReady("metadata mutation could not be accepted");
}

OwedClaims Space::claim(const Dot& dot, const HeadFields& before, const HeadFields& after, const Introduced& introduced, const TreeNodeStore& reader,
                        const TreeNodeStore& nodes, const TreePause& pause) {
  OwedClaims owed{dot, {}, {}};
  auto& claims = owed.claims;
  claims.data = introduced.data;
  claims.control = introduced.control;
  // Tree nodes this commit introduced need claims, or the collector sees them as
  // unreferenced.
  if (_spec.tree && after.root && before.root != after.root) _spec.tree->collect_changes(before.root, *after.root, reader, claims.control, pause);
  std::sort(claims.data.begin(), claims.data.end());
  claims.data.erase(std::unique(claims.data.begin(), claims.data.end()), claims.data.end());
  std::sort(claims.control.begin(), claims.control.end());
  claims.control.erase(std::unique(claims.control.begin(), claims.control.end()), claims.control.end());
  if (!_services.claims) return owed;

  // Measured for its log line alone. A slow or refused barrier names its phase.
  const auto started = _time->now();
  uint64_t data_ms = 0;
  uint64_t control_ms = 0;
  const auto report = [&](std::string_view outcome) {
    const auto total = ms_since(*_time, started);
    if (total < 250 && outcome == "ok") return;
    _logger.debug("metadata retention barrier dot=" + dannan::identity::to_string(dot.author).substr(0, 6) + ":" + std::to_string(dot.sequence) +
                  " total_ms=" + std::to_string(total) + " data_ms=" + std::to_string(data_ms) + " control_ms=" + std::to_string(control_ms) +
                  " data_objects=" + std::to_string(claims.data.size()) + " control_objects=" + std::to_string(claims.control.size()) +
                  " outcome=" + std::string(outcome));
  };

  // Only an object this commit brings in must be had from a node present. One the parent
  // already named need not: its holder may be away.
  const auto data_started = _time->now();
  const auto elsewhere = _services.claims->retain_data_here(claims.data, dot);
  const std::set<ObjectId> carried(introduced.carried.begin(), introduced.carried.end());
  const auto brought_among = [&](const std::vector<ObjectId>& sorted) {
    std::vector<ObjectId> out;
    for (const auto& id : introduced.brought)
      if (!carried.contains(id) && std::binary_search(sorted.begin(), sorted.end(), id)) out.push_back(id);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
  };
  if (const auto sought = brought_among(elsewhere); !sought.empty()) {
    if (const auto unheld = _services.claims->retain_data(sought, dot); !unheld.empty()) {
      data_ms = ms_since(*_time, data_started);
      report("data-unheld");
      throw HeadsNotReady(refusal_naming(data_unheld_refusal, unheld));
    }
  }
  data_ms = ms_since(*_time, data_started);
  const auto control_started = _time->now();
  const auto control = claims.control.empty() ? ControlClaimed{true, {}} : _services.claims->retain_control_here(claims.control, dot);
  control_ms = ms_since(*_time, control_started);
  if (!control.recorded) {
    report("control-claim-failed");
    throw std::runtime_error(std::string(control_unclaimed_refusal));
  }
  if (const auto unheld = brought_among(control.absent); !unheld.empty()) {
    report("control-unheld");
    throw HeadsNotReady(refusal_naming(control_unheld_refusal, unheld));
  }
  // A claim passes over what the parent named and is not here: another node may hold it. Nobody else
  // holds a node this commit has just made.
  if (const auto gone = nodes.lost()) {
    report("node-gone");
    throw NodeGone("not written: a node of its own tree was gone from this node: " + store::to_string(*gone));
  }
  // After the claims here, so the walk of a member that is behind covers them, and before the acceptance.
  if (!_spec.policy.is_node_local() && !(claims.data.empty() && claims.control.empty()))
    owed.ticket = OwedTicket(*_services.claims, _services.claims->owe_peers(dot, elsewhere));
  _services.claims->claimed();
  report("ok");
  return owed;
}

Replica::Own Space::accept_locally(const Record& record, std::span<const uint8_t> delta, HistoryEntry::Body* body, const Dot* own,
                                   std::optional<Hash256>* taken) {
  if (!valid_record(record)) throw std::runtime_error("cannot publish invalid metadata commit");
  bool stored = false;
  if (delta.empty()) {
    stored = _replica->store_commit(record);
  } else {
    stored = _replica->store_commit(record, delta);
    if (!stored) {
      // The full record is in the proposal. A compact body can be rejected for a
      // missing parent or a delta that does not reconstruct; fall back once.
      _logger.warn("local metadata delta rejected; retrying full record generation=" + std::to_string(record.generation));
      stored = _replica->store_commit(record);
    }
  }
  if (!stored) throw std::runtime_error("local metadata commit store failed");
  if (const auto links = _replica->history_links(record.hash)) *body = links->body;

  // Acceptance is evidence about a completed store, not a second consensus (R5: what
  // `required` counts is how many held it). A mutation publishes to this node alone.
  Acceptance acceptance;
  acceptance.generation = record.generation;
  acceptance.hash = record.hash;
  acceptance.required = 1;
  acceptance.replicas = {_services.self};
  auto result = Replica::Own::refused;
  if (own) {
    const auto before = _replica->committed_identity();
    bool heads_changed = false;
    result = _replica->accept_own_commit(acceptance, *own, &heads_changed);
    if (result == Replica::Own::author_left || result == Replica::Own::parent_passed) return result;
    if (result == Replica::Own::taken) {
      if (taken) *taken = record.hash;
      accepted(acceptance, before, heads_changed);
    }
  } else if (accept(acceptance)) {
    result = Replica::Own::taken;
  }
  if (result == Replica::Own::refused) throw std::runtime_error("local metadata acceptance persistence failed");
  return result;
}

std::optional<std::string> Space::admit(const Hash256& hash, const NodeId& peer) const {
  if (_spec.values_say_references && !_spec.admit && !_spec.admit_rewrite) return std::nullopt;
  std::optional<State> state;
  try {
    if (const auto held = _replica->materialized(hash)) state = held->state;
  } catch (const std::exception&) {
  }
  if (!state) return std::nullopt;
  if (auto refused = declaration_refusal(_spec.codec->head_fields(*state))) return refused;
  if (_spec.admit_rewrite) {
    const auto heads = _replica->usable_head_identities();
    const SpaceSpec::HeldHead held = [&](const Hash256& head) {
      for (const auto& own : heads)
        if (own.hash == head || _replica->history_is_ancestor(head, own.hash)) return true;
      return false;
    };
    if (!held(hash))
      if (auto refused = _spec.admit_rewrite(*state, peer, held)) return refused;
  }
  if (!_spec.admit) return std::nullopt;
  return _spec.admit(*state, peer);
}

std::optional<std::string> Space::declaration_refusal(const HeadFields& fields) const {
  if (!fields.values_say_references || _spec.values_say_references) return std::nullopt;
  return "head space " + name() +
         " records that its values say all their references, and this node opened it without SpaceSpec::values_say_references: open it with a build of its "
         "owner's "
         "that sets it";
}

void Space::check_declaration(const HeadFields* before, const HeadFields& after, const TreeNodeStore& nodes, const TreePause& pause) const {
  const bool stood = before != nullptr && before->values_say_references;
  if (!after.values_say_references) {
    if (stood) throw std::runtime_error("head space " + name() + " records that its values say all their references, and that is never turned off");
    return;
  }
  if (const auto why = declaration_refusal(after)) throw std::runtime_error(*why);
  if (!_spec.tree || !after.root) return;
  if (const auto key = _spec.tree->first_unsaid(stood ? before->root : std::nullopt, *after.root, nodes, pause))
    throw std::runtime_error("head space " + name() + (stood ? " records" : " cannot record") +
                             " that its values say all their references: the value at key '" + *key + "' does not");
}

bool Space::hold_introduced(const Hash256& hash) const {
  if (!_spec.tree) return true;
  try {
    const auto held = _replica->materialized(hash);
    if (!held) return false;
    const auto root = _spec.codec->head_fields(held->state).root;
    if (!root) return true;
    std::optional<ObjectId> before;
    if (held->record.generation > 1 && held->record.previous != Hash256{})
      if (const auto parent = _replica->materialized(held->record.previous)) before = _spec.codec->head_fields(parent->state).root;
    const auto reader = _services.read_nodes();
    const auto introduced = _spec.tree->changes(before, *root, *reader);
    // The walk reads what it descends through; a node it names without reading is asked for too.
    return std::all_of(introduced.nodes.begin(), introduced.nodes.end(), [&](const ObjectId& id) { return reader->get(id).has_value(); }) &&
           renew_changes(_services.claims, introduced);
  } catch (const contract::MaintenanceStopping&) {
    throw;
  } catch (const std::exception& error) {
    _logger.debug("metadata head's tree not held: " + std::string(error.what()));
    return false;
  }
}

bool Space::hold_beyond_own(const Hash256& hash, const std::function<std::chrono::milliseconds()>& left, const TreePause& pause, bool introduced_held) const {
  if (!_spec.tree) return true;
  const auto own = _replica->committed_identity();
  if (own.generation <= 1) return true;
  for (const auto& head : _replica->usable_head_identities())
    if (head.hash == hash || _replica->history_is_ancestor(hash, head.hash)) return true;
  try {
    const auto held = _replica->materialized(hash);
    if (!held) return false;
    if (introduced_held && held->record.previous == own.hash) return true;
    const auto root = _spec.codec->head_fields(held->state).root;
    if (!root) return true;
    std::optional<ObjectId> before;
    if (const auto mine = _replica->materialized(own.hash)) before = _spec.codec->head_fields(mine->state).root;
    const auto reader = _services.read_nodes_within ? _services.read_nodes_within(left) : _services.read_nodes();
    const auto beyond = _spec.tree->changes(before, *root, *reader, pause);
    return std::all_of(beyond.nodes.begin(), beyond.nodes.end(),
                       [&](const ObjectId& id) {
                         if (pause) pause();
                         return reader->get(id).has_value();
                       }) &&
           renew_changes(_services.claims, beyond);
  } catch (const contract::MaintenanceStopping&) {
    throw;
  } catch (const std::exception& error) {
    _logger.debug("metadata head's tree not held: " + std::string(error.what()));
    return false;
  }
}

bool Space::accept(const Acceptance& acceptance, bool* behind_by_clock) {
  const auto before = _replica->committed_identity();
  bool heads_changed = false;
  if (!_replica->accept_commit(acceptance, &heads_changed, behind_by_clock)) return false;
  accepted(acceptance, before, heads_changed);
  return true;
}

void Space::accepted(const Acceptance& acceptance, const HeadIdentity& before, bool heads_changed) {
  const auto after = _replica->committed();
  if (heads_changed && after.hash != before.hash && _services.seed) _services.seed->remember(_services.space, after);
  if (_services.accepted) _services.accepted(acceptance, heads_changed, after);
  notice_if_moved();
}

uint64_t Space::watch(boost::asio::any_io_executor executor, std::function<void(HeadMoved)> notice) {
  if (!notice) throw std::invalid_argument("heads::Space::watch: no notice");
  Lock lock(_watch_mutex);
  // The first watch takes the head as it stands: what it is told of is a move from here.
  if (_watches.empty()) _told = _replica->committed_identity();
  const auto token = _next_watch++;
  _watches.emplace(token, Watch{std::move(executor), std::move(notice), std::make_shared<WatchGate>(), std::make_shared<Moves>()});
  return token;
}

void Space::unwatch(uint64_t token) {
  std::shared_ptr<WatchGate> gate;
  {
    Lock lock(_watch_mutex);
    const auto found = _watches.find(token);
    if (found == _watches.end()) return;
    gate = std::move(found->second.gate);
    _watches.erase(found);
    if (_watches.empty()) _told.reset();
  }
  // Closed with no lock of ours held: it may wait for the notice running on another thread.
  gate->close();
}

size_t Space::watches() const {
  Lock lock(_watch_mutex);
  return _watches.size();
}

Space::~Space() {
  std::vector<std::shared_ptr<WatchGate>> gates;
  {
    Lock lock(_watch_mutex);
    for (auto& [_, watch] : _watches) gates.push_back(std::move(watch.gate));
    _watches.clear();
  }
  for (auto& gate : gates) gate->close();
}

void Space::notice_if_moved() {
  std::vector<Watch> told;
  HeadMoved move;
  {
    // The head is read under the watch lock, so two callers racing tell one chain of
    // moves, each once.
    Lock lock(_watch_mutex);
    if (_watches.empty()) return;
    const auto now = _replica->committed_identity();
    if (_told && *_told == now) return;
    move = {_told.value_or(HeadIdentity{}), now};
    _told = now;
    told.reserve(_watches.size());
    for (const auto& [_, watch] : _watches) {
      {
        Lock queued(watch.moves->mutex);
        watch.moves->queue.push_back(move);
      }
      told.push_back(watch);
    }
  }
  // The executor rule: posted, never called here. A post carries no move: it delivers the
  // oldest one not yet delivered, so a post that reaches the executor late still keeps order.
  for (auto& watch : told)
    boost::asio::post(watch.executor, [gate = std::move(watch.gate), notice = std::move(watch.notice), moves = std::move(watch.moves)] {
      gate->run([&] {
        HeadMoved next;
        {
          Lock queued(moves->mutex);
          next = moves->queue.front();
          moves->queue.pop_front();
        }
        notice(next);
      });
    });
}

Space::Upkeep Space::upkeep_node_local(const std::function<void(const std::set<ObjectId>&)>& collect) {
  if (!_spec.policy.is_node_local()) throw std::logic_error("heads::Space::upkeep_node_local on a space that is not node-local");
  Upkeep out;
  Lock mutation(_mutation_mutex);
  if (_replica->recovery_required()) return out;
  const auto before = _replica->diagnostics().history_records;
  // Nobody else holds this space's history, so nothing waits on its older entries:
  // re-rooted whenever one head stands.
  // A record threshold of two: a history already only its root is left as it is.
  (void)_replica->compact_history_if_safe(2, std::numeric_limits<uint64_t>::max());
  out.truncated = _replica->diagnostics().history_records < before;
  const auto heads = _replica->accepted_heads();
  if (heads.empty() || _replica->diagnostics().history_records > heads.size()) return out;
  std::set<ObjectId> reached;
  if (_spec.tree) {
    const auto reader = _services.read_nodes();
    for (const auto& head : heads) {
      const auto held = _replica->materialized(head.hash);
      if (!held) return out;
      if (const auto root = _spec.codec->head_fields(held->state).root) {
        std::vector<ObjectId> nodes;
        _spec.tree->collect_nodes(*root, *reader, nodes);
        reached.insert(nodes.begin(), nodes.end());
      }
    }
  }
  out.reached = reached.size();
  collect(reached);
  out.collected = true;
  return out;
}

std::optional<ObjectId> Space::root_of(const HeadIdentity& head) const {
  const auto held = _replica->materialized(head.hash);
  if (!held || held->record.generation != head.generation)
    throw HeadsNotReady("heads::Space::changed: this node does not hold the head at generation " + std::to_string(head.generation));
  return _spec.codec->head_fields(held->state).root;
}

SpaceView Space::view_of(const HeadIdentity& head) const {
  const auto held = _replica->materialized(head.hash);
  if (!held || held->record.generation != head.generation)
    throw HeadsNotReady("heads::Space::view_of: this node does not hold the head at generation " + std::to_string(head.generation));
  SpaceView view{held->record.generation, 0, held->record.hash, held->state, {}};
  view.from = ViewFrom::named;
  return view;
}

Space::ReadFailure Space::read_failure(std::span<const HeadIdentity> read, const std::exception& error) const {
  ReadFailure out{error.what(), false};
  if (!dynamic_cast<const TreeNodeUnavailable*>(&error) && !dynamic_cast<const HeadsNotReady*>(&error)) return out;
  const auto standing = _replica->usable_head_identities();
  const auto newest = _replica->committed_identity().generation;
  for (const auto& head : read) {
    if (head.generation > newest || std::find(standing.begin(), standing.end(), head) != standing.end()) continue;
    out.read_again = true;
    out.why += "; the head at generation " + std::to_string(head.generation) + " was replaced and what it named may be gone: read again";
    break;
  }
  return out;
}

void Space::owe(Record head, std::optional<OwedClaims> claims) {
  // A node-local space owes nobody anything (D3).
  if (_spec.policy.is_node_local()) return;
  std::vector<OwedClaims> left;
  {
    Lock lock(_owed_mutex);
    // Only the newest head is offered: its history carries the others.
    _owed_head = std::move(head);
    if (claims) left = queue_owed(std::move(*claims));
  }
  left.clear();
  if (_services.owed_changed) _services.owed_changed();
}

void Space::owe_claims(OwedClaims claims) {
  if (_spec.policy.is_node_local()) return;
  std::vector<OwedClaims> left;
  {
    Lock lock(_owed_mutex);
    left = queue_owed(std::move(claims));
  }
  left.clear();
  if (_services.owed_changed) _services.owed_changed();
}

void OwedTicket::leave() noexcept {
  if (const auto ticket = std::exchange(_ticket, 0); ticket != 0) _barrier->leave_to_walk(ticket);
}

OwedTicket& OwedTicket::operator=(OwedTicket&& other) noexcept {
  if (this == &other) return *this;
  leave();
  _barrier = other._barrier;
  _ticket = std::exchange(other._ticket, 0);
  return *this;
}

std::vector<OwedClaims> Space::queue_owed(OwedClaims claims) {
  std::vector<OwedClaims> left;
  if (claims.claims.data.empty() && claims.claims.control.empty()) {
    left.push_back(std::move(claims));
    return left;
  }
  _owed_claim_bytes += claims.claims.bytes();
  _owed_claims.push_back(std::move(claims));
  while (_owed_claim_bytes > owed_claim_bytes_max && _owed_claims.size() > 1) {
    _owed_claim_bytes -= _owed_claims.front().claims.bytes();
    left.push_back(std::move(_owed_claims.front()));
    _owed_claims.pop_front();
    _owed_left.fetch_add(1, std::memory_order_relaxed);
  }
  return left;
}

std::deque<OwedClaims> Space::take_owed_claims() {
  Lock lock(_owed_mutex);
  _owed_claim_bytes = 0;
  return std::exchange(_owed_claims, {});
}

std::optional<Record> Space::take_owed_head() {
  Lock lock(_owed_mutex);
  return std::exchange(_owed_head, std::nullopt);
}

bool Space::head_owed() const {
  Lock lock(_owed_mutex);
  return _owed_head.has_value();
}

size_t Space::owed_commits() const {
  Lock lock(_owed_mutex);
  return _owed_claims.size() + (_owed_head ? 1 : 0);
}

OwedBacklog Space::owed_backlog() const {
  Lock lock(_owed_mutex);
  return {_owed_claims.size(), _owed_claim_bytes, _owed_left.load(std::memory_order_relaxed)};
}

MutationTiming Space::mutation_timing() const noexcept {
  return {_mutations.load(std::memory_order_relaxed),        _retention_ms_total.load(std::memory_order_relaxed),
          _retention_ms_max.load(std::memory_order_relaxed), _publish_ms_total.load(std::memory_order_relaxed),
          _publish_ms_max.load(std::memory_order_relaxed),   _remade.load(std::memory_order_relaxed)};
}

}  // namespace dagda::heads
