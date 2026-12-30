//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/context.h"

#include <algorithm>
#include <atomic>
#include <boost/asio/post.hpp>
#include <future>
#include <memory>
#include <type_traits>
#include <utility>

#include "dagda/contract/stopping.h"
#include "dagda/detail/deadline.h"
#include "dagda/node.h"
#include "dagda/store/put_claim.h"

namespace dagda {

namespace detail {

// The Context's hold on the node's parts (node.h, ContextCalls): a call touches them only
// inside run() or answer(), counted, and only while the node is open, so stop() waits for it and
// nothing it reaches is torn down under it. Entering never waits, so calls may nest.
class NodeAlive {
 public:
  // Runs `body` if the node is open; false, with nothing run, if not.
  template <class Body>
  static bool run(Node& node, Body&& body) {
    const Entry entry(node._calls);
    if (!entry.calls->alive.load()) return false;
    std::forward<Body>(body)();
    return true;
  }
  // What `body` returns if the node is open; `refused` if not.
  template <class T, class Body>
  static T answer(Node& node, T refused, Body&& body) {
    const Entry entry(node._calls);
    if (!entry.calls->alive.load()) return refused;
    return std::forward<Body>(body)();
  }

 private:
  // Counted before `alive` is read, so a stop that cleared it and then saw no call waits for none
  // that could still reach the parts (both sequentially consistent). Once the count is down the node
  // may be gone, so leaving touches only what this call shares with it.
  struct Entry {
    explicit Entry(std::shared_ptr<ContextCalls> shared) : calls(std::move(shared)) { calls->inside.fetch_add(1); }
    ~Entry() {
      if (calls->inside.fetch_sub(1) != 1 || calls->alive.load()) return;
      dannan::contract::Lock lock(calls->mutex);
      calls->none_inside.notify_all();
    }
    Entry(const Entry&) = delete;
    Entry& operator=(const Entry&) = delete;
    const std::shared_ptr<ContextCalls> calls;
  };
};

}  // namespace detail

namespace {

using detail::NodeAlive;

// A blocking form waits this much past its deadline before it calls the
// completion lost: the completion is due by the deadline, so the margin only
// covers the executor.
constexpr std::chrono::milliseconds completion_margin{5000};

void check_deadline(std::chrono::milliseconds deadline) {
  if (deadline.count() <= 0) throw std::invalid_argument("a deadline must be positive");
}

// Starts the asynchronous form on the node's executor and waits for its
// completion: the blocking forms are this and nothing else.
template <class T, class Start>
T await(Node& node, std::chrono::milliseconds deadline, Start start) {
  auto promise = std::make_shared<std::promise<T>>();
  auto future = promise->get_future();
  const auto& time = node.dannan().time();
  // The deadline is the node's, as the asynchronous form's is: its clock is looked at each
  // second at least, so a stepped clock that stands still keeps the caller waiting.
  const auto until = time.now() + deadline + completion_margin;
  start(time.executor(), [promise](T value) { promise->set_value(std::move(value)); });
  while (future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
    const auto now = time.now();
    if (now >= until) throw std::runtime_error("the store's completion did not arrive by its deadline");
    (void)future.wait_for(
        std::clamp(std::chrono::duration_cast<std::chrono::milliseconds>(until - now), std::chrono::milliseconds(1), std::chrono::milliseconds(1000)));
  }
  return future.get();
}

constexpr const char* heads_off = "this node runs with NodeOptions::heads off, so it opens no head space";
constexpr const char* space_not_open = "no such head space is open here";
constexpr const char* node_stopping = "the node is stopping";

// An outcome that says why not: the node is not open, or is stopping.
template <class T>
T stopping_answer() {
  T out;
  out.why = node_stopping;
  if constexpr (std::is_same_v<T, MutationEvidence>) out.settled = MutationSettled::refused;
  if constexpr (std::is_same_v<T, lease::Acquisition> || std::is_same_v<T, lease::Release>) out.settled = lease::Settled::refused;
  return out;
}

// A refusal, posted to the caller's executor and never called inline.
template <class T, class Done>
void refuse(const boost::asio::any_io_executor& executor, Done done, T refused) {
  boost::asio::post(executor, [done = std::move(done), refused = std::move(refused)] { done(refused); });
}

// A write a node that is not open refuses: settled, and landed nowhere.
WriteEvidence lost_write(const ObjectId& id, store::Durability ack_level, bool deferred) {
  WriteEvidence out;
  out.id = id;
  out.ack_level = ack_level;
  out.deferred = deferred;
  out.settled = true;
  out.lost = true;
  return out;
}

// A write that sent nothing, `why` being this node's part of it.
WriteEvidence unsent_write(Node& node, const ObjectId& id, store::Durability ack_level, bool deferred, std::string why) {
  auto out = lost_write(id, ack_level, deferred);
  auto& here = out.replicas.emplace_back();
  here.node = node.dannan().nodes().self().id;
  here.state = store::ReplicaState::refused;
  here.why = std::move(why);
  return out;
}

// What a put under a writer's hold goes out with.
struct HeldPut {
  std::optional<contract::PutClaim> claim;  // None: nothing may be sent, and `why` says why.
  std::string why;
  std::chrono::milliseconds left{0};  // Of the caller's deadline.
};

// Gives `ids` to the hold, then takes its claim. An id a delete had marked already needs nothing here: a
// holder's claim waits that delete out before the bytes.
HeldPut held_put(Node& node, heads::OperationHold& hold, std::span<const ObjectId> ids, std::chrono::milliseconds deadline) {
  const auto& time = node.dannan().time();
  const auto began = time.now();
  HeldPut out;
  try {
    (void)hold.add(ids);
    out.claim = hold.claim();
  } catch (const std::exception& e) {
    out.why = std::string("no put number could be given: ") + e.what();
    return out;
  }
  out.left = deadline - std::chrono::ceil<std::chrono::milliseconds>(time.now() - began);
  if (out.left.count() <= 0) {
    out.claim.reset();
    out.why = "the deadline passed before the put had its number";
  }
  return out;
}

void check_no_claim(const WriteOptions& options) {
  if (options.claim) throw std::invalid_argument("a write under a hold is claimed by the hold: options.claim must be empty");
}

// Runs `job` on the spaces' thread and answers `done` with its result on `executor`,
// never inline, or at `deadline` with `late`, whichever is first. Nothing starts for a
// caller the deadline has already answered. Refused outright, `refused` answers.
template <class T>
void run_on_spaces(Node& node, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, std::function<void(T)> done, T late, T refused,
                   std::function<T()> job) {
  auto deadline_of = detail::Deadline::make();
  auto shared_done = std::make_shared<std::function<void(T)>>(std::move(done));
  const auto answer = [deadline_of, shared_done, executor](T value) {
    if (!deadline_of->answer()) return;
    boost::asio::post(executor, [shared_done, value = std::move(value)] { (*shared_done)(value); });
  };
  auto* spaces = node.spaces();
  if (!spaces || !spaces->submit([deadline_of, answer, job = std::move(job), refused, spaces] {
        if (deadline_of->answered()) return;
        if (spaces->stopping()) {
          answer(refused);
          return;
        }
        answer(job());
      })) {
    answer(std::move(refused));
    return;
  }
  // The deadline's wait has answered for itself when it runs: it posts `late` directly.
  deadline_of->arm(node.dannan().time(), deadline,
                   [shared_done, executor, late = std::move(late)] { boost::asio::post(executor, [shared_done, late] { (*shared_done)(late); }); });
}

std::optional<WriteEvidence> known(WriteEvidence evidence) {
  if (!evidence.ticket.valid()) return std::nullopt;
  return evidence;
}

}  // namespace

// ---- Version ----------------------------------------------------------------

Context::Context(Node& node, heads::RegisterSpaces& register_spaces)
    : _node(node),
      _domains(node),
      _objects(node),
      _claims(node),
      _leases(node),
      _heads(node),
      _registers(node, register_spaces),
      _tickets(node),
      _activity(node),
      _control(node),
      _devices(node) {}

uint32_t Context::version() const noexcept { return context_version; }

VersionCheck Context::check_version(uint32_t built_against) const noexcept {
  VersionCheck out;
  out.built_against = built_against;
  out.served = context_version;
  out.accepted = built_against >= context_version_frozen && built_against <= context_version;
  if (!out.accepted)
    out.why = "dagda::Context version " + std::to_string(built_against) + " was asked for and this library serves versions " +
              std::to_string(context_version_frozen) + " to " + std::to_string(context_version) + ": rebuild the hosted system against this Dagda";
  return out;
}

void Context::require_version(uint32_t built_against) const {
  const auto check = check_version(built_against);
  if (!check.accepted) throw ContextVersionMismatch(check.why);
}

// ---- A restore from a backup --------------------------------------------------

namespace {

Restored restored_of(const heads::OwnFiles& files, size_t peers_compared) {
  Restored out;
  auto standing = files.standing();
  out.finished = true;
  out.marks = std::move(standing.marks);
  out.own_since_unix_ms = standing.own_since_unix_ms;
  out.peers_compared = peers_compared;
  if (!out.marks.empty())
    out.answer = RestoreAnswer::restored;
  else if (standing.can_tell)
    out.answer = peers_compared == 0 ? RestoreAnswer::own_unchecked : RestoreAnswer::own_checked;
  return out;
}

}  // namespace

Restored Context::state_restored() const {
  return NodeAlive::answer(_node, stopping_answer<Restored>(), [&] { return restored_of(_node.own_files(), 0); });
}

bool Context::clear_state_restored(const std::array<uint8_t, 16>& id) {
  return NodeAlive::answer(_node, false, [&] { return _node.own_files().clear(id); });
}

Restored Context::Heads::restored(const heads::SpaceId& space) const {
  return NodeAlive::answer(_node, stopping_answer<Restored>(), [&] {
    Restored out;
    auto* found = find(space, out.why);
    if (!found) return out;
    // The peers first: a mark one of them brings meanwhile is then in the answer.
    const auto* exchange = _node.spaces()->exchange(space);
    const auto compared = exchange ? exchange->peers_compared() : 0;
    return restored_of(found->replica().own_files(), compared);
  });
}

RestoredWatch Context::Heads::watch_restored(const heads::SpaceId& space, boost::asio::any_io_executor executor,
                                             std::function<void(heads::RestoreMark)> notice) {
  return NodeAlive::answer(_node, stopping_answer<RestoredWatch>(), [&] {
    RestoredWatch out;
    auto* found = find(space, out.why);
    if (!found) return out;
    out.token = found->replica().own_files().watch(std::move(executor), std::move(notice));
    out.watching = true;
    return out;
  });
}

void Context::Heads::unwatch_restored(const heads::SpaceId& space, uint64_t token) {
  // A token from before the stop names nothing now: nothing to withdraw.
  NodeAlive::run(_node, [&] {
    std::string why;
    if (auto* found = find(space, why)) found->replica().own_files().unwatch(token);
  });
}

bool Context::Heads::clear_restored(const heads::SpaceId& space, const std::array<uint8_t, 16>& id) {
  return NodeAlive::answer(_node, false, [&] {
    std::string why;
    auto* found = find(space, why);
    return found && found->replica().own_files().clear(id);
  });
}

// ---- Domains ----------------------------------------------------------------

std::vector<domain::Domain> Context::Domains::list() const { return {_node.options().domain}; }

std::optional<domain::Domain> Context::Domains::describe(const domain::DomainId& id) const {
  if (id != _node.options().domain.id) return std::nullopt;
  return _node.options().domain;
}

// ---- Objects ----------------------------------------------------------------

void Context::Objects::write(store::Bytes data, WriteOptions options, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                             WriteDone done) {
  check_deadline(deadline);
  options.deadline = deadline;
  const auto id = store::object_id(data);
  const auto ack_level = options.ack_level;
  const bool deferred = options.deferred;
  if (!NodeAlive::run(_node, [&] { _node.store().write(id, std::move(data), std::move(options), executor, std::move(done)); }))
    refuse(executor, std::move(done), lost_write(id, ack_level, deferred));
}

WriteEvidence Context::Objects::write(std::span<const uint8_t> data, WriteOptions options, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<WriteEvidence>(_node, deadline, [&](boost::asio::any_io_executor executor, WriteDone done) {
    write(store::Bytes(data.begin(), data.end()), options, deadline, std::move(executor), std::move(done));
  });
}

void Context::Objects::read(const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, ReadDone done) {
  check_deadline(deadline);
  options.deadline = deadline;
  if (!NodeAlive::run(_node, [&] { _node.store().read(id, std::move(options), executor, std::move(done)); })) refuse(executor, std::move(done), ReadResult{});
}

ReadResult Context::Objects::read(const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<ReadResult>(_node, deadline,
                           [&](boost::asio::any_io_executor executor, ReadDone done) { read(id, options, deadline, std::move(executor), std::move(done)); });
}

void Context::Objects::write(const ObjectId& id, store::Bytes data, WriteOptions options, boost::asio::any_io_executor executor, WriteDone done) {
  const auto ack_level = options.ack_level;
  const bool deferred = options.deferred;
  if (!NodeAlive::run(_node, [&] { _node.store().write(id, std::move(data), std::move(options), executor, std::move(done)); }))
    refuse(executor, std::move(done), lost_write(id, ack_level, deferred));
}

WriteEvidence Context::Objects::write(const ObjectId& id, std::span<const uint8_t> data, WriteOptions options) {
  return NodeAlive::answer(_node, lost_write(id, options.ack_level, options.deferred), [&] { return _node.store().write(id, data, std::move(options)); });
}

void Context::Objects::write(heads::OperationHold& hold, store::Bytes data, WriteOptions options, std::chrono::milliseconds deadline,
                             boost::asio::any_io_executor executor, WriteDone done) {
  options.deadline = deadline;
  const auto id = store::object_id(data);
  write(hold, id, std::move(data), std::move(options), std::move(executor), std::move(done));
}

WriteEvidence Context::Objects::write(heads::OperationHold& hold, std::span<const uint8_t> data, WriteOptions options, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<WriteEvidence>(_node, deadline, [&](boost::asio::any_io_executor executor, WriteDone done) {
    write(hold, store::Bytes(data.begin(), data.end()), options, deadline, std::move(executor), std::move(done));
  });
}

void Context::Objects::write(heads::OperationHold& hold, const ObjectId& id, store::Bytes data, WriteOptions options, boost::asio::any_io_executor executor,
                             WriteDone done) {
  check_deadline(options.deadline);
  check_no_claim(options);
  const auto ack_level = options.ack_level;
  const bool deferred = options.deferred;
  if (!NodeAlive::run(_node, [&] {
        const auto held = held_put(_node, hold, {&id, 1}, options.deadline);
        if (!held.claim) {
          refuse(executor, std::move(done), unsent_write(_node, id, ack_level, deferred, held.why));
          return;
        }
        options.claim = held.claim;
        options.deadline = held.left;
        _node.store().write(id, std::move(data), std::move(options), executor, std::move(done));
      }))
    refuse(executor, std::move(done), lost_write(id, ack_level, deferred));
}

WriteEvidence Context::Objects::write(heads::OperationHold& hold, const ObjectId& id, std::span<const uint8_t> data, WriteOptions options) {
  check_deadline(options.deadline);
  check_no_claim(options);
  return NodeAlive::answer(_node, lost_write(id, options.ack_level, options.deferred), [&] {
    const auto held = held_put(_node, hold, {&id, 1}, options.deadline);
    if (!held.claim) return unsent_write(_node, id, options.ack_level, options.deferred, held.why);
    options.claim = held.claim;
    options.deadline = held.left;
    return _node.store().write(id, data, std::move(options));
  });
}

ReadResult Context::Objects::read(const ObjectId& id, ReadOptions options) {
  return NodeAlive::answer(_node, ReadResult{}, [&] { return _node.store().read(id, std::move(options)); });
}

bool Context::Objects::put_here(const ObjectId& id, std::span<const uint8_t> data, dannan::sched::FrameType frame) {
  return NodeAlive::answer(_node, false, [&] { return _node.store().put_here(id, data, frame); });
}

WriteEvidence Context::Objects::put_deferred_here(const ObjectId& id, std::span<const uint8_t> data, dannan::sched::FrameType frame) {
  return NodeAlive::answer(_node, lost_write(id, store::Durability::replicated, true), [&] { return _node.store().put_deferred_here(id, data, frame); });
}

bool Context::Objects::put_here(const ObjectId& id, std::span<const uint8_t> data, dannan::sched::FrameType frame, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return NodeAlive::answer(_node, false, [&] { return _node.store().put_here(id, data, frame, deadline); });
}

WriteEvidence Context::Objects::put_deferred_here(const ObjectId& id, std::span<const uint8_t> data, dannan::sched::FrameType frame,
                                                  std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return NodeAlive::answer(_node, lost_write(id, store::Durability::persisted, true),
                           [&] { return _node.store().put_deferred_here(id, data, frame, deadline); });
}

bool Context::Objects::locally_available(const ObjectId& id) const {
  return NodeAlive::answer(_node, false, [&] { return _node.store().locally_available(id); });
}

bool Context::Objects::cache_local(const ObjectId& id, std::span<const uint8_t> data) {
  return NodeAlive::answer(_node, false, [&] { return _node.store().cache_local(id, data); });
}

bool Context::Objects::hydration_available() const {
  return NodeAlive::answer(_node, false, [&] { return _node.store().hydration_available(); });
}

bool Context::Objects::hydrate(const ObjectId& id, ReadOptions options) {
  return NodeAlive::answer(_node, false, [&] { return _node.store().hydrate(id, std::move(options)); });
}

bool Context::Objects::ensure_local(const ObjectId& id, bool foreground) {
  return NodeAlive::answer(_node, false, [&] { return _node.store().ensure_local(id, foreground); });
}

void Context::Objects::ensure_local(const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                                    LocalDone done) {
  check_deadline(deadline);
  if (!NodeAlive::run(_node, [&] { _node.store().ensure_local(id, std::move(options), deadline, executor, std::move(done)); }))
    refuse(executor, std::move(done), stopping_answer<store::DataLocal>());
}

store::DataLocal Context::Objects::ensure_local(const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<store::DataLocal>(_node, deadline, [&](boost::asio::any_io_executor executor, LocalDone done) {
    ensure_local(id, options, deadline, std::move(executor), std::move(done));
  });
}

uint64_t Context::Objects::reachability_epoch() const {
  return NodeAlive::answer(_node, uint64_t{0}, [&] { return _node.store().reachability_epoch(); });
}

bool Context::Objects::has(const ObjectId& id) const {
  return NodeAlive::answer(_node, false, [&] { return _node.store().has(id); });
}

store::DistributedStore::LogicalCapacity Context::Objects::logical_capacity() const {
  return NodeAlive::answer(_node, store::DistributedStore::LogicalCapacity{}, [&] { return _node.store().logical_capacity(); });
}

void Context::Objects::copies(const ObjectId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, CopiesDone done) {
  check_deadline(deadline);
  if (!NodeAlive::run(_node, [&] { _node.store().copies(id, deadline, executor, std::move(done)); })) {
    store::DistributedStore::CopyCount none;
    none.id = id;
    refuse(executor, std::move(done), std::move(none));
  }
}

store::DistributedStore::CopyCount Context::Objects::copies(const ObjectId& id, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<store::DistributedStore::CopyCount>(
      _node, deadline, [&](boost::asio::any_io_executor executor, CopiesDone done) { copies(id, deadline, std::move(executor), std::move(done)); });
}

void Context::Objects::remove(std::vector<ObjectId> ids, contract::RetentionClock observed, WriteScope writer, std::chrono::milliseconds deadline,
                              boost::asio::any_io_executor executor, RemoveDone done) {
  check_deadline(deadline);
  RemoveEvidence base;
  base.sought = ids;
  std::sort(base.sought.begin(), base.sought.end());
  base.sought.erase(std::unique(base.sought.begin(), base.sought.end()), base.sought.end());
  const bool ran = NodeAlive::run(_node, [&] {
    // Whichever comes first, the delete's end or the deadline, answers; the
    // other is dropped.
    auto deadline_of = detail::Deadline::make();
    auto shared_done = std::make_shared<RemoveDone>(std::move(done));
    deadline_of->arm(_node.dannan().time(), deadline, [shared_done, base, executor] {
      auto evidence = base;
      evidence.why = "the deadline passed with the delete still running; it may yet land on some nodes, and deleting again is harmless";
      boost::asio::post(executor, [shared_done, evidence = std::move(evidence)] { (*shared_done)(evidence); });
    });
    _node.store().remove(std::move(ids), std::move(observed), std::move(writer), deadline, executor, [deadline_of, shared_done](RemoveEvidence evidence) {
      if (!deadline_of->answer()) return;
      (*shared_done)(std::move(evidence));
    });
  });
  if (!ran) {
    base.why = node_stopping;
    refuse(executor, std::move(done), std::move(base));
  }
}

RemoveEvidence Context::Objects::remove(std::vector<ObjectId> ids, contract::RetentionClock observed, WriteScope writer, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<RemoveEvidence>(_node, deadline, [&](boost::asio::any_io_executor executor, RemoveDone done) {
    remove(std::move(ids), std::move(observed), std::move(writer), deadline, std::move(executor), std::move(done));
  });
}

void Context::Objects::unreferenced(UnreferencedQuery query, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, UnreferencedDone done) {
  check_deadline(deadline);
  const bool ran = NodeAlive::run(_node, [&] {
    const auto& options = _node.options();
    const auto retry_window = std::chrono::duration_cast<std::chrono::milliseconds>(options.maintenance.collector.retry_window);
    const auto grace = std::chrono::duration_cast<std::chrono::milliseconds>(options.garbage_grace);
    query.older_than = std::max(query.older_than.value_or(grace), retry_window);
    auto deadline_of = detail::Deadline::make();
    auto shared_done = std::make_shared<UnreferencedDone>(std::move(done));
    deadline_of->arm(_node.dannan().time(), deadline, [shared_done, older_than = *query.older_than, executor] {
      UnreferencedEvidence late;
      late.older_than = older_than;
      late.why = "the deadline passed with the listing still running";
      boost::asio::post(executor, [shared_done, late = std::move(late)] { (*shared_done)(late); });
    });
    _node.store().unreferenced(std::move(query), deadline, executor, [deadline_of, shared_done](UnreferencedEvidence evidence) {
      if (!deadline_of->answer()) return;
      (*shared_done)(std::move(evidence));
    });
  });
  if (!ran) refuse(executor, std::move(done), stopping_answer<UnreferencedEvidence>());
}

UnreferencedEvidence Context::Objects::unreferenced(UnreferencedQuery query, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<UnreferencedEvidence>(_node, deadline, [&](boost::asio::any_io_executor executor, UnreferencedDone done) {
    unreferenced(std::move(query), deadline, std::move(executor), std::move(done));
  });
}

// ---- Claims -----------------------------------------------------------------

void Context::Claims::retain(contract::RetentionClass type, std::vector<ObjectId> ids, contract::RetentionDot dot, WriteScope writer,
                             std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Done done, Scope scope) {
  check_deadline(deadline);
  if (dot.sequence == 0 || dot.origin == contract::NodeId{}) throw std::invalid_argument("a claim's dot needs an origin and a sequence");
  ClaimEvidence base;
  base.type = type;
  base.sought = ids.size();
  const bool ran = NodeAlive::run(_node, [&] {
    // Whichever comes first, the claim's end or the deadline, answers; the
    // other is dropped.
    auto deadline_of = detail::Deadline::make();
    auto shared_done = std::make_shared<Done>(std::move(done));
    deadline_of->arm(_node.dannan().time(), deadline, [shared_done, base, executor] {
      auto evidence = base;
      evidence.why = "the deadline passed with the claim still running; it may yet land, and claiming again is harmless";
      boost::asio::post(executor, [shared_done, evidence = std::move(evidence)] { (*shared_done)(evidence); });
    });
    // The store's work ends by the deadline too, less a reserve for its answer to be posted
    // before the deadline's own (contract version 9).
    const auto work = deadline - std::min(deadline / 10, std::chrono::milliseconds(500));
    _node.store().retain(type, std::move(ids), dot, std::move(writer), scope, work, executor, [deadline_of, shared_done, base](store::RetainOutcome outcome) {
      if (!deadline_of->answer()) return;
      auto evidence = base;
      evidence.finished = outcome.ran;
      evidence.unheld = std::move(outcome.unheld);
      evidence.held_here = outcome.held_here;
      evidence.why = std::move(outcome.why);
      evidence.given_up = std::move(outcome.given_up);
      evidence.owed = outcome.owed;
      (*shared_done)(std::move(evidence));
    });
  });
  if (!ran) {
    base.why = node_stopping;
    refuse(executor, std::move(done), std::move(base));
  }
}

ClaimEvidence Context::Claims::retain(contract::RetentionClass type, std::vector<ObjectId> ids, contract::RetentionDot dot, WriteScope writer,
                                      std::chrono::milliseconds deadline, Scope scope) {
  check_deadline(deadline);
  return await<ClaimEvidence>(_node, deadline, [&](boost::asio::any_io_executor executor, Done done) {
    retain(type, std::move(ids), dot, std::move(writer), deadline, std::move(executor), std::move(done), scope);
  });
}

bool Context::Claims::retained(contract::RetentionClass type, const ObjectId& id) const {
  return NodeAlive::answer(_node, false, [&] { return _node.claims().retained(type, id); });
}

std::vector<ObjectId> Context::Claims::retain_data_here(const std::vector<ObjectId>& ids, const contract::RetentionDot& dot) {
  // Refused, none is held: every id, once each, in order.
  std::vector<ObjectId> unheld(ids);
  std::sort(unheld.begin(), unheld.end());
  unheld.erase(std::unique(unheld.begin(), unheld.end()), unheld.end());
  return NodeAlive::answer(_node, std::move(unheld), [&] { return _node.store().retain_data_here(ids, dot); });
}

// ---- Leases -----------------------------------------------------------------

void Context::Leases::acquire(const std::string& scope, const std::string& name, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                              Done done, size_t rank, std::optional<std::chrono::milliseconds> absence) {
  check_deadline(deadline);
  if (!NodeAlive::run(_node, [&] { _node.lease_keeper().acquire(_node.lease_records(), scope, name, deadline, executor, std::move(done), rank, absence); }))
    refuse(executor, std::move(done), stopping_answer<lease::Acquisition>());
}

lease::Acquisition Context::Leases::acquire(const std::string& scope, const std::string& name, std::chrono::milliseconds deadline, size_t rank,
                                            std::optional<std::chrono::milliseconds> absence) {
  check_deadline(deadline);
  return await<lease::Acquisition>(_node, deadline, [&](boost::asio::any_io_executor executor, Done done) {
    acquire(scope, name, deadline, std::move(executor), std::move(done), rank, absence);
  });
}

void Context::Leases::take_over(const std::string& scope, const std::string& name, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                                Done done) {
  check_deadline(deadline);
  if (!NodeAlive::run(_node, [&] { _node.lease_keeper().take_over(_node.lease_records(), scope, name, deadline, executor, std::move(done)); }))
    refuse(executor, std::move(done), stopping_answer<lease::Acquisition>());
}

lease::Acquisition Context::Leases::take_over(const std::string& scope, const std::string& name, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<lease::Acquisition>(
      _node, deadline, [&](boost::asio::any_io_executor executor, Done done) { take_over(scope, name, deadline, std::move(executor), std::move(done)); });
}

void Context::Leases::release(const std::string& scope, const std::string& name, const lease::Lease& mine, std::chrono::milliseconds deadline,
                              boost::asio::any_io_executor executor, Released done) {
  check_deadline(deadline);
  if (!NodeAlive::run(_node, [&] { _node.lease_keeper().release(_node.lease_records(), scope, name, mine, deadline, executor, std::move(done)); }))
    refuse(executor, std::move(done), stopping_answer<lease::Release>());
}

lease::Release Context::Leases::release(const std::string& scope, const std::string& name, const lease::Lease& mine, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<lease::Release>(_node, deadline, [&](boost::asio::any_io_executor executor, Released done) {
    release(scope, name, mine, deadline, std::move(executor), std::move(done));
  });
}

std::optional<lease::Lease> Context::Leases::read(const std::string& scope, const std::string& name) const {
  return NodeAlive::answer(_node, std::optional<lease::Lease>{}, [&] { return _node.lease_records().read(scope, name); });
}

lease::Standing Context::Leases::standing(const std::string& scope, const std::string& name, const lease::Lease& mine) const {
  return NodeAlive::answer(_node, stopping_answer<lease::Standing>(),
                           [&] { return _node.lease_keeper().standing(mine, _node.lease_records().read(scope, name)); });
}

// ---- Heads ------------------------------------------------------------------

namespace {

// Whether Dannan refused the opened space an advert here, as its exchange counts them.
void note_adverts(dagda::Node& node, SpaceOpened& out) {
  const auto* exchange = node.spaces()->exchange(out.space);
  if (!exchange) return;
  const auto status = exchange->status();
  out.adverts_refused = status.adverts_refused > 0;
  out.adverts_why = status.advert_refused_why;
}

}  // namespace

heads::SpaceId Context::Heads::id_of(std::string_view name) const { return heads::space_id(_node.options().domain.id, name); }

void Context::Heads::open(heads::SpaceSpec spec, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Opened done) {
  check_deadline(deadline);
  SpaceOpened base;
  base.space = id_of(spec.name);
  auto late = base;
  late.why = "the deadline passed with the open still running; it may yet land, and opening again says so";
  auto refused = base;
  refused.why = node_stopping;
  const bool ran = NodeAlive::run(_node, [&] {
    auto open_refused = base;
    open_refused.why = _node.spaces() ? node_stopping : heads_off;
    auto shared_spec = std::make_shared<heads::SpaceSpec>(std::move(spec));
    run_on_spaces<SpaceOpened>(_node, deadline, executor, std::move(done), std::move(late), std::move(open_refused), [node = &_node, base, shared_spec] {
      auto out = base;
      try {
        auto& space = node->spaces()->open(std::move(*shared_spec));
        out.generation = space.replica().generation();
        out.opened = true;
        note_adverts(*node, out);
      } catch (const std::exception& error) {
        out.why = error.what();
      }
      return out;
    });
  });
  if (!ran) refuse(executor, std::move(done), std::move(refused));
}

SpaceOpened Context::Heads::open(heads::SpaceSpec spec, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<SpaceOpened>(_node, deadline,
                            [&](boost::asio::any_io_executor executor, Opened done) { open(std::move(spec), deadline, std::move(executor), std::move(done)); });
}

HeadReadEvidence Context::Heads::current(const heads::SpaceId& space) const {
  return NodeAlive::answer(_node, stopping_answer<HeadReadEvidence>(), [&] {
    HeadReadEvidence out;
    auto* found = find(space, out.why);
    if (!found) return out;
    out.finished = true;
    out.view = found->current();
    return out;
  });
}

void Context::Heads::read(const heads::SpaceId& space, HeadRead how, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Read done,
                          dannan::sched::WorkContext work) {
  check_deadline(deadline);
  HeadReadEvidence late;
  late.why = "the deadline passed with the read still running";
  if (!NodeAlive::run(_node, [&] {
        HeadReadEvidence refused;
        refused.why = _node.spaces() ? node_stopping : heads_off;
        run_on_spaces<HeadReadEvidence>(_node, deadline, executor, std::move(done), std::move(late), std::move(refused), [node = &_node, space, how, work] {
          HeadReadEvidence out;
          auto* found = node->spaces()->find(space);
          if (!found) {
            out.why = space_not_open;
            return out;
          }
          try {
            switch (how) {
              case HeadRead::current:
                out.view = found->current(work);
                break;
              case HeadRead::local:
                out.view = found->local(work);
                break;
              case HeadRead::converged:
                out.view = found->converged(work);
                break;
            }
            out.finished = true;
          } catch (const contract::MaintenanceStopping& stopping) {
            out.stopped = true;
            out.why = stopping.what();
          } catch (const heads::NotFounded& unfounded) {
            // Nobody has written the space, by every member's word: the read finds nothing.
            const auto& unproven = unfounded.unproven();
            out.finished = unproven && unproven->empty();
            if (!out.finished) out.why = unfounded.what();
            if (unproven && !unproven->empty()) {
              out.why += "; not shown to hold no head of the space:";
              for (const auto& member : *unproven) out.why += " " + to_string(member);
            }
          } catch (const std::exception& error) {
            out.why = error.what();
          }
          return out;
        });
      }))
    refuse(executor, std::move(done), stopping_answer<HeadReadEvidence>());
}

HeadReadEvidence Context::Heads::read(const heads::SpaceId& space, HeadRead how, std::chrono::milliseconds deadline, dannan::sched::WorkContext work) {
  check_deadline(deadline);
  return await<HeadReadEvidence>(
      _node, deadline, [&](boost::asio::any_io_executor executor, Read done) { read(space, how, deadline, std::move(executor), std::move(done), work); });
}

namespace {

// A commit that stands here and no majority was seen to hold: not finished, and not refused.
void say_short(MutationEvidence& out, const heads::CommitNotReplicated& short_of) {
  out.settled = MutationSettled::short_of_majority;
  out.short_of_majority = true;
  out.held = short_of.held();
  out.needed = short_of.needed();
  out.members = short_of.members();
  out.not_offered = short_of.not_offered();
  out.unconfirmed = short_of.unconfirmed();
  out.outcome = short_of.outcome();
  out.why = short_of.what();
}

// A commit that ran to its end: what it did, and how many nodes hold it of how many it needed.
void say_finished(MutationEvidence& out, heads::CommitOutcome outcome) {
  out.settled = MutationSettled::finished;
  out.finished = true;
  out.held = outcome.held;
  out.needed = outcome.needed;
  out.members = outcome.members;
  out.outcome = std::move(outcome);
}

// How a commit that threw settled: stopped, may land (heads::CommitMayLand: an attempt reached
// this node's replica), or refused, with nothing written.
void say_thrown(MutationEvidence& out, const std::exception& error) {
  out.why = error.what();
  if (dynamic_cast<const contract::MaintenanceStopping*>(&error)) {
    out.settled = MutationSettled::stopped;
    out.stopped = true;
  } else if (dynamic_cast<const heads::CommitMayLand*>(&error)) {
    out.settled = MutationSettled::may_land;
  } else {
    out.settled = MutationSettled::refused;
  }
}

// The commit's work, bounded by its deadline less what answering takes (a tenth, 500 ms at
// most), or by the caller's own if sooner: a first commit's read of its peers, a founding survey
// among it, ends there and refuses rather than answering late (heads::Space::mutate).
dannan::sched::WorkContext bounded(Node& node, std::chrono::milliseconds deadline, const dannan::sched::WorkContext& work) {
  const auto reserve = std::min<std::chrono::milliseconds>(deadline / 10, std::chrono::milliseconds(500));
  auto by = node.dannan().time().source().now() + (deadline - reserve);
  if (work.deadline() != dannan::contract::TimePoint{} && work.deadline() < by) by = work.deadline();
  return dannan::sched::WorkContext(work.frame_type(), by, work.cancellation(), work.origin(), work.allowed());
}

}  // namespace

HoldOpened Context::Heads::hold(const heads::SpaceId& space, const heads::SpaceView& view) {
  HoldOpened out;
  if (!NodeAlive::run(_node, [&] {
        if (!_node.spaces()) {
          out.why = heads_off;
          return;
        }
        auto* found = _node.spaces()->find(space);
        if (!found) {
          out.why = space_not_open;
          return;
        }
        auto head = found->hold(view);
        if (!head) {
          out.why = "that head stands here no longer: read again";
          return;
        }
        out.hold = std::make_shared<heads::OperationHold>(space, std::move(*head), _node.shared_holds(), [found] { return found->open_put(); });
      }))
    out.why = node_stopping;
  return out;
}

void Context::Heads::commit(const heads::SpaceId& space, heads::MutationFactory mutation, std::chrono::milliseconds deadline,
                            boost::asio::any_io_executor executor, Committed done, std::optional<heads::ExternalIdentity> identity, size_t retries,
                            dannan::sched::WorkContext work, std::shared_ptr<const heads::OperationHold> hold, bool supplied) {
  check_deadline(deadline);
  MutationEvidence late;
  late.why = "the deadline passed with the mutation still running; it may yet land, and its identity, if it has one, will tell";
  // The guard is taken here, once, for mutate() and mutate_delta().
  if (!NodeAlive::run(_node, [&] {
        MutationEvidence refused;
        refused.settled = MutationSettled::refused;
        refused.why = _node.spaces() ? node_stopping : heads_off;
        // One share, however often the job is copied: the last of them is how the commit knows the hold is its alone.
        const auto kept = std::make_shared<const std::shared_ptr<const heads::OperationHold>>(std::move(hold));
        run_on_spaces<MutationEvidence>(
            _node, deadline, executor, std::move(done), std::move(late), std::move(refused),
            [node = &_node, space, mutation = std::move(mutation), identity, retries, work = bounded(_node, deadline, work), kept, supplied] {
              // The hold is kept by this job alone, which ends with the commit and not with its caller's wait.
              MutationEvidence out;
              auto* found = node->spaces()->find(space);
              if (!found) {
                out.settled = MutationSettled::refused;
                out.why = space_not_open;
                return out;
              }
              try {
                const heads::PutClosing closing = [&kept] { return kept->use_count() == 1 ? (*kept)->given() : std::nullopt; };
                say_finished(out, supplied ? found->mutate_delta(work, mutation, retries, identity, {}, closing)
                                           : found->mutate(work, mutation, retries, identity, {}, closing));
              } catch (const heads::CommitNotReplicated& short_of) {
                say_short(out, short_of);
              } catch (const std::exception& error) {
                say_thrown(out, error);
              }
              return out;
            });
      }))
    refuse(executor, std::move(done), stopping_answer<MutationEvidence>());
}

void Context::Heads::mutate(const heads::SpaceId& space, heads::MutationFactory mutation, std::chrono::milliseconds deadline,
                            boost::asio::any_io_executor executor, Committed done, std::optional<heads::ExternalIdentity> identity, size_t retries,
                            dannan::sched::WorkContext work, std::shared_ptr<const heads::OperationHold> hold) {
  commit(space, std::move(mutation), deadline, std::move(executor), std::move(done), identity, retries, work, std::move(hold), false);
}

MutationEvidence Context::Heads::mutate(const heads::SpaceId& space, heads::MutationFactory mutation, std::chrono::milliseconds deadline,
                                        std::optional<heads::ExternalIdentity> identity, size_t retries, dannan::sched::WorkContext work,
                                        std::shared_ptr<const heads::OperationHold> hold) {
  check_deadline(deadline);
  return await<MutationEvidence>(_node, deadline, [&](boost::asio::any_io_executor executor, Committed done) {
    mutate(space, std::move(mutation), deadline, std::move(executor), std::move(done), identity, retries, work, std::move(hold));
  });
}

void Context::Heads::mutate_delta(const heads::SpaceId& space, heads::MutationFactory mutation, std::chrono::milliseconds deadline,
                                  boost::asio::any_io_executor executor, Committed done, std::optional<heads::ExternalIdentity> identity, size_t retries,
                                  dannan::sched::WorkContext work, std::shared_ptr<const heads::OperationHold> hold) {
  commit(space, std::move(mutation), deadline, std::move(executor), std::move(done), identity, retries, work, std::move(hold), true);
}

MutationEvidence Context::Heads::mutate_delta(const heads::SpaceId& space, heads::MutationFactory mutation, std::chrono::milliseconds deadline,
                                              std::optional<heads::ExternalIdentity> identity, size_t retries, dannan::sched::WorkContext work,
                                              std::shared_ptr<const heads::OperationHold> hold) {
  check_deadline(deadline);
  return await<MutationEvidence>(_node, deadline, [&](boost::asio::any_io_executor executor, Committed done) {
    mutate_delta(space, std::move(mutation), deadline, std::move(executor), std::move(done), identity, retries, work, std::move(hold));
  });
}

// ---- Registers --------------------------------------------------------------

heads::RegisterOptions Context::Registers::defaults() {
  heads::RegisterOptions options;
  options.form.stamp = heads::StampKind::hlc;
  return options;
}

int64_t Context::Registers::now() const noexcept { return static_cast<int64_t>(_node.options().wall->unix_ms()) * 1'000'000; }

std::shared_ptr<const heads::RegisterMap> Context::Registers::map_of(const heads::SpaceId& space, std::string& why) const {
  auto found = _spaces.find(space);
  if (!found) why = "no register space of that id was opened here through registers()";
  return found;
}

void Context::Registers::open(std::string name, heads::RegisterOptions options, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                              Opened done) {
  check_deadline(deadline);
  if (options.form.stamp == heads::StampKind::hlc && !options.hlc) options.hlc = &_node.dannan().hlc();
  if (!options.logger) options.logger = _node.dannan().logger("dagda.registers");
  // Every roster member counts (the split rulings); Dannan's context outlives the node's spaces.
  if (!options.members) options.members = [&dannan = _node.dannan()] { return dannan.nodes().roster().size(); };
  // The check before a keep-both founding or a reform (design section 9): the members' word, from
  // the latest record of each the roster holds.
  if (!options.unread)
    options.unread = [&dannan = _node.dannan()] { return heads::members_not_reading_keep_both(dannan.nodes().roster(), dannan.nodes().self().id); };
  const auto unread = options.form.concurrent == heads::ConcurrentRule::keep_both ? options.unread : std::function<std::vector<heads::NodeId>()>{};
  std::shared_ptr<const heads::RegisterMap> map;
  try {
    // Both clocks the node's: a read's budget deadline is set on the node's time source, so the
    // map checks it there (Dannan: a hosted system takes every clock from context.time()).
    map = std::make_shared<const heads::RegisterMap>(std::move(options), *_node.options().wall, _node.dannan().time().source());
  } catch (const std::exception& error) {
    SpaceOpened refused;
    refused.why = error.what();
    boost::asio::post(executor, [done = std::move(done), refused] { done(refused); });
    return;
  }
  const auto id = heads::space_id(_node.options().domain.id, name);
  auto spec = map->spec(std::move(name));
  SpaceOpened base;
  base.space = id;
  auto late = base;
  late.why = "the deadline passed with the open still running; it may yet land, and opening again says so";
  auto stopped = base;
  stopped.why = node_stopping;
  if (!NodeAlive::run(_node, [&] {
        // Kept before the open lands, so a commit racing the completion finds its map; a second open
        // of the same space with other options is refused by the head, never by this table.
        (void)_spaces.try_add(id, map);
        auto refused = base;
        refused.why = _node.spaces() ? node_stopping : heads_off;
        auto shared_spec = std::make_shared<heads::SpaceSpec>(std::move(spec));
        run_on_spaces<SpaceOpened>(_node, deadline, executor, std::move(done), std::move(late), std::move(refused), [node = &_node, base, shared_spec, unread] {
          auto out = base;
          try {
            auto& space = node->spaces()->open(std::move(*shared_spec));
            out.generation = space.replica().generation();
            out.opened = true;
            note_adverts(*node, out);
            // No head here yet: its founding waits on these members (the open itself writes nothing).
            if (unread && out.generation <= 1) out.form_not_read = unread();
          } catch (const std::exception& error) {
            out.why = error.what();
          }
          return out;
        });
      }))
    refuse(executor, std::move(done), std::move(stopped));
}

SpaceOpened Context::Registers::open(std::string name, heads::RegisterOptions options, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<SpaceOpened>(_node, deadline, [&](boost::asio::any_io_executor executor, Opened done) {
    open(std::move(name), std::move(options), deadline, std::move(executor), std::move(done));
  });
}

void Context::Registers::commit(const heads::SpaceId& space, std::vector<heads::RegisterOp> ops, std::chrono::milliseconds deadline,
                                boost::asio::any_io_executor executor, Committed done) {
  auto shared = std::make_shared<std::vector<heads::RegisterOp>>(std::move(ops));
  run(
      space,
      [shared](const heads::RegisterMap& map, std::shared_ptr<heads::RegisterWritten> written) { return map.mutation(std::move(*shared), std::move(written)); },
      true, "dagda::Context::Registers::commit", deadline, std::move(executor), std::move(done));
}

void Context::Registers::reform(const heads::SpaceId& space, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Committed done) {
  run(
      space, [](const heads::RegisterMap& map, std::shared_ptr<heads::RegisterWritten> written) { return map.reform(std::move(written)); }, false,
      "dagda::Context::Registers::reform", deadline, std::move(executor), std::move(done));
}

RegisterEvidence Context::Registers::reform(const heads::SpaceId& space, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<RegisterEvidence>(_node, deadline,
                                 [&](boost::asio::any_io_executor executor, Committed done) { reform(space, deadline, std::move(executor), std::move(done)); });
}

void Context::Registers::run(const heads::SpaceId& space, Build factory, bool delta, const char* origin, std::chrono::milliseconds deadline,
                             boost::asio::any_io_executor executor, Committed done) {
  check_deadline(deadline);
  RegisterEvidence late;
  late.mutation.why = "the deadline passed with the commit still running; it may yet land";
  const bool ran = NodeAlive::run(_node, [&] {
    RegisterEvidence refused;
    refused.mutation.settled = MutationSettled::refused;
    refused.mutation.why = _node.spaces() ? node_stopping : heads_off;
    std::string why;
    auto map = map_of(space, why);
    if (!map) {
      RegisterEvidence unknown;
      unknown.mutation.settled = MutationSettled::refused;
      unknown.mutation.why = why;
      refuse(executor, std::move(done), std::move(unknown));
      return;
    }
    run_on_spaces<RegisterEvidence>(
        _node, deadline, executor, std::move(done), std::move(late), std::move(refused),
        [node = &_node, space, map, factory = std::move(factory), delta,
         work = bounded(_node, deadline, dannan::sched::WorkContext(dannan::sched::FrameType::loader, {}, nullptr, origin))]() mutable {
          RegisterEvidence out;
          auto* found = node->spaces()->find(space);
          if (!found) {
            out.mutation.settled = MutationSettled::refused;
            out.mutation.why = space_not_open;
            return out;
          }
          const auto written = std::make_shared<heads::RegisterWritten>();
          try {
            auto mutation = factory(*map, written);
            say_finished(out.mutation, delta ? found->mutate_delta(work, std::move(mutation)) : found->mutate(work, std::move(mutation)));
            out.written = written->versions;
          } catch (const heads::CommitNotReplicated& short_of) {
            say_short(out.mutation, short_of);
            out.written = written->versions;
          } catch (const heads::RegisterConflict& conflict) {
            out.conflict = conflict.key();
            out.found = conflict.found();
            out.mutation.settled = MutationSettled::refused;
            out.mutation.why = conflict.what();
          } catch (const heads::FormNotRead& unread) {
            out.form_not_read = unread.members();
            say_thrown(out.mutation, unread);
          } catch (const std::exception& error) {
            say_thrown(out.mutation, error);
          }
          return out;
        });
  });
  if (!ran) {
    RegisterEvidence stopped;
    stopped.mutation.settled = MutationSettled::refused;
    stopped.mutation.why = node_stopping;
    refuse(executor, std::move(done), std::move(stopped));
  }
}

RegisterEvidence Context::Registers::commit(const heads::SpaceId& space, std::vector<heads::RegisterOp> ops, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<RegisterEvidence>(_node, deadline, [&](boost::asio::any_io_executor executor, Committed done) {
    commit(space, std::move(ops), deadline, std::move(executor), std::move(done));
  });
}

namespace {

// Runs a register read on the spaces' thread, as Registers' reads do, at `at` or, with none,
// at the space's current view: `read` is given the map, the view and a node store to read
// through. A result with an `at` is told the head it read. `compared`: the heads `read` takes for
// itself, when they are not that one.
template <class T>
void register_read(Node& node, const heads::SpaceId& space, std::optional<heads::HeadIdentity> at, std::shared_ptr<const heads::RegisterMap> map,
                   std::string why_unknown, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, std::function<void(T)> done,
                   std::function<void(T&, const heads::RegisterMap&, const heads::SpaceView&, const heads::Space&, const heads::TreeNodeStore&)> read,
                   std::vector<heads::HeadIdentity> compared = {}) {
  // The node first: a stopped node says so whatever the register table holds.
  const bool ran = NodeAlive::run(node, [&] {
    if (!map) {
      T unknown;
      unknown.why = std::move(why_unknown);
      refuse(executor, std::move(done), std::move(unknown));
      return;
    }
    T late;
    late.why = "the deadline passed with the read still running";
    T refused;
    refused.why = node.spaces() ? node_stopping : heads_off;
    run_on_spaces<T>(node, deadline, executor, std::move(done), std::move(late), std::move(refused),
                     [node = &node, space, at, map, read = std::move(read), compared = std::move(compared)] {
                       T out;
                       auto* found = node->spaces()->find(space);
                       if (!found) {
                         out.why = space_not_open;
                         return out;
                       }
                       auto heads_read = compared;
                       if (heads_read.empty() && at) heads_read.push_back(*at);
                       try {
                         const auto view = at ? std::optional<heads::SpaceView>(found->view_of(*at)) : found->current();
                         if (!view) {
                           out.why = "no head of this space is decoded here yet";
                           return out;
                         }
                         if (heads_read.empty()) heads_read.push_back({view->generation, view->hash});
                         if constexpr (requires { out.at; }) out.at = heads::HeadIdentity{view->generation, view->hash};
                         if constexpr (requires { out.from; }) out.from = view->from;
                         const auto reader = found->reader();
                         read(out, *map, *view, *found, *reader);
                         out.finished = true;
                       } catch (const std::exception& error) {
                         auto failure = found->read_failure(heads_read, error);
                         out.why = std::move(failure.why);
                         out.read_again = failure.read_again;
                       }
                       return out;
                     });
  });
  if (!ran) refuse(executor, std::move(done), stopping_answer<T>());
}

// The reads at the current view or a named head, one body each.
void read_key(Node& node, std::shared_ptr<const heads::RegisterMap> map, std::string why, const heads::SpaceId& space, std::optional<heads::HeadIdentity> at,
              std::string key, bool with_tombstones, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Context::Registers::Read done) {
  register_read<RegisterRead>(node, space, at, std::move(map), std::move(why), deadline, std::move(executor), std::move(done),
                              [key = std::move(key), with_tombstones](RegisterRead& out, const heads::RegisterMap& registers, const heads::SpaceView& view,
                                                                      const heads::Space&, const heads::TreeNodeStore& nodes) {
                                // The entry's live view: its value, and beside it the key's other registers. A
                                // tombstone above a live sibling reads as absent through get(), the conflict shown.
                                auto found = registers.get_register(view, key, nodes);
                                if (!found) return;
                                out.siblings = std::move(found->siblings);
                                found->siblings.clear();
                                if (with_tombstones || !found->tombstone) out.value = std::move(*found);
                              });
}

void list_keys(Node& node, std::shared_ptr<const heads::RegisterMap> map, std::string why, const heads::SpaceId& space, std::optional<heads::HeadIdentity> at,
               std::string prefix, dannan::sched::Cursor<std::string> from, size_t operations, std::chrono::milliseconds deadline,
               boost::asio::any_io_executor executor, Context::Registers::Listed done) {
  register_read<RegisterList>(
      node, space, at, std::move(map), std::move(why), deadline, std::move(executor), std::move(done),
      [prefix = std::move(prefix), from = std::move(from), operations, deadline, node = &node](
          RegisterList& out, const heads::RegisterMap& registers, const heads::SpaceView& view, const heads::Space&, const heads::TreeNodeStore& nodes) {
        dannan::sched::Budget budget;
        budget.operations(operations).deadline(node->dannan().time().source().now() + deadline);
        out.page = registers.list(view, prefix, from, budget, nodes);
      });
}

}  // namespace

void Context::Registers::get(const heads::SpaceId& space, std::string key, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                             Read done) {
  check_deadline(deadline);
  std::string why;
  auto map = map_of(space, why);
  read_key(_node, std::move(map), std::move(why), space, std::nullopt, std::move(key), false, deadline, std::move(executor), std::move(done));
}

RegisterRead Context::Registers::get(const heads::SpaceId& space, std::string key, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<RegisterRead>(
      _node, deadline, [&](boost::asio::any_io_executor executor, Read done) { get(space, std::move(key), deadline, std::move(executor), std::move(done)); });
}

void Context::Registers::get_register(const heads::SpaceId& space, std::string key, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                                      Read done) {
  check_deadline(deadline);
  std::string why;
  auto map = map_of(space, why);
  read_key(_node, std::move(map), std::move(why), space, std::nullopt, std::move(key), true, deadline, std::move(executor), std::move(done));
}

RegisterRead Context::Registers::get_register(const heads::SpaceId& space, std::string key, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<RegisterRead>(_node, deadline, [&](boost::asio::any_io_executor executor, Read done) {
    get_register(space, std::move(key), deadline, std::move(executor), std::move(done));
  });
}

void Context::Registers::list(const heads::SpaceId& space, std::string prefix, dannan::sched::Cursor<std::string> from, size_t operations,
                              std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Listed done) {
  check_deadline(deadline);
  std::string why;
  auto map = map_of(space, why);
  list_keys(_node, std::move(map), std::move(why), space, std::nullopt, std::move(prefix), std::move(from), operations, deadline, std::move(executor),
            std::move(done));
}

RegisterList Context::Registers::list(const heads::SpaceId& space, std::string prefix, dannan::sched::Cursor<std::string> from, size_t operations,
                                      std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<RegisterList>(_node, deadline, [&](boost::asio::any_io_executor executor, Listed done) {
    list(space, std::move(prefix), std::move(from), operations, deadline, std::move(executor), std::move(done));
  });
}

void Context::Registers::get_at(const heads::SpaceId& space, heads::HeadIdentity at, std::string key, std::chrono::milliseconds deadline,
                                boost::asio::any_io_executor executor, Read done) {
  check_deadline(deadline);
  std::string why;
  auto map = map_of(space, why);
  read_key(_node, std::move(map), std::move(why), space, at, std::move(key), false, deadline, std::move(executor), std::move(done));
}

RegisterRead Context::Registers::get_at(const heads::SpaceId& space, heads::HeadIdentity at, std::string key, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<RegisterRead>(_node, deadline, [&](boost::asio::any_io_executor executor, Read done) {
    get_at(space, at, std::move(key), deadline, std::move(executor), std::move(done));
  });
}

void Context::Registers::get_register_at(const heads::SpaceId& space, heads::HeadIdentity at, std::string key, std::chrono::milliseconds deadline,
                                         boost::asio::any_io_executor executor, Read done) {
  check_deadline(deadline);
  std::string why;
  auto map = map_of(space, why);
  read_key(_node, std::move(map), std::move(why), space, at, std::move(key), true, deadline, std::move(executor), std::move(done));
}

RegisterRead Context::Registers::get_register_at(const heads::SpaceId& space, heads::HeadIdentity at, std::string key, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<RegisterRead>(_node, deadline, [&](boost::asio::any_io_executor executor, Read done) {
    get_register_at(space, at, std::move(key), deadline, std::move(executor), std::move(done));
  });
}

void Context::Registers::list_at(const heads::SpaceId& space, heads::HeadIdentity at, std::string prefix, dannan::sched::Cursor<std::string> from,
                                 size_t operations, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Listed done) {
  check_deadline(deadline);
  std::string why;
  auto map = map_of(space, why);
  list_keys(_node, std::move(map), std::move(why), space, at, std::move(prefix), std::move(from), operations, deadline, std::move(executor), std::move(done));
}

RegisterList Context::Registers::list_at(const heads::SpaceId& space, heads::HeadIdentity at, std::string prefix, dannan::sched::Cursor<std::string> from,
                                         size_t operations, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<RegisterList>(_node, deadline, [&](boost::asio::any_io_executor executor, Listed done) {
    list_at(space, at, std::move(prefix), std::move(from), operations, deadline, std::move(executor), std::move(done));
  });
}

void Context::Registers::changed(const heads::SpaceId& space, heads::HeadIdentity before, heads::HeadIdentity after, std::string prefix,
                                 dannan::sched::Cursor<std::string> from, size_t operations, std::chrono::milliseconds deadline,
                                 boost::asio::any_io_executor executor, Changed done) {
  check_deadline(deadline);
  std::string why;
  auto map = map_of(space, why);
  register_read<RegisterChanges>(
      _node, space, std::nullopt, std::move(map), std::move(why), deadline, std::move(executor), std::move(done),
      [before, after, prefix = std::move(prefix), from = std::move(from), operations, deadline, node = &_node](
          RegisterChanges& out, const heads::RegisterMap& registers, const heads::SpaceView&, const heads::Space& found, const heads::TreeNodeStore& nodes) {
        dannan::sched::Budget budget;
        budget.operations(operations).deadline(node->dannan().time().source().now() + deadline);
        out.page = registers.changed(found.view_of(before), found.view_of(after), prefix, from, budget, nodes);
      },
      {before, after});
}

RegisterChanges Context::Registers::changed(const heads::SpaceId& space, heads::HeadIdentity before, heads::HeadIdentity after, std::string prefix,
                                            dannan::sched::Cursor<std::string> from, size_t operations, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<RegisterChanges>(_node, deadline, [&](boost::asio::any_io_executor executor, Changed done) {
    changed(space, before, after, std::move(prefix), std::move(from), operations, deadline, std::move(executor), std::move(done));
  });
}

void Context::Heads::read_tree(const heads::SpaceId& space, std::optional<heads::HeadIdentity> at, std::chrono::milliseconds deadline,
                               boost::asio::any_io_executor executor,
                               std::function<void(const heads::Space&, const heads::SpaceView&, const heads::TreeNodeStore&)> read,
                               std::function<void(TreeRead)> done) {
  check_deadline(deadline);
  TreeRead late;
  late.why = "the deadline passed with the read still running";
  // The guard is taken here, once, for lookup() and list().
  if (!NodeAlive::run(_node, [&] {
        TreeRead refused;
        refused.why = _node.spaces() ? node_stopping : heads_off;
        run_on_spaces<TreeRead>(_node, deadline, executor, std::move(done), std::move(late), std::move(refused),
                                [node = &_node, space, at, read = std::move(read)] {
                                  TreeRead out;
                                  auto* found = node->spaces()->find(space);
                                  if (!found) {
                                    out.why = space_not_open;
                                    return out;
                                  }
                                  std::vector<heads::HeadIdentity> heads_read;
                                  if (at) heads_read.push_back(*at);
                                  try {
                                    const auto view = at ? std::optional<heads::SpaceView>(found->view_of(*at)) : found->current();
                                    if (!view) {
                                      out.why = "no head of this space is decoded here yet";
                                      return out;
                                    }
                                    if (heads_read.empty()) heads_read.push_back({view->generation, view->hash});
                                    const auto reader = found->reader();
                                    read(*found, *view, *reader);
                                    out.at = heads::HeadIdentity{view->generation, view->hash};
                                    out.from = view->from;
                                    out.finished = true;
                                  } catch (const std::exception& error) {
                                    auto failure = found->read_failure(heads_read, error);
                                    out.why = std::move(failure.why);
                                    out.read_again = failure.read_again;
                                  }
                                  return out;
                                });
      }))
    refuse(executor, std::move(done), stopping_answer<TreeRead>());
}

std::optional<ObjectId> Context::Heads::tree_root(const heads::Space& space, const heads::SpaceView& view) { return space.fields(view).root; }

const dannan::contract::TimeSource& Context::Heads::time_source() const { return _node.dannan().time().source(); }

heads::Space* Context::Heads::find(const heads::SpaceId& space, std::string& why) const {
  auto* spaces = _node.spaces();
  auto* found = spaces ? spaces->find(space) : nullptr;
  if (!found) why = spaces ? space_not_open : heads_off;
  return found;
}

bool Context::Heads::with_space(const heads::SpaceId& space, std::string& why, const std::function<void(heads::Space&)>& use) const {
  bool used = false;
  const bool open = NodeAlive::run(_node, [&] {
    auto* found = find(space, why);
    if (!found) return;
    use(*found);
    used = true;
  });
  if (!open) why = node_stopping;
  return used;
}

HeadWatch Context::Heads::watch(const heads::SpaceId& space, boost::asio::any_io_executor executor, std::function<void(heads::HeadMoved)> notice) {
  return NodeAlive::answer(_node, stopping_answer<HeadWatch>(), [&] {
    HeadWatch out;
    auto* found = find(space, out.why);
    if (!found) return out;
    out.token = found->watch(std::move(executor), std::move(notice));
    out.watching = true;
    return out;
  });
}

void Context::Heads::unwatch(const heads::SpaceId& space, uint64_t token) {
  // A token from before the stop names nothing now: nothing to withdraw.
  NodeAlive::run(_node, [&] {
    std::string why;
    if (auto* found = find(space, why)) found->unwatch(token);
  });
}

namespace {

CaughtUp caught_up_of(heads::CaughtUpReport report) {
  CaughtUp out;
  out.finished = report.why.empty();
  out.caught_up = out.finished && report.caught_up;
  out.peers_compared = report.peers_compared;
  out.behind = std::move(report.behind);
  out.unheard = std::move(report.unheard);
  out.at = report.at;
  out.why = std::move(report.why);
  return out;
}

}  // namespace

void Context::Heads::caught_up(const heads::SpaceId& space, heads::Freshness freshness, std::chrono::milliseconds deadline,
                               boost::asio::any_io_executor executor, std::function<void(CaughtUp)> done) {
  check_deadline(deadline);
  CaughtUp out;
  out.why = node_stopping;
  NodeAlive::run(_node, [&] {
    out.why.clear();
    auto* found = find(space, out.why);
    auto* exchange = found ? _node.spaces()->exchange(space) : nullptr;
    if (exchange && exchange->caught_up()) {
      exchange->caught_up()->query(freshness, deadline, executor,
                                   [done = std::move(done)](heads::CaughtUpReport report) { done(caught_up_of(std::move(report))); });
      done = nullptr;
      return;
    }
    if (found) {
      // A node-local space has no peers to be behind.
      out.finished = true;
      out.caught_up = true;
      out.at = found->replica().committed_identity();
    }
  });
  // Unless the exchange took it: refused, not open here, or a node-local space.
  if (done) boost::asio::post(executor, [done = std::move(done), out = std::move(out)] { done(out); });
}

CaughtUpWatch Context::Heads::watch_caught_up(const heads::SpaceId& space, boost::asio::any_io_executor executor, std::function<void(CaughtUp)> notice) {
  return NodeAlive::answer(_node, stopping_answer<CaughtUpWatch>(), [&] {
    CaughtUpWatch out;
    auto* found = find(space, out.why);
    if (!found) return out;
    out.watching = true;
    if (auto* exchange = _node.spaces()->exchange(space); exchange && exchange->caught_up()) {
      out.token = exchange->caught_up()->watch(std::move(executor),
                                               [notice = std::move(notice)](heads::CaughtUpReport report) { notice(caught_up_of(std::move(report))); });
      return out;
    }
    CaughtUp alone;
    alone.finished = true;
    alone.caught_up = true;
    alone.at = found->replica().committed_identity();
    boost::asio::post(executor, [notice = std::move(notice), alone = std::move(alone)] { notice(alone); });
    return out;
  });
}

void Context::Heads::unwatch_caught_up(const heads::SpaceId& space, uint64_t token) {
  // A token from before the stop names nothing now: nothing to withdraw.
  NodeAlive::run(_node, [&] {
    auto* spaces = _node.spaces();
    if (!spaces) return;
    if (auto* exchange = spaces->exchange(space); exchange && exchange->caught_up()) exchange->caught_up()->unwatch(token);
  });
}

HeadsEvidence Context::Heads::heads(const heads::SpaceId& space) const {
  return NodeAlive::answer(_node, stopping_answer<HeadsEvidence>(), [&] {
    HeadsEvidence out;
    auto* found = find(space, out.why);
    if (!found) return out;
    out.known = true;
    out.report = found->heads();
    out.owed = found->owed_backlog();
    if (auto* exchange = _node.spaces()->exchange(space)) {
      out.status = exchange->status();
      out.convergence = exchange->demand();
    }
    return out;
  });
}

// ---- Tickets ----------------------------------------------------------------

namespace {

// The tickets a node that is not open no longer knows: each settled, with nothing to report.
std::vector<WriteEvidence> unknown_tickets(const std::vector<Ticket>& tickets) {
  std::vector<WriteEvidence> out(tickets.size());
  for (size_t i = 0; i < tickets.size(); ++i) {
    out[i].ticket = tickets[i];
    out[i].settled = true;
  }
  return out;
}

}  // namespace

std::optional<WriteEvidence> Context::Tickets::status(Ticket ticket) const {
  return NodeAlive::answer(_node, std::optional<WriteEvidence>{}, [&] { return _node.store().status(ticket); });
}

void Context::Tickets::wait(Ticket ticket, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Done done) {
  check_deadline(deadline);
  if (!NodeAlive::run(_node, [&] {
        _node.store().wait(ticket, deadline, executor, [done = std::move(done)](WriteEvidence evidence) { done(known(std::move(evidence))); });
      }))
    refuse(executor, std::move(done), std::optional<WriteEvidence>{});
}

std::optional<WriteEvidence> Context::Tickets::wait(Ticket ticket, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<std::optional<WriteEvidence>>(
      _node, deadline, [&](boost::asio::any_io_executor executor, Done done) { wait(ticket, deadline, std::move(executor), std::move(done)); });
}

void Context::Tickets::wait_complete(Ticket ticket, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Done done) {
  check_deadline(deadline);
  if (!NodeAlive::run(_node, [&] {
        _node.store().wait_complete(ticket, deadline, executor, [done = std::move(done)](WriteEvidence evidence) { done(known(std::move(evidence))); });
      }))
    refuse(executor, std::move(done), std::optional<WriteEvidence>{});
}

std::optional<WriteEvidence> Context::Tickets::wait_complete(Ticket ticket, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<std::optional<WriteEvidence>>(
      _node, deadline, [&](boost::asio::any_io_executor executor, Done done) { wait_complete(ticket, deadline, std::move(executor), std::move(done)); });
}

void Context::Tickets::wait(std::vector<Ticket> tickets, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, ManyDone done) {
  check_deadline(deadline);
  auto unknown = unknown_tickets(tickets);
  if (!NodeAlive::run(_node, [&] { _node.store().wait(std::move(tickets), deadline, executor, std::move(done)); }))
    refuse(executor, std::move(done), std::move(unknown));
}

std::vector<WriteEvidence> Context::Tickets::wait(const std::vector<Ticket>& tickets, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return NodeAlive::answer(_node, unknown_tickets(tickets), [&] { return _node.store().wait(tickets, deadline); });
}

// ---- Activity ---------------------------------------------------------------

void Context::Activity::note(dannan::sched::WorkClass work) {
  NodeAlive::run(_node, [&] { _node.activity().note(work); });
}

void Context::Activity::note(dannan::sched::FrameType frame, uint64_t bytes) {
  NodeAlive::run(_node, [&] { _node.activity().note(frame, bytes); });
}

std::chrono::milliseconds Context::Activity::idle_for(dannan::sched::WorkClass work) const {
  return NodeAlive::answer(_node, std::chrono::milliseconds(0), [&] { return _node.activity().idle_for(work); });
}

uint64_t Context::Activity::take_bytes(dannan::sched::FrameType frame) {
  return NodeAlive::answer(_node, uint64_t{0}, [&] { return _node.activity().take_bytes(frame); });
}

// ---- Control ----------------------------------------------------------------

bool Context::Control::has(const ObjectId& id) const {
  return NodeAlive::answer(_node, false, [&] { return _node.control().has(id); });
}

std::optional<store::Bytes> Context::Control::get(const ObjectId& id) const {
  return NodeAlive::answer(_node, std::optional<store::Bytes>{}, [&] { return _node.control().get(id); });
}

bool Context::Control::put(const ObjectId& id, std::span<const uint8_t> data) {
  return NodeAlive::answer(_node, false, [&] {
    // On record before the bytes are renewed: a removal beside it sees the record or the renewed age.
    (void)_node.claims().put_again(contract::RetentionClass::control, id, _node.options().wall->unix_ms());
    return _node.control().put(id, data);
  });
}

ControlPut Context::Control::put(heads::OperationHold& hold, const ObjectId& id, std::span<const uint8_t> data, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return NodeAlive::answer(_node, stopping_answer<ControlPut>(), [&] {
    ControlPut out;
    const auto& time = _node.dannan().time();
    const auto end = time.now() + deadline;
    const auto held = held_put(_node, hold, {&id, 1}, deadline);
    if (!held.claim) {
      out.why = held.why;
      return out;
    }
    switch (store::claim_put(_node.data().claim_locks(), _node.claims(), contract::RetentionClass::control, id, *held.claim, time.source(), end)) {
      case store::PutClaimed::stands:
        break;
      case store::PutClaimed::closed:
        out.put_closed = true;
        out.why = "the hold's put number is closed here: put again under a new hold";
        return out;
      case store::PutClaimed::late:
      case store::PutClaimed::deleting:
        out.why = "a delete had the object until the deadline";
        return out;
    }
    // On record before the bytes are renewed, as in the form without a hold.
    (void)_node.claims().put_again(contract::RetentionClass::control, id, _node.options().wall->unix_ms());
    out.held = _node.control().put(id, data);
    if (!out.held) out.why = "this node's control store could not take it";
    return out;
  });
}

// Deprecated: bounded now as one peer's metadata call was, for every peer at once.
bool Context::Control::ensure_local(const ObjectId& id) {
  return NodeAlive::answer(_node, false, [&] { return _node.store().ensure_control_local(id, _node.store().fetch_bound()).held; });
}

void Context::Control::ensure_local(const ObjectId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, LocalDone done) {
  check_deadline(deadline);
  if (!NodeAlive::run(_node, [&] { _node.store().ensure_control_local(id, deadline, executor, std::move(done)); }))
    refuse(executor, std::move(done), stopping_answer<store::ControlLocal>());
}

store::ControlLocal Context::Control::ensure_local(const ObjectId& id, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<store::ControlLocal>(
      _node, deadline, [&](boost::asio::any_io_executor executor, LocalDone done) { ensure_local(id, deadline, std::move(executor), std::move(done)); });
}

store::ControlOffer Context::Control::offer(const std::vector<ObjectId>& ids) {
  return NodeAlive::answer(_node, store::ControlOffer{}, [&] { return _node.store().offer_control(ids); });
}

void Context::Control::offer(const std::vector<ObjectId>& ids, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, OfferDone done) {
  check_deadline(deadline);
  if (!NodeAlive::run(_node, [&] { _node.store().offer_control(ids, deadline, executor, std::move(done)); }))
    refuse(executor, std::move(done), store::ControlOffer{});
}

store::ControlOffer Context::Control::offer(const std::vector<ObjectId>& ids, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<store::ControlOffer>(_node, deadline,
                                    [&](boost::asio::any_io_executor executor, OfferDone done) { offer(ids, deadline, std::move(executor), std::move(done)); });
}

void Context::Control::offer(heads::OperationHold& hold, const std::vector<ObjectId>& ids, std::chrono::milliseconds deadline,
                             boost::asio::any_io_executor executor, OfferDone done) {
  check_deadline(deadline);
  if (!NodeAlive::run(_node, [&] {
        const auto held = held_put(_node, hold, ids, deadline);
        if (!held.claim) {
          store::ControlOffer none;
          none.why = held.why;
          refuse(executor, std::move(done), std::move(none));
          return;
        }
        _node.store().offer_control(ids, held.left, executor, std::move(done), held.claim);
      }))
    refuse(executor, std::move(done), stopping_answer<store::ControlOffer>());
}

store::ControlOffer Context::Control::offer(heads::OperationHold& hold, const std::vector<ObjectId>& ids, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<store::ControlOffer>(
      _node, deadline, [&](boost::asio::any_io_executor executor, OfferDone done) { offer(hold, ids, deadline, std::move(executor), std::move(done)); });
}

void Context::Control::copies(const ObjectId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, CopiesDone done) {
  check_deadline(deadline);
  if (!NodeAlive::run(_node, [&] { _node.store().control_copies(id, deadline, executor, std::move(done)); })) {
    store::DistributedStore::CopyCount none;
    none.id = id;
    refuse(executor, std::move(done), std::move(none));
  }
}

store::DistributedStore::CopyCount Context::Control::copies(const ObjectId& id, std::chrono::milliseconds deadline) {
  check_deadline(deadline);
  return await<store::DistributedStore::CopyCount>(
      _node, deadline, [&](boost::asio::any_io_executor executor, CopiesDone done) { copies(id, deadline, std::move(executor), std::move(done)); });
}

// ---- Devices ----------------------------------------------------------------

std::optional<store::DataAdmission> Context::Devices::admit_data(dannan::sched::FrameType frame, uint64_t bytes, std::optional<std::chrono::milliseconds> wait,
                                                                 std::shared_ptr<std::atomic_bool> cancelled) {
  // Law 1 first: a control frame is refused by the throw whether or not the node is open.
  (void)store::DataWorkContext(frame, bytes);
  // Held here for the whole wait, so the flag outlives it whatever the caller does.
  return NodeAlive::answer(_node, std::optional<store::DataAdmission>{},
                           [&] { return store::admit_data(_node.credit(), _node.io(), frame, bytes, wait, cancelled.get()); });
}

void Context::Devices::note_io(std::chrono::nanoseconds elapsed, uint64_t bytes) noexcept {
  NodeAlive::run(_node, [&] { _node.data().service_monitor().note(elapsed, bytes); });
}

bool Context::Devices::pressured() const noexcept {
  return NodeAlive::answer(_node, false, [&] { return _node.data().service_monitor().pressured(); });
}

store::DiskServiceSample Context::Devices::sample() const noexcept {
  return NodeAlive::answer(_node, store::DiskServiceSample{}, [&] { return _node.data().service_monitor().sample(); });
}

}  // namespace dagda
