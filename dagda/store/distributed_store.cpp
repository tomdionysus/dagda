//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "dagda/store/distributed_store.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <cstring>
#include <future>
#include <limits>
#include <tuple>
#include <utility>

#include "dagda/store/messages.h"
#include "dagda/store/peer_call.h"
#include "dagda/store/placement.h"
#include "dagda/store/put_claim.h"
#include "dannan/contract/time_wait.h"
#include "dannan/net/outbound.h"
#include "dannan/placement/placement.h"

namespace dagda::store {
namespace {

using Clock = std::chrono::steady_clock;

// A write's or a read's deadline is on the node's clock, which nothing notifies
// when it moves other than with the steady clock: a wait looks again this often.
constexpr std::chrono::milliseconds look_at_the_clock{25};

// Dannan's call takes a deadline. A peer's put or fetch is bounded by its no-progress
// watch instead, as Macha's has no absolute limit: this is past any transfer.
using dannan::contract::Lock;
using dannan::contract::ReadLock;
using dannan::contract::WriteLock;
using dannan::identity::NodeId;
using dannan::membership::NodeRecord;
using dannan::net::CallOutcome;
using dannan::sched::FrameType;

// A scope refusal as the evidence carries it: the status and code every
// replica answers with, the source's reason, and the generation of the
// scope data it read.
std::string scope_refusal_text(const dannan::contract::ScopeDecision& decision) {
  return "403 scope_refused: " + decision.why + " (scope generation " + std::to_string(decision.generation) + ")";
}

// Why a call came to nothing: the peer's refusal, or why no reply came.
std::string outcome_text(const CallOutcome& outcome) {
  if (!outcome.reply) return outcome.failure.empty() ? "no reply" : outcome.failure;
  if (const auto refusal = dannan::net::refusal_of(*outcome.reply))
    return std::to_string(refusal->status) + " " + refusal->code + (refusal->message.empty() ? "" : ": " + refusal->message);
  return "reply type " + dannan::contract::number_text(static_cast<uint64_t>(outcome.reply->type));
}

// What repair's trace says an owner answered an offer.
const char* offer_answer_name(message::OfferAnswer answer) {
  switch (answer) {
    case message::OfferAnswer::wanted:
      return "wanted";
    case message::OfferAnswer::held:
      return "held";
    case message::OfferAnswer::fetching:
      return "fetching";
    case message::OfferAnswer::no_room:
      return "no-room";
  }
  return "unknown";
}

// A refusal that stands: the node answered and asking again will not change
// it now. Anything else (no reply, a busy peer, a full one) is a call that came
// to nothing this time, and its copy stays owed to that node: a node out of
// room (507) may have room later (G8 (1), the coordinator's ruling, 2026-12-29:
// no copy short of R is owed by nobody).
bool refused(const CallOutcome& outcome) {
  if (!outcome.reply) return false;
  const auto refusal = dannan::net::refusal_of(*outcome.reply);
  return refusal && !dannan::net::try_later(*refusal) && refusal->status != 507;
}

bool refused_with(const CallOutcome& outcome, uint16_t status) {
  if (!outcome.reply) return false;
  const auto refusal = dannan::net::refusal_of(*outcome.reply);
  return refusal && refusal->status == status;
}

bool refused_as(const CallOutcome& outcome, std::string_view code) {
  if (!outcome.reply) return false;
  const auto refusal = dannan::net::refusal_of(*outcome.reply);
  return refusal && refusal->code == code;
}

// Why a ticket's copy can no longer be made under the claim it was put with.
constexpr const char* released_why = "409 put_closed: the put's number was released here before the member had its copy";
constexpr const char* closed_there_why = "409 put_closed: the put's number is closed on the member";

// Who said, in every round asked, that it holds no copy of an object. Two rounds prove it: one
// is fooled by a copy that moves from a node not yet asked to one that has answered.
class AbsenceRounds {
 public:
  // A round that found nothing; true when a second could prove what it said.
  bool take(const std::vector<NodeId>& absent, bool claimed) {
    if (_rounds++ == 0) {
      _absent = absent;
    } else {
      std::vector<NodeId> both;
      std::set_intersection(_absent.begin(), _absent.end(), absent.begin(), absent.end(), std::back_inserter(both));
      _absent = std::move(both);
    }
    _claimed = _claimed || claimed;
    return _rounds < 2 && !_absent.empty();
  }
  template <typename Answer>
  void tell(Answer& answer) const {
    answer.absent = _absent;
    answer.claimed = _claimed;
    answer.settled = _rounds >= 2;
  }

 private:
  size_t _rounds = 0;
  std::vector<NodeId> _absent;
  bool _claimed = false;
};

// What a holder that says nothing of a copy's classes says: it is of its stored kind's alone.
ledger::PutClasses of_stored_kind() { return ledger::PutClasses::copied({.unknown = false, .stored_kind = true, .names = {}}); }

// The object in a get_object reply: checked against the id and its own
// hash, then slid over its prefix to keep the allocation and the frame's
// retained memory. The reply's buffer is the caller's to give back to the
// node's pool: the object gives it back when its last reader lets go, and a
// reply refused here is given back at once.
ObjectData take_object_reply(dannan::net::Message message, const ObjectId& expected, const std::shared_ptr<dannan::sched::BufferPool>& pool) {
  auto object = std::make_shared<ObjectBuffer>();
  object->pool = pool;
  object->bytes = std::move(message.payload);
  object->memory = std::move(message.memory);
  if (message.type != message::object_reply) throw std::runtime_error("remote object reply has the wrong message type");
  dannan::net::Reader reader(object->bytes);
  const ObjectId returned{reader.fixed<32>()};
  const auto size = reader.u32();
  if (size > message::max_object_bytes || reader.remaining() < size) throw dannan::net::DecodeError("invalid remote object reply size");
  constexpr size_t prefix = 32 + 4;
  // Copied out before the bytes are slid over it.
  object->classes = message::decode_object_view(object->bytes).classes.value_or(of_stored_kind());
  const auto data = std::span<const uint8_t>(object->bytes).subspan(prefix, size);
  if (returned != expected || object_id(data) != expected) throw std::runtime_error("remote integrity failure");
  if (size) std::memmove(object->bytes.data(), object->bytes.data() + prefix, size);
  object->bytes.resize(size);
  return object;
}

ObjectData buffer_of(Bytes bytes, dannan::sched::RetainedMemoryLedger::Lease lease = {}) {
  auto object = std::make_shared<ObjectBuffer>();
  object->bytes = std::move(bytes);
  object->lease = std::move(lease);
  return object;
}

// The local copy, read and opened in a buffer of the node's transfer pool, to
// which it goes back when its last holder lets go; nothing if not held.
std::shared_ptr<ObjectBuffer> read_local(const StoragePool& data, const std::shared_ptr<dannan::sched::BufferPool>& pool, const ObjectId& id) {
  auto object = std::make_shared<ObjectBuffer>();
  object->pool = pool;
  const auto size = data.get_into(id, [&](uint64_t n) {
    if (object->bytes.capacity() < n) {
      pool->give(std::move(object->bytes));
      object->bytes = pool->take(n);
    }
    object->bytes.resize(n);
    return std::span<uint8_t>(object->bytes);
  });
  if (!size) return nullptr;
  return object;
}

// Calls `requests` concurrently, at most `window` at once, each within
// `deadline` and under `watch`; the outcomes in order. Waits on the peers.
// With `remaining`, each call is placed within what it says is left of the
// caller's deadline, and none is placed once nothing is. `meanwhile` is this node's own
// part: run once every call is placed, before the last answers are waited for.
struct Request {
  NodeRecord peer;
  dannan::net::MessageType type{};
  Bytes payload;
  FrameType frame = FrameType::control;
};

constexpr const char* store_stopping = "the store is stopping; the call to the peer was cancelled";

std::vector<CallOutcome> call_all(dannan::Routes& routes, const boost::asio::any_io_executor& executor, std::vector<Request> requests, size_t window,
                                  std::chrono::milliseconds deadline, dannan::net::CallWatch watch = {}, contract::InFlightCalls* calls = nullptr,
                                  const std::function<std::chrono::milliseconds()>& remaining = {}, const std::function<void()>& meanwhile = {}) {
  std::vector<CallOutcome> out(requests.size());
  std::vector<std::shared_ptr<contract::CallWait>> in_flight;
  std::vector<std::shared_ptr<dannan::net::CallHandle>> handles;
  std::vector<std::chrono::milliseconds> bounds;
  size_t first = 0;
  const auto drain = [&](size_t until) {
    for (; first < until; ++first) out[first] = await_outcome(in_flight[first], handles[first], bounds[first], calls);
  };
  for (size_t i = 0; i < requests.size(); ++i) {
    if (i >= first + std::max<size_t>(1, window)) drain(i + 1 - std::max<size_t>(1, window));
    auto wait = std::make_shared<contract::CallWait>();
    in_flight.push_back(wait);
    const auto bound = remaining ? std::min(deadline, remaining()) : deadline;
    bounds.push_back(std::max(bound, std::chrono::milliseconds(0)));
    if (calls && calls->stopped()) {
      wait->give(CallOutcome{std::nullopt, store_stopping, {}});
      handles.push_back(nullptr);
      continue;
    }
    if (bound.count() <= 0) {
      wait->give(CallOutcome{std::nullopt, "the caller's deadline passed before the call was placed", {}});
      handles.push_back(nullptr);
      continue;
    }
    handles.push_back(routes.call(
        requests[i].peer, requests[i].type, std::move(requests[i].payload), requests[i].frame, bound, executor,
        [wait](CallOutcome outcome) { wait->give(std::move(outcome)); }, watch));
    if (calls) calls->add(handles.back(), wait);
  }
  if (meanwhile) meanwhile();
  drain(requests.size());
  return out;
}

// Sorts what each node asked said into the evidence.
void note_spread(SpreadEvidence& evidence, const std::vector<NodeRecord>& asked, const std::vector<CallOutcome>& outcomes) {
  for (size_t i = 0; i < asked.size(); ++i) {
    if (!outcomes[i].reply)
      evidence.given_up.push_back(asked[i].id);
    else if (outcomes[i].reply->type == dannan::net::message::ok)
      evidence.done.push_back(asked[i].id);
    else
      evidence.refused.emplace(asked[i].id, outcome_text(outcomes[i]));
  }
  std::sort(evidence.done.begin(), evidence.done.end());
  std::sort(evidence.given_up.begin(), evidence.given_up.end());
}

}  // namespace

const char* durability_name(Durability level) noexcept {
  switch (level) {
    case Durability::ephemeral:
      return "ephemeral";
    case Durability::persisted:
      return "persisted";
    case Durability::replicated:
      return "replicated";
    case Durability::durable:
      return "durable";
  }
  return "unknown";
}

const char* replica_state_name(ReplicaState state) noexcept {
  switch (state) {
    case ReplicaState::acknowledged:
      return "acknowledged";
    case ReplicaState::pending:
      return "pending";
    case ReplicaState::refused:
      return "refused";
  }
  return "unknown";
}

size_t WriteEvidence::acknowledged() const noexcept {
  return static_cast<size_t>(std::count_if(replicas.begin(), replicas.end(), [](const ReplicaEvidence& r) { return r.state == ReplicaState::acknowledged; }));
}

size_t WriteEvidence::holders() const noexcept {
  return static_cast<size_t>(std::count_if(replicas.begin(), replicas.end(), [](const ReplicaEvidence& r) {
    return r.state == ReplicaState::acknowledged || (r.state == ReplicaState::pending && r.durability);
  }));
}

const ReplicaEvidence* WriteEvidence::on(const NodeId& node) const noexcept {
  for (const auto& replica : replicas)
    if (replica.node == node) return &replica;
  return nullptr;
}

// What completions, timers and roster changes reach: the store while it
// lives, and the tickets.
struct DistributedStore::Shared {
  dannan::contract::SharedMutex alive;
  DistributedStore* store DANNAN_GUARDED_BY(alive) = nullptr;
  dannan::contract::Mutex mutex;
  uint64_t next_serial DANNAN_GUARDED_BY(mutex) = 1;
  std::map<uint64_t, std::shared_ptr<TicketRecord>> tickets DANNAN_GUARDED_BY(mutex);
  // The size at which the next walk for settled tickets runs (new_ticket).
  size_t ticket_walk_at DANNAN_GUARDED_BY(mutex) = 0;
};

namespace {

// What a pending replica still waits on: nothing the write is doing (owed to
// prompt replication or repair), one of its calls, a barrier, a dead node's
// return, or the ephemeral queue. Only the last four keep a ticket open.
enum class Awaiting : uint8_t { none, call, barrier, dead, queued };

struct ReplicaRecord {
  ReplicaEvidence evidence;
  // A member the level waits for (durable: the live members).
  bool waited = false;
  Awaiting awaiting = Awaiting::none;
  // A barrier or a catch-up of it is under way.
  bool running = false;
};

// A local copy left undone on purpose, already logged.
struct Skipped {};

// A synchronous wait's answers, one slot a ticket, each filled once by whichever
// thread settles it. A leaf lock: nothing is told under a ticket's lock.
struct SyncWait {
  dannan::contract::Mutex mutex;
  std::condition_variable_any filled;
  std::vector<std::optional<WriteEvidence>> slots DANNAN_GUARDED_BY(mutex);
  size_t left DANNAN_GUARDED_BY(mutex) = 0;
};

struct Waiter {
  boost::asio::any_io_executor executor;
  DistributedStore::WriteDone done;
  // Told when no member is pending at all, not when the ticket settles.
  bool complete = false;
  // The deadline, on the node's time.
  std::shared_ptr<dannan::contract::TimeWait> timer;
  std::atomic<bool> fired{false};
  // A synchronous wait's, in place of the executor and the timer: its slot.
  std::shared_ptr<SyncWait> sync;
  size_t slot = 0;
};

// Tells the waiter once: an asynchronous one's evidence posted, never inline; a
// synchronous one's put in its slot for the caller's thread, which is waiting.
void tell(const std::shared_ptr<Waiter>& waiter, const WriteEvidence& evidence) {
  if (waiter->fired.exchange(true)) return;
  if (waiter->sync) {
    {
      Lock lock(waiter->sync->mutex);
      waiter->sync->slots[waiter->slot] = evidence;
      --waiter->sync->left;
    }
    waiter->sync->filled.notify_all();
    return;
  }
  if (waiter->timer) waiter->timer->cancel();
  boost::asio::post(waiter->executor, [done = waiter->done, evidence] { done(evidence); });
}

}  // namespace

struct DistributedStore::TicketRecord {
  TicketRecord(uint64_t serial_, const ObjectId& id_, Durability level_, bool deferred_) : serial(serial_), id(id_), ack_level(level_), deferred(deferred_) {}

  const uint64_t serial;
  const ObjectId id;
  const Durability ack_level;
  const bool deferred;
  mutable dannan::contract::Mutex mutex;
  size_t sought DANNAN_GUARDED_BY(mutex) = 0;
  // The acknowledgements landed_durable asks for: sought, or for a deferred write that
  // ended short, what landed.
  size_t landed DANNAN_GUARDED_BY(mutex) = 0;
  bool cancelled DANNAN_GUARDED_BY(mutex) = false;
  // The frame the write was made at: its barriers travel at it, as Macha's did at the
  // work's frame.
  FrameType frame DANNAN_GUARDED_BY(mutex) = FrameType::loader;
  // The claim the write was made under: a copy counts for this ticket only where it stands.
  std::optional<contract::PutClaim> claim DANNAN_GUARDED_BY(mutex);
  // A caller has asked after it (a wait armed or a status read): a settled deferred
  // ticket may be forgotten only then, as Macha's batch kept each extent until its
  // publisher consumed it.
  mutable bool asked DANNAN_GUARDED_BY(mutex) = false;
  std::vector<ReplicaRecord> replicas DANNAN_GUARDED_BY(mutex);
  std::vector<std::shared_ptr<Waiter>> waiters DANNAN_GUARDED_BY(mutex);

  WriteEvidence evidence_locked() const DANNAN_REQUIRES(mutex) {
    WriteEvidence out;
    out.id = id;
    out.ack_level = ack_level;
    out.deferred = deferred;
    out.sought = sought;
    out.cancelled = cancelled;
    out.ticket = Ticket{serial};
    bool awaited = false;
    bool all_waited = true;
    for (const auto& replica : replicas) {
      out.replicas.push_back(replica.evidence);
      if (replica.evidence.state == ReplicaState::pending && replica.awaiting != Awaiting::none) awaited = true;
      if (replica.waited && replica.evidence.state != ReplicaState::acknowledged) all_waited = false;
    }
    const auto acknowledged = out.acknowledged();
    out.settled = !awaited;
    out.complete = std::none_of(out.replicas.begin(), out.replicas.end(), [](const ReplicaEvidence& r) { return r.state == ReplicaState::pending; });
    out.lost = !acknowledged && !awaited && !out.holders();
    switch (ack_level) {
      case Durability::ephemeral:
        out.met = !out.lost;
        out.landed_durable = out.met;
        break;
      case Durability::durable:
        out.met = acknowledged > 0 && all_waited;
        out.landed_durable = out.met;
        break;
      default:
        out.met = acknowledged > 0 && acknowledged >= sought;
        out.landed_durable = acknowledged > 0 && acknowledged >= std::min(sought, landed);
        break;
    }
    return out;
  }

  ReplicaRecord& replica_locked(const NodeId& node) DANNAN_REQUIRES(mutex) {
    for (auto& replica : replicas)
      if (replica.evidence.node == node) return replica;
    ReplicaRecord extra;
    extra.evidence.node = node;
    replicas.push_back(std::move(extra));
    return replicas.back();
  }

  // The waiters to tell now: those waiting for the ticket to settle once
  // nothing is awaited, those waiting for it to complete once nothing is
  // pending.
  std::vector<std::shared_ptr<Waiter>> due_waiters_locked() DANNAN_REQUIRES(mutex) {
    const auto evidence = evidence_locked();
    std::vector<std::shared_ptr<Waiter>> due;
    std::erase_if(waiters, [&](const std::shared_ptr<Waiter>& waiter) {
      if (!(waiter->complete ? evidence.complete : evidence.settled)) return false;
      due.push_back(waiter);
      return true;
    });
    return due;
  }
};

namespace {

// Changes one replica of a ticket and tells its waiters if that settled it.
template <class Record, class Change>
void update(const std::shared_ptr<Record>& ticket, const NodeId& node, Change change) {
  std::vector<std::shared_ptr<Waiter>> told;
  WriteEvidence evidence;
  {
    Lock lock(ticket->mutex);
    change(ticket->replica_locked(node));
    told = ticket->due_waiters_locked();
    if (!told.empty()) evidence = ticket->evidence_locked();
  }
  for (const auto& waiter : told) tell(waiter, evidence);
}

void acknowledge(ReplicaRecord& replica, std::optional<DurabilityTicket> durability = std::nullopt) {
  replica.evidence.state = ReplicaState::acknowledged;
  replica.evidence.why.clear();
  if (durability) replica.evidence.durability = durability;
  replica.awaiting = Awaiting::none;
  replica.running = false;
}

}  // namespace

// One write's calls, shared with their completions: until the write returns
// they are counted here; after, each lands in the write's ticket.
struct DistributedStore::WriteRun {
  struct Call {
    NodeRecord node;
    std::shared_ptr<dannan::net::CallHandle> handle;
    bool done = false;
    bool ok = false;
    bool refused = false;
    // Counted toward replacement once, when it failed or stalled.
    bool counted = false;
    bool spilled = false;
    std::string why;
    std::optional<DurabilityTicket> durability;
    // When it was placed, and how long it took to answer (Macha's local and
    // remote times on the write's quorum line), on the node's clock: the network
    // estimate learns from them and is spent on the same clock.
    dannan::contract::TimePoint started{};
    std::chrono::milliseconds took{0};
  };

  dannan::contract::Mutex mutex;
  std::condition_variable_any changed;
  std::deque<Call> calls DANNAN_GUARDED_BY(mutex);
  std::shared_ptr<TicketRecord> ticket DANNAN_GUARDED_BY(mutex);
  bool deferred = false;
  // The node's clock, which outlives every run (the store waits its calls out).
  const dannan::contract::TimeSource* time = nullptr;

  // A peer's answer, from the executor. Waits on nothing.
  void complete(size_t index, CallOutcome outcome) {
    bool ok = false;
    bool definitive = false;
    std::string why;
    std::optional<DurabilityTicket> durability;
    if (outcome.reply && outcome.reply->type == dannan::net::message::ok) {
      try {
        if (deferred) durability = message::decode_ticket(outcome.reply->payload);
        ok = true;
      } catch (const std::exception& error) {
        why = std::string("invalid durability ticket: ") + error.what();
      }
    } else {
      definitive = refused(outcome);
      why = outcome_text(outcome);
    }
    std::shared_ptr<TicketRecord> landed;
    NodeId node;
    {
      Lock lock(mutex);
      auto& call = calls[index];
      call.done = true;
      call.ok = ok;
      call.refused = definitive;
      call.why = why;
      call.durability = durability;
      call.took = std::chrono::duration_cast<std::chrono::milliseconds>(time->now() - call.started);
      landed = ticket;
      node = call.node.id;
    }
    changed.notify_all();
    if (!landed) return;
    update(landed, node, [&](ReplicaRecord& replica) {
      if (replica.evidence.state == ReplicaState::acknowledged) return;
      if (ok && durability) {
        replica.evidence.state = ReplicaState::pending;
        replica.evidence.why = "awaiting barrier";
        replica.evidence.durability = durability;
        replica.awaiting = Awaiting::barrier;
      } else if (ok) {
        acknowledge(replica);
      } else if (definitive) {
        replica.evidence.state = ReplicaState::refused;
        replica.evidence.why = why;
        replica.awaiting = Awaiting::none;
      } else {
        replica.evidence.state = ReplicaState::pending;
        replica.evidence.why = "owed to repair: " + why;
        replica.awaiting = Awaiting::none;
      }
    });
  }
};

// One object's fetch, shared by every reader of it until it ends.
struct DistributedStore::SharedFetch {
  explicit SharedFetch(const ObjectId& id_) : id(id_) {}

  const ObjectId id;
  dannan::contract::Mutex mutex;
  std::condition_variable_any changed;
  size_t waiters DANNAN_GUARDED_BY(mutex) = 0;
  bool done DANNAN_GUARDED_BY(mutex) = false;
  ObjectData result DANNAN_GUARDED_BY(mutex);
  FetchAnswer answer DANNAN_GUARDED_BY(mutex) = FetchAnswer::try_later;
  std::optional<NodeId> served_by DANNAN_GUARDED_BY(mutex);
  FrameType frame DANNAN_GUARDED_BY(mutex) = FrameType::speculative;
  bool foreground DANNAN_GUARDED_BY(mutex) = false;
  bool persist DANNAN_GUARDED_BY(mutex) = false;
  size_t stripe DANNAN_GUARDED_BY(mutex) = 0;
  // The preferred owners first, then the other ranked nodes, then the active
  // peers placement does not name.
  bool fallback_phase DANNAN_GUARDED_BY(mutex) = false;
  bool peers_phase DANNAN_GUARDED_BY(mutex) = false;
  std::set<NodeId> preferred DANNAN_GUARDED_BY(mutex);
  std::vector<NodeRecord> candidates DANNAN_GUARDED_BY(mutex);
  size_t attempt DANNAN_GUARDED_BY(mutex) = 0;
  size_t asked DANNAN_GUARDED_BY(mutex) = 0;
  bool all_absent DANNAN_GUARDED_BY(mutex) = true;
  // The holders asked that have not answered: one, until a reader's time runs short with
  // no byte from it, when the next is asked beside it.
  struct Asked {
    ReplicaWorkClass work = ReplicaWorkClass::speculative;
    std::shared_ptr<dannan::net::CallHandle> handle;
  };
  std::map<NodeId, Asked> active DANNAN_GUARDED_BY(mutex);
  // Those whose call ended with no answer, and at the end those still unanswered.
  std::set<NodeId> silent DANNAN_GUARDED_BY(mutex);
  // Those that answered that they hold no copy, and whether one of them holds a claim on it.
  std::set<NodeId> absent DANNAN_GUARDED_BY(mutex);
  bool claimed DANNAN_GUARDED_BY(mutex) = false;
  // Told once the fetch is done, outside its lock: a reader that does not wait on it
  // (repair's pull).
  std::vector<FetchDone> on_done DANNAN_GUARDED_BY(mutex);
  // What it brings teaches the link's estimate: not for repair's, which its window does.
  bool sample_link DANNAN_GUARDED_BY(mutex) = true;
};

// A push's plan: what is known of an object's owners, and the copies sent to those that
// wanted it. It outlives the step that made it while a copy is in flight. The owner's:
// a completion only carries it back in what landed.
struct DistributedStore::RepairPlan {
  ObjectId id;
  size_t target = 0;
  std::set<NodeId> keepers;
  // The inventory names it. A copy here of what it does not name is never surplus: nothing says
  // the owners' copies are wanted either.
  bool named = false;
  // A peer could not say whether it holds a copy.
  bool undecided = false;
  // An owner declined the offer: its own repair is fetching the object, or
  // another holder's copy is on its way. Offered again on the retry's backoff.
  bool deferred = false;
  bool unreadable = false;
  // Owners that said every claim the copy came with is over there: asked, not keepers.
  size_t let_go = 0;
  // A copy did not arrive: the object is sent again.
  bool failed = false;
  // A retry, which counts for nothing examined.
  bool retrying = false;
  // Copies sent and not yet landed.
  size_t outstanding = 0;
};

// A transfer that landed, kept for the owner's next step or drain to apply.
struct DistributedStore::RepairLanded {
  // The order the transfers started: what landed is applied, and traced, in the
  // order it was decided.
  uint64_t seq = 0;
  ObjectId id;
  bool pull = false;
  // The copy is on the peer, or stored here.
  bool ok = false;
  // The peer did not take the copy, since the claims it came with are over there.
  bool over = false;
  uint64_t bytes = 0;
  // A push's peer and plan.
  NodeId peer{};
  std::shared_ptr<RepairPlan> plan;
  // A pull's answer, and whether a fetch of many left it for another.
  FetchAnswer answer = FetchAnswer::try_later;
  bool again = false;
};

// What a landing in repair's window leaves to do: raise the storage event (the window
// has just drained to half or less, once a drain). The link's sample is taught inside
// the landing itself (RepairState::teach), so a drain never sees the window empty before
// the estimate has what the window moved.
struct DistributedStore::RepairLanding {
  bool drained = false;
};

// Repair's place and counters. The cursors and lists belong to the one
// caller of repair_step; the counters and the sample are read by anyone.
struct DistributedStore::RepairState {
  using TimePoint = dannan::contract::TimePoint;
  struct Retry {
    TimePoint due{};
    std::chrono::milliseconds delay{};
  };
  // What repair considers, the object with fewest copies first and within a count
  // by id: `copies` is this node's and every answering peer's known to hold it (none
  // known sorts first), `pull` whether this node lacks it. Rebuilt when a list changes.
  struct Item {
    ObjectId id;
    uint32_t copies = 0;
    bool pull = false;
  };
  std::vector<Item> queue;
  // The pulls in the queue, and those among the first `counted_at` of it, so what is left is
  // told each step without walking the queue again.
  size_t queue_pulls = 0;
  size_t counted_at = 0;
  size_t counted_pulls = 0;
  // Where the pass is: the first item not yet settled.
  size_t queue_at = 0;
  bool walk_complete = false;
  // What this pass had passed when a list changed under it, sorted: left out of the
  // queue rebuilt from the new lists, until the pass ends and `requeue` has the next
  // built from everything listed.
  std::vector<ObjectId> passed;
  bool requeue = false;
  // The lists the positions are in, by identity: held, so a list freed and
  // another made at its address is never taken for it.
  std::shared_ptr<const ledger::PeerLacks> push_source;
  uint64_t push_generation = 0;
  bool push_everything = false;
  std::shared_ptr<const std::vector<ObjectId>> pull_source;
  std::shared_ptr<const ledger::PeerHolds> holds_source;
  bool listed = false;
  // A list changed under a pass: what it passed may have changed, so the
  // pass is followed by another rather than reported settled.
  bool spans_change = false;
  // Copies pushed, or an offer answered held, since the lacks were surveyed:
  // known held since.
  std::set<std::pair<NodeId, ObjectId>> pushed;
  // Copies a peer let go since then, every claim they came with being over there: not sent
  // again over these lists. A claim made since reaches the peer by itself, with the copy if it lacks it.
  std::set<std::pair<NodeId, ObjectId>> let_go;
  // Objects a peer could not settle now, each asked again after its own
  // delay, doubling from a second to ten minutes; every one is due at once
  // when the reachable set changes (discipline 2). Past retries_max an
  // object is met again on the next pass instead.
  std::map<ObjectId, Retry> pull_retries;
  std::map<ObjectId, Retry> push_retries;
  uint64_t retry_epoch = 0;
  // The last pass ended whole over these lists: it is not made again, step after step, until a
  // list, the members or the disks change, what it passed as unavailable can be had, or its rest
  // is over. The rest is for what nothing tells of (a claim released, which let a copy here
  // stand); what a member says of itself changes with every write there, and only shortens it.
  bool settled = false;
  TimePoint rest_until{};
  uint64_t place_epoch = 0;    // The members' changes and the disks online, as last seen.
  bool place_moved = false;    // They moved under the pass: another follows.
  bool adverts_moved = false;  // A member said something new of itself under the pass.
  // An object the retries had no room for: the next pass alone meets it, after a delay that
  // doubles at each such pass in a row.
  bool overflowed = false;
  std::chrono::milliseconds overflow_rest{0};
  std::vector<ObjectId> unavailable;  // What the pass passed as unavailable.

  std::atomic<uint64_t> pull_unsourceable{0};
  std::atomic<uint64_t> local_unreadable{0};
  std::atomic<uint64_t> push_examined{0};
  std::atomic<uint64_t> pull_examined{0};
  std::atomic<uint64_t> pulls_listed{0};
  std::atomic<uint64_t> pulls_due{0};
  std::atomic<uint64_t> bytes{0};
  std::atomic<uint64_t> passes{0};
  std::atomic<uint64_t> pushed_copies{0};
  std::atomic<uint64_t> pulled_copies{0};
  std::atomic<uint64_t> local_drops{0};
  std::atomic<bool> push_phase_complete{false};
  mutable dannan::contract::Mutex sample_mutex;
  std::deque<ObjectId> unsourceable_sample DANNAN_GUARDED_BY(sample_mutex);
  std::optional<dannan::contract::TimePoint> unsourceable_logged DANNAN_GUARDED_BY(sample_mutex);
  std::optional<dannan::contract::TimePoint> unreadable_logged DANNAN_GUARDED_BY(sample_mutex);
  std::atomic<uint64_t> offer_bytes{0};

  // ---- The window (the repair redesign, stage 4): the bytes started and not landed,
  // against the limit the last step set, and what landed for the owner to apply.
  // Completions take window_mutex with no other lock held.
  mutable dannan::contract::Mutex window_mutex;
  std::condition_variable_any window_changed;
  uint64_t in_flight DANNAN_GUARDED_BY(window_mutex) = 0;
  uint64_t window DANNAN_GUARDED_BY(window_mutex) = 1;
  // Filled past half since it last drained: the storage event is owed when it next
  // drains to half or less.
  bool drain_owed DANNAN_GUARDED_BY(window_mutex) = false;
  std::vector<RepairLanded> landed DANNAN_GUARDED_BY(window_mutex);
  // The link as repair's window sees it: the bytes landed since the window last left
  // empty, over the time since. Transfers in a window share the link, so one transfer's
  // bytes over its own time is only its share: the estimate is taught from these instead,
  // when the window drains and at each window's worth moved. The span runs from the window
  // leaving empty to its draining and is never cut short by a sample: a transfer still in
  // flight at a sample travelled before it, so a sample of only what landed after it would
  // be an extent over microseconds (live-a, 2026-11-21: 20 GiB/s taught on a 10 MiB/s link).
  dannan::contract::TimePoint span_start DANNAN_GUARDED_BY(window_mutex){};
  uint64_t span_bytes DANNAN_GUARDED_BY(window_mutex) = 0;
  // span_bytes at the last sample: the next is a window's worth on.
  uint64_t sampled_bytes DANNAN_GUARDED_BY(window_mutex) = 0;
  // Teaches the link's estimate a sample: called under window_mutex, in the same step that
  // lowers in_flight, so whoever sees the window drained sees the sample taught. It must
  // take no lock (the store's note_network touches one atomic). Set once, before repair.
  std::function<void(uint64_t, std::chrono::steady_clock::duration)> teach;
  // The node's clock, which times the span (set with teach, before repair).
  const dannan::contract::TimeSource* time = nullptr;
  // The owner's: transfers started, objects with one in flight (not started again
  // until it lands), and copies that did not arrive (sent again first; the pass is not
  // complete while there is one).
  uint64_t started = 0;
  std::set<ObjectId> moving;
  std::vector<ObjectId> redo;
  // Pulls a fetch of many left for another: fetched again first.
  std::vector<ObjectId> pull_again;
  // The offer book's marks of the pulls in flight, each ended as its pull is applied.
  // Held here, never by a fetch's completion, which may outlive the store.
  std::map<ObjectId, OfferBook::Fetch> fetching;

  void enter(uint64_t amount) {
    Lock lock(window_mutex);
    if (!in_flight) {
      span_start = time->now();
      span_bytes = 0;
      sampled_bytes = 0;
    }
    in_flight += amount;
    if (in_flight * 2 > window) drain_owed = true;
  }
  // `amount` leaves the window, `moved` bytes of it having crossed the link, and
  // `arrived` waits for the owner. A sample is taken when the window drains, and at each
  // window's worth moved while it never does.
  RepairLanding land(uint64_t amount, uint64_t moved, uint64_t extent, std::optional<RepairLanded> arrived) {
    std::vector<RepairLanded> all;
    if (arrived) all.push_back(std::move(*arrived));
    return land_all(amount, moved, extent, std::move(all));
  }
  RepairLanding land_all(uint64_t amount, uint64_t moved, uint64_t extent, std::vector<RepairLanded> arrived) {
    RepairLanding out;
    {
      Lock lock(window_mutex);
      in_flight -= std::min(in_flight, amount);
      for (auto& item : arrived) landed.push_back(std::move(item));
      if (drain_owed && in_flight * 2 <= window) {
        drain_owed = false;
        out.drained = true;
      }
      span_bytes += moved;
      if (span_bytes > sampled_bytes && (span_bytes - sampled_bytes >= std::max(window, extent) || !in_flight)) {
        // Everything landed since the window left empty, over the time since: never only
        // what landed after the last sample.
        if (teach) teach(span_bytes, time->now() - span_start);
        sampled_bytes = span_bytes;
      }
    }
    window_changed.notify_all();
    return out;
  }
  uint64_t flying() const {
    Lock lock(window_mutex);
    return in_flight;
  }
  bool quiet() const {
    Lock lock(window_mutex);
    return !in_flight && landed.empty();
  }

  static constexpr std::chrono::milliseconds retry_first{1000};
  static constexpr std::chrono::milliseconds retry_cap{600000};
  static constexpr std::chrono::milliseconds advert_rest{60000};
  static constexpr size_t retries_max = 4096;
  static constexpr size_t sample_size = 32;
  // Objects needing nothing passed in one step.
  static constexpr size_t skip_budget = 65536;

  // Schedules `id` again: first after retry_first, then each time after
  // twice the delay before, up to retry_cap.
  void retry_later(std::map<ObjectId, Retry>& retries, const ObjectId& id, TimePoint now) {
    if (const auto found = retries.find(id); found != retries.end()) {
      found->second.delay = std::min(found->second.delay * 2, retry_cap);
      found->second.due = now + found->second.delay;
    } else if (retries.size() < retries_max) {
      retries.emplace(id, Retry{now + retry_first, retry_first});
    } else {
      overflowed = true;
    }
  }
  // Until the first retry is due or the rest is over, rounded up so that waiting it out reaches it.
  // Nothing is pulled while nothing here could store it, and a disk coming back is an
  // event of its own: without one the pulls' are not counted.
  std::optional<std::chrono::milliseconds> retry_in(TimePoint now, bool can_store) const {
    std::optional<TimePoint> first;
    for (const auto* retries : {&push_retries, &pull_retries}) {
      if (retries == &pull_retries && !can_store) continue;
      for (const auto& [id, retry] : *retries) first = first ? std::min(*first, retry.due) : retry.due;
    }
    // A pass that settled is made again once its rest is over.
    if (settled && !queue.empty()) first = first ? std::min(*first, rest_until) : rest_until;
    if (!first) return std::nullopt;
    return std::chrono::ceil<std::chrono::milliseconds>(std::max(*first - now, TimePoint::duration::zero()));
  }
  // Schedules `id` again after retry_first, the delay not doubled: a pull a promise
  // holds back fetches as soon as the promise lapses.
  void retry_soon(std::map<ObjectId, Retry>& retries, const ObjectId& id, TimePoint now) {
    if (const auto found = retries.find(id); found != retries.end())
      found->second = {now + retry_first, retry_first};
    else if (retries.size() < retries_max)
      retries.emplace(id, Retry{now + retry_first, retry_first});
    else
      overflowed = true;
  }
  // The pass ended whole: it rests, over the lists it was made from.
  void settle(TimePoint now) {
    settled = true;
    walk_complete = true;
    overflow_rest = overflowed ? std::clamp(overflow_rest * 2, retry_first, retry_cap) : std::chrono::milliseconds(0);
    auto rest = overflowed ? overflow_rest : retry_cap;
    if (adverts_moved) rest = std::min(rest, advert_rest);
    rest_until = now + rest;
  }
  // The pulls listed, and those there is something to do for now.
  void publish_pulls(TimePoint now) {
    const uint64_t listed_now = pull_source ? pull_source->size() : 0;
    uint64_t due = 0;
    if (!settled) {
      if (counted_at > queue_at) counted_at = counted_pulls = 0;
      for (; counted_at < queue_at; ++counted_at) counted_pulls += queue[counted_at].pull ? 1 : 0;
      due = queue_pulls - counted_pulls;
    }
    for (const auto& [id, retry] : pull_retries) due += retry.due <= now ? 1 : 0;
    pulls_listed.store(listed_now, std::memory_order_relaxed);
    // One on a retry may be ahead in the queue too.
    pulls_due.store(std::min(due, listed_now), std::memory_order_relaxed);
  }
  // The next pass begins at the head of the queue.
  void unsettle() {
    settled = false;
    walk_complete = false;
    queue_at = 0;
    unavailable.clear();
  }
};

// ---- The owed pass's lanes ---------------------------------------------------

// What one pass read as owed, and which members have said yes to each of it. The debts and the peers are
// fixed once it is built; the votes are guarded. A vote is counted against the membership as it is when
// it is given (settle_data, settle_control), so the last member to answer pays, whichever that is.
struct DistributedStore::OwedPass {
  // CONTROL debts settled together: one offer, or one commit's claim.
  struct Slice {
    std::vector<ledger::ControlDebt> debts;
    std::vector<ObjectId> ids;
    std::optional<contract::PutClaim> put;
    // A claim's; none for an offer.
    std::optional<message::WritePrincipal> writer;
  };
  static constexpr size_t slice_ids = 128;

  NodeId self;
  // Taken before the debts were read: one recorded since is not paid by these answers.
  uint64_t since = 0;
  bool all_heard = false;
  // The members asked, this node among them for what it owes itself.
  std::map<NodeId, NodeRecord> peers;
  std::vector<ledger::DataDebt> data;
  // The size of each debt's set when read: fewer answers cannot pay it.
  std::vector<size_t> set_size;
  std::map<NodeId, std::vector<size_t>> data_of;
  std::vector<Slice> control;
  // The members whose claims are to be walked, and those whose claims by object need not be kept.
  std::set<NodeId> behind;
  std::set<NodeId> apart;

  bool asks(const NodeId& peer) const {
    if (data_of.contains(peer) || behind.contains(peer)) return true;
    return std::any_of(control.begin(), control.end(), [&](const Slice& slice) { return slice.writer || peer != self; });
  }

  // Debts are numbered DATA first, then the slices.
  class Votes {
   public:
    void reset(size_t debts) DANNAN_EXCLUDES(_mutex) {
      Lock lock(_mutex);
      _yes.assign(debts, {});
      _over.assign(debts, false);
      _closed.assign(debts, false);
    }
    // Every member that has said yes, `peer` now among them.
    std::set<NodeId> add(size_t debt, const NodeId& peer) DANNAN_EXCLUDES(_mutex) {
      Lock lock(_mutex);
      _yes[debt].insert(peer);
      return _yes[debt];
    }
    bool over(size_t debt) const DANNAN_EXCLUDES(_mutex) {
      Lock lock(_mutex);
      return _over[debt];
    }
    // True for the one caller that ends it.
    bool end(size_t debt) DANNAN_EXCLUDES(_mutex) {
      Lock lock(_mutex);
      if (_over[debt]) return false;
      _over[debt] = true;
      return true;
    }
    // Its put's number is closed at a member: true for the first to say so. The others are asked still.
    bool close(size_t debt) DANNAN_EXCLUDES(_mutex) {
      Lock lock(_mutex);
      if (_closed[debt]) return false;
      _closed[debt] = true;
      return true;
    }

   private:
    mutable dannan::contract::Mutex _mutex;
    std::vector<std::set<NodeId>> _yes DANNAN_GUARDED_BY(_mutex);
    std::vector<bool> _over DANNAN_GUARDED_BY(_mutex);
    std::vector<bool> _closed DANNAN_GUARDED_BY(_mutex);
  };
  Votes votes;
};

// The lanes at work, one for each peer at most. Its lock is taken with no other held.
class DistributedStore::OwedLanes {
 public:
  using Pass = std::shared_ptr<OwedPass>;
  // What a lane has to do: a pass, the claims of copies that landed on its peer, or both.
  struct Work {
    Pass pass;
    std::vector<PlacedCopy> placed;
  };
  using Body = std::function<void(std::stop_token, NodeId, Work)>;

  // `peer` is back: it is asked again, whatever a lane still waiting on it comes to say.
  void back(const NodeId& peer) DANNAN_EXCLUDES(_mutex) {
    Lock lock(_mutex);
    _quiet.erase(peer);
    if (const auto found = _lanes.find(peer); found != _lanes.end()) found->second.back = true;
  }

  // Gives the pass to each peer it asks something of. A lane at work goes on to it when it is done; a
  // peer whose last lane ended in silence is left out, unless `everyone`. The owed thread's.
  void give(const Pass& pass, bool everyone, const Body& body) DANNAN_EXCLUDES(_mutex) {
    // Joined as this goes, after the lock.
    std::vector<std::jthread> ended;
    Lock lock(_mutex);
    if (everyone) _quiet.clear();
    take_ended(ended);
    for (const auto& [peer, record] : pass->peers) {
      if (!pass->asks(peer)) continue;
      if (const auto found = _lanes.find(peer); found != _lanes.end()) {
        found->second.next.pass = pass;
        continue;
      }
      if (const auto quiet = _quiet.find(peer); quiet != _quiet.end() && quiet->second == record.incarnation) continue;
      start(peer, {pass, {}}, body);
    }
  }

  // Gives the peer's lane the copies that landed on it, the lane keeping `most` at the most. Those it did
  // not take are left in `copies`. A quiet peer is asked: it has just answered. The owed thread's.
  void give_placed(const NodeId& peer, std::vector<PlacedCopy>& copies, size_t most, const Body& body) DANNAN_EXCLUDES(_mutex) {
    // Joined as this goes, after the lock.
    std::vector<std::jthread> ended;
    Lock lock(_mutex);
    take_ended(ended);
    const auto found = _lanes.find(peer);
    if (found == _lanes.end()) {
      start(peer, {nullptr, copies}, body);
      copies.clear();
      return;
    }
    auto& waiting = found->second.next.placed;
    const auto taken = static_cast<std::ptrdiff_t>(std::min(copies.size(), most - std::min(most, waiting.size())));
    waiting.insert(waiting.end(), copies.begin(), copies.begin() + taken);
    copies.erase(copies.begin(), copies.begin() + taken);
  }

  // The lane's own last word on its work: what to do next, or nothing when it has ended. `silent`, the
  // incarnation that did not answer the pass, if one did not.
  Work done(const NodeId& peer, const std::optional<NodeId>& silent) DANNAN_EXCLUDES(_mutex) {
    Lock lock(_mutex);
    auto& lane = _lanes.at(peer);
    auto next = std::exchange(lane.next, {});
    if (silent && !lane.back) {
      _quiet.insert_or_assign(peer, *silent);
      next.pass.reset();
    }
    lane.back = false;
    lane.ended = !next.pass && next.placed.empty();
    return next;
  }

  // Where a section goes on after the debt a peer last left unanswered.
  std::optional<ledger::DataDebt> data_after(const NodeId& peer) const DANNAN_EXCLUDES(_mutex) {
    Lock lock(_mutex);
    const auto found = _data_after.find(peer);
    return found == _data_after.end() ? std::nullopt : std::optional(found->second);
  }
  std::optional<ledger::ControlDebt> control_after(const NodeId& peer) const DANNAN_EXCLUDES(_mutex) {
    Lock lock(_mutex);
    const auto found = _control_after.find(peer);
    return found == _control_after.end() ? std::nullopt : std::optional(found->second);
  }
  void data_unanswered(const NodeId& peer, const ledger::DataDebt& debt) DANNAN_EXCLUDES(_mutex) {
    Lock lock(_mutex);
    _data_after.insert_or_assign(peer, debt);
  }
  void control_unanswered(const NodeId& peer, const ledger::ControlDebt& debt) DANNAN_EXCLUDES(_mutex) {
    Lock lock(_mutex);
    _control_after.insert_or_assign(peer, debt);
  }

  // The bodies in memory at once, over every lane. False when stopped first.
  bool take_body(const std::stop_token& stop) DANNAN_EXCLUDES(_mutex) {
    Lock lock(_mutex);
    if (!_body_free.wait(lock.native(), stop, [&]() DANNAN_REQUIRES(_mutex) { return _bodies < most_bodies; })) return false;
    ++_bodies;
    return true;
  }
  void give_body() noexcept DANNAN_EXCLUDES(_mutex) {
    {
      Lock lock(_mutex);
      --_bodies;
    }
    _body_free.notify_one();
  }

  // Once the owed thread has ended and the calls are stopped.
  void stop() DANNAN_EXCLUDES(_mutex) {
    std::vector<std::jthread> threads;
    {
      Lock lock(_mutex);
      for (auto& [peer, lane] : _lanes) {
        lane.thread.request_stop();
        threads.push_back(std::move(lane.thread));
      }
    }
    for (auto& thread : threads)
      if (thread.joinable()) thread.join();
  }

 private:
  static constexpr size_t most_bodies = 4;
  struct Lane {
    Work next;
    bool back = false;
    bool ended = false;
    std::jthread thread;
  };
  void take_ended(std::vector<std::jthread>& ended) DANNAN_REQUIRES(_mutex) {
    for (auto lane = _lanes.begin(); lane != _lanes.end();) {
      if (!lane->second.ended) {
        ++lane;
        continue;
      }
      ended.push_back(std::move(lane->second.thread));
      lane = _lanes.erase(lane);
    }
  }
  void start(const NodeId& peer, Work work, const Body& body) DANNAN_REQUIRES(_mutex) {
    auto& lane = _lanes[peer];
    try {
      lane.thread = std::jthread([body, peer, work = std::move(work)](std::stop_token stop) { body(stop, peer, work); });
    } catch (...) {
      _lanes.erase(peer);
      throw;
    }
  }
  mutable dannan::contract::Mutex _mutex;
  std::condition_variable_any _body_free;
  size_t _bodies DANNAN_GUARDED_BY(_mutex) = 0;
  std::map<NodeId, Lane> _lanes DANNAN_GUARDED_BY(_mutex);
  // The peers whose last lane ended in silence, and the incarnation that was silent.
  std::map<NodeId, NodeId> _quiet DANNAN_GUARDED_BY(_mutex);
  std::map<NodeId, ledger::DataDebt> _data_after DANNAN_GUARDED_BY(_mutex);
  std::map<NodeId, ledger::ControlDebt> _control_after DANNAN_GUARDED_BY(_mutex);
};

namespace {

// A class as the operator reads it: speculative is the budget's word for background work.
std::string memory_class(dannan::sched::WorkClass work) {
  return work == dannan::sched::WorkClass::speculative ? "background" : std::string(dannan::sched::work_class_name(work));
}

}  // namespace

uint64_t memory_room(const dannan::sched::RetainedMemoryStats& budget, dannan::sched::WorkClass work) {
  using dannan::sched::WorkClass;
  auto room = budget.capacity_bytes;
  const auto keep = [&](uint64_t reserve) { room -= std::min(room, reserve); };
  if (work == WorkClass::control) return room;
  keep(budget.control_reserve_bytes);
  if (work == WorkClass::foreground) return room;
  keep(budget.foreground_reserve_bytes);
  if (work == WorkClass::loader) return room;
  keep(budget.loader_reserve_bytes);
  return room;
}

std::string memory_never_fits(const dannan::sched::RetainedMemoryStats& budget, uint64_t extent_bytes) {
  using dannan::sched::WorkClass;
  std::string out;
  for (const auto work : {WorkClass::control, WorkClass::foreground, WorkClass::loader, WorkClass::speculative}) {
    const auto room = memory_room(budget, work);
    if (extent_bytes <= room) continue;
    out += (out.empty() ? "" : ", ") + memory_class(work) + " extent_bytes=" + std::to_string(extent_bytes) + " room_bytes=" + std::to_string(room);
  }
  return out;
}

// A read's cancel is a flag its caller sets and tells nobody of, and the budget looks at a flag only when it is
// woken. So one thread looks at the flags of the reads that wait, and wakes the budget for one that is set; each
// read keeps the one wait, and its place in its class's queue. Thread-safe.
class DistributedStore::MemoryWaits {
 public:
  explicit MemoryWaits(dannan::Budget& budget) : _budget(budget) {}

  std::optional<dannan::sched::RetainedMemoryLedger::Lease> acquire(dannan::sched::WorkClass work, uint64_t bytes, dannan::contract::TimePoint end,
                                                                    const std::atomic_bool* cancelled) {
    Waiting waiting{cancelled};
    {
      Lock lock(_mutex);
      if (_stopped) return std::nullopt;
      _waiting.insert(&waiting);
    }
    if (cancelled) _wake.notify_all();
    struct Leave {
      MemoryWaits& waits;
      Waiting& waiting;
      ~Leave() {
        Lock lock(waits._mutex);
        waits._waiting.erase(&waiting);
      }
    } leave{*this, waiting};
    return _budget.acquire(work, object_payload_owner, bytes, end, &waiting.ended);
  }

  void watch(const std::stop_token& stop) {
    while (!stop.stop_requested()) {
      bool ended = false;
      {
        Lock lock(_mutex);
        if (!_wake.wait(lock, stop, [&]() DANNAN_NO_THREAD_SAFETY_ANALYSIS { return watched_locked(); })) return;
        _wake.wait_for(lock, stop, std::chrono::milliseconds(25), [] { return false; });
        for (auto* waiting : _waiting)
          if (waiting->cancelled && waiting->cancelled->load(std::memory_order_relaxed) && !waiting->ended.exchange(true)) ended = true;
      }
      if (ended) _budget.wake();
    }
  }

  void stop() {
    {
      Lock lock(_mutex);
      _stopped = true;
      for (auto* waiting : _waiting) waiting->ended = true;
    }
    _budget.wake();
  }

 private:
  struct Waiting {
    const std::atomic_bool* cancelled = nullptr;
    std::atomic_bool ended{false};
  };
  bool watched_locked() const DANNAN_REQUIRES(_mutex) {
    return std::any_of(_waiting.begin(), _waiting.end(), [](const Waiting* waiting) { return waiting->cancelled && !waiting->ended.load(); });
  }

  dannan::Budget& _budget;
  dannan::contract::Mutex _mutex;
  std::condition_variable_any _wake;
  std::set<Waiting*> _waiting DANNAN_GUARDED_BY(_mutex);
  bool _stopped DANNAN_GUARDED_BY(_mutex) = false;
};

DistributedStore::DistributedStore(dannan::Context& context, Stores stores, DistributedStoreOptions options)
    : _context(context),
      _activity(stores.activity ? *stores.activity : context.activity()),
      _executor(context.time().executor()),
      _data(stores.data),
      _control(stores.control),
      _cache(stores.cache),
      _claims(stores.claims),
      _ledger(stores.ledger),
      _currency(stores.currency),
      _owed(stores.owed),
      _claim_debts(stores.claim_debts),
      _deletes(stores.deletes),
      _space_heads(std::move(stores.space_heads)),
      _options(options),
      _time(context.time().source()),
      _self(context.identity().id()),
      _logger(context.logger("dagda.store")),
      _storage_event(context.events().kind("storage")),
      _credit(stores.credit),
      _io(stores.io),
      _control_fetch(context, stores.control, stores.claims, stores.data.claim_locks(), options.metadata_call,
                     dannan::net::CallWatch{options.control_no_progress, std::nullopt}),
      _offers(_time, options.object_transfer_call),
      _repair(std::make_unique<RepairState>()),
      _shared(std::make_shared<Shared>()),
      _memory_waits(std::make_unique<MemoryWaits>(context.budget())),
      _owed_lanes(std::make_unique<OwedLanes>()) {
  if (!_options.replication) throw std::invalid_argument("the store needs at least one replica");
  // Refused here, loudly: an extent past what the wire carries is written and never
  // copied, and a claim past what a peer takes is refused by every peer.
  if (!_options.extent_size || _options.extent_size > message::max_object_bytes)
    throw std::invalid_argument("extent_size " + std::to_string(_options.extent_size) + " must be non-zero and at most the wire's max_object_bytes of " +
                                std::to_string(message::max_object_bytes) + " (store/messages.h)");
  if (!_options.retain_batch || _options.retain_batch > message::max_retain_batch)
    throw std::invalid_argument("retain_batch " + std::to_string(_options.retain_batch) + " must be non-zero and at most the wire's max_retain_batch of " +
                                std::to_string(message::max_retain_batch) + " (store/messages.h)");
  _repair->time = &_time;
  _repair->teach = [this](uint64_t bytes, std::chrono::steady_clock::duration elapsed) { note_network(bytes, elapsed); };
  {
    WriteLock lock(_shared->alive);
    _shared->store = this;
  }
  for (size_t i = 0; i < std::max<size_t>(1, _options.workers); ++i)
    _workers.emplace_back([this](std::stop_token stop) { _context.threads().loop("dagda.store-worker", stop, [this, stop] { worker_loop(stop); }); });
  _prompt_thread = std::jthread(
      [this](std::stop_token stop) { _context.threads().loop("dagda.prompt-replication", stop, [this, stop] { prompt_replication_loop(stop); }); });
  _local_writer =
      std::jthread([this](std::stop_token stop) { _context.threads().loop("dagda.local-copy-writer", stop, [this, stop] { local_writer_loop(stop); }); });
  _memory_watch =
      std::jthread([this](std::stop_token stop) { _context.threads().loop("dagda.memory-waits", stop, [this, stop] { _memory_waits->watch(stop); }); });
  // A debt kept from before a restart is drained from the start.
  if (_owed || _claim_debts) {
    {
      Lock lock(_owed_mutex);
      _owed_due = (_owed && _owed->size() > 0) || (_claim_debts && !_claim_debts->behind().empty());
    }
    _owed_thread = std::jthread([this](std::stop_token stop) { _context.threads().loop("dagda.owed-copies", stop, [this, stop] { owed_loop(stop); }); });
  }
  _watch = _context.nodes().watch(_executor, [weak = std::weak_ptr<Shared>(_shared)](dannan::RosterChange change) {
    const auto shared = weak.lock();
    if (!shared) return;
    ReadLock lock(shared->alive);
    if (shared->store) shared->store->on_roster(change);
  });
}

CallOutcome DistributedStore::call_and_wait(const NodeRecord& target, dannan::net::MessageType type, Bytes payload, FrameType frame,
                                            std::chrono::milliseconds deadline, dannan::net::CallWatch watch) {
  return store::call_and_wait(_context, _calls, target, type, std::move(payload), frame, deadline, watch);
}

DistributedStore::~DistributedStore() {
  _context.nodes().unwatch(_watch);
  _stopping = true;
  stop_memory_waits();
  // Every call a worker waits on completes at once, cancelled.
  _calls.stop();
  _control_fetch.begin_stop();
  {
    WriteLock lock(_shared->alive);
    _shared->store = nullptr;
  }
  {
    Lock lock(_jobs_mutex);
    _jobs_stopped = true;
  }
  _jobs_wake.notify_all();
  for (auto& worker : _workers) worker.request_stop();
  for (auto& worker : _workers)
    if (worker.joinable()) worker.join();
  _local_writer.request_stop();
  _local_copy_wake.notify_all();
  if (_local_writer.joinable()) _local_writer.join();
  _prompt_thread.request_stop();
  _prompt_wake.notify_all();
  if (_prompt_thread.joinable()) _prompt_thread.join();
  _owed_thread.request_stop();
  _owed_wake.notify_all();
  if (_owed_thread.joinable()) _owed_thread.join();
  _owed_lanes->stop();
  _memory_watch.request_stop();
  if (_memory_watch.joinable()) _memory_watch.join();
}

// ---- Placement -------------------------------------------------------------

std::vector<NodeRecord> DistributedStore::hosting(const std::vector<NodeRecord>& nodes) const { return dannan::placement::with_advert(nodes, extents_advert); }

void DistributedStore::drop_retired(dannan::RosterSnapshot& roster) const {
  // Nobody away, as nearly always: nobody to drop.
  if (roster.all.size() == roster.active.size()) return;
  const auto members = _context.nodes().members();
  std::erase_if(roster.all, [&](const NodeRecord& node) {
    return !members.contains(node.id) && std::none_of(roster.active.begin(), roster.active.end(), [&](const NodeRecord& live) { return live.id == node.id; });
  });
}

std::vector<NodeRecord> DistributedStore::cluster() const {
  auto roster = _context.nodes().snapshot();
  drop_retired(roster);
  return std::move(roster.all);
}

std::vector<NodeRecord> DistributedStore::ranked(const ObjectId& id) const {
  // The one choke point for DATA placement: owners, fallbacks, claims and
  // prompt replication all use it, so only nodes that host extents are ever
  // candidates. Every node gossips the same adverts, so all compute the same.
  return _context.nodes().placement(id.bytes, _options.replication, data_scheme(), extents_advert);
}

DistributedStore::WritePlacement DistributedStore::write_placement(const ObjectId& id) const {
  // One snapshot, narrowed in place: a write ranked twice from two roster reads
  // copied every record four times over (the side-by-side harness, 2026-11-15).
  auto roster = _context.nodes().snapshot();
  drop_retired(roster);
  const auto not_hosting = [](const NodeRecord& node) { return !node.adverts.contains(extents_advert); };
  std::erase_if(roster.all, not_hosting);
  std::erase_if(roster.active, not_hosting);
  WritePlacement out;
  out.order = dannan::placement::by_capacity(id.bytes, roster.active, _options.replication, data_scheme());
  // Every node live, as nearly always: the same candidates rank the same, so the set
  // is the order's head and the write ranks once.
  const bool all_live = roster.all.size() == roster.active.size() && std::all_of(roster.active.begin(), roster.active.end(), [&](const NodeRecord& live) {
                          return std::any_of(roster.all.begin(), roster.all.end(), [&](const NodeRecord& node) { return node.id == live.id; });
                        });
  if (all_live) {
    out.set.assign(out.order.begin(), out.order.begin() + static_cast<std::ptrdiff_t>(std::min(out.order.size(), _options.replication)));
    return out;
  }
  out.set = dannan::placement::by_capacity(id.bytes, roster.all, _options.replication, data_scheme());
  if (out.set.size() > _options.replication) out.set.resize(_options.replication);
  return out;
}

DistributedStore::LogicalCapacity DistributedStore::logical_capacity() const {
  auto nodes = _context.nodes().active();
  std::erase_if(nodes, [](const NodeRecord& node) { return !node.adverts.contains(extents_advert); });
  const auto local = [&] {
    const uint64_t limit = _data.limit();
    return LogicalCapacity{limit, std::min(limit, _data.used())};
  };
  if (nodes.empty()) return local();
  const size_t replicas = std::max<size_t>(1, std::min<size_t>(_options.replication, nodes.size()));
  const uint64_t total = dannan::placement::logical_capacity(nodes, replicas, capacity_advert);
  if (!total) return local();
  // The sum of every node's used over the replicas, exact without a 128-bit
  // integer (pedantic C++ has none): each node's quotient, then the remainders',
  // saturating at the largest figure.
  constexpr uint64_t most = std::numeric_limits<uint64_t>::max();
  uint64_t used = 0;
  uint64_t remainders = 0;
  for (const auto& node : nodes) {
    const auto bytes = used_of(node);
    const auto share = bytes / replicas;
    used = used > most - share ? most : used + share;
    remainders += bytes % replicas;
  }
  const auto rest = remainders / replicas;
  used = used > most - rest ? most : used + rest;
  return {total, std::min(used, total)};
}

std::vector<NodeRecord> DistributedStore::replication_set(const ObjectId& id) const { return replication_set(id, cluster()); }

std::vector<NodeRecord> DistributedStore::replication_set(const ObjectId& id, const std::vector<NodeRecord>& nodes) const {
  auto set = dannan::placement::by_capacity(id.bytes, hosting(nodes), _options.replication, data_scheme());
  if (set.size() > _options.replication) set.resize(_options.replication);
  return set;
}

bool DistributedStore::should_own(const ObjectId& id) const {
  auto owners = ranked(id);
  if (owners.size() > _options.replication) owners.resize(_options.replication);
  return std::any_of(owners.begin(), owners.end(), [&](const NodeRecord& node) { return node.id == _self; });
}

bool DistributedStore::holds_extents() const { return _context.nodes().self().advert(extents_advert).has_value(); }

bool DistributedStore::has(const ObjectId& id) const { return _data.has(id); }

bool DistributedStore::locally_available(const ObjectId& id) const { return _data.has(id) || _cache.has(id); }

bool DistributedStore::cache_local(const ObjectId& id, std::span<const uint8_t> data) {
  if (!_cache.enabled()) return false;
  try {
    const auto admitted = admit_data(FrameType::speculative, data.size(), no_caller_deadline);
    const bool classed = _wrote_classed.load(std::memory_order_relaxed) || message::says_classes(_data.copy_classes(id));
    return admitted && _cache.put(id, data, classed);
  } catch (const std::exception& error) {
    _logger.debug("cache write-through skipped object=" + to_string(id) + " error=" + error.what());
    return false;
  }
}

bool DistributedStore::hydration_available() const { return _cache.enabled(); }

bool DistributedStore::hydrate(const ObjectId& id, ReadOptions options) {
  if (locally_available(id)) return true;
  if (!_cache.enabled()) return false;
  // One time across the fetch and the cache's write, as a read's stages.
  const auto until = options.deadline.count() > 0 ? std::optional(_time.now() + options.deadline) : std::nullopt;
  const auto read = get_remote(id, options, false, until);
  if (!read.object) return false;
  const auto admitted = admit_data(options.frame, read.object->bytes.size(), left_of(until), options.cancelled.get());
  return admitted && _cache.put(id, read.object->bytes, message::says_classes(read.object->classes));
}

namespace {

// Under the stripes of `part`: makes young what of it is here and no delete has marked, and returns the rest, sorted and unique.
template <typename Renew>
std::vector<ObjectId> renew_unless_deleting(const ClaimLocks& locks, std::span<const ObjectId> part, Renew&& renew) {
  std::vector<ObjectId> staying;
  std::vector<ObjectId> absent;
  for (const auto& id : part) (locks.deleting(id) ? absent : staying).push_back(id);
  const auto missing = renew(std::span<const ObjectId>(staying));
  absent.insert(absent.end(), missing.begin(), missing.end());
  std::sort(absent.begin(), absent.end());
  absent.erase(std::unique(absent.begin(), absent.end()), absent.end());
  return absent;
}

// The same over a list of any length, a sub-batch of stripes at a time.
template <typename Renew>
std::vector<ObjectId> renew_here(ClaimLocks& locks, const std::vector<ObjectId>& ids, Renew&& renew) {
  std::vector<ObjectId> absent;
  (void)locks.in_batches(ids, [&](std::span<const ObjectId> part) {
    const auto missing = renew_unless_deleting(locks, part, renew);
    absent.insert(absent.end(), missing.begin(), missing.end());
    return true;
  });
  std::sort(absent.begin(), absent.end());
  absent.erase(std::unique(absent.begin(), absent.end()), absent.end());
  return absent;
}

}  // namespace

std::vector<ObjectId> DistributedStore::retain_data_here(const std::vector<ObjectId>& input, const contract::RetentionDot& dot) {
  auto ids = input;
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  std::vector<ObjectId> elsewhere;
  (void)_data.claim_locks().in_batches(ids, [&](std::span<const ObjectId> part) {
    // Renewed before it is claimed: a key written again with the same object put nothing, so
    // the copy here may be as old as its first put.
    const auto absent = renew_unless_deleting(_data.claim_locks(), part, [&](std::span<const ObjectId> present) { return _data.renew(present); });
    std::vector<ObjectId> held;
    for (const auto& id : part)
      if (!std::binary_search(absent.begin(), absent.end(), id)) held.push_back(id);
    elsewhere.insert(elsewhere.end(), absent.begin(), absent.end());
    if (!held.empty()) _claims.retain_batch(contract::RetentionClass::data, held, dot);
    return true;
  });
  std::sort(elsewhere.begin(), elsewhere.end());
  return elsewhere;
}

std::vector<ObjectId> DistributedStore::renew_data_here(const std::vector<ObjectId>& ids) {
  return renew_here(_data.claim_locks(), ids, [&](std::span<const ObjectId> part) { return _data.renew(part); });
}

std::vector<ObjectId> DistributedStore::renew_control_here(const std::vector<ObjectId>& ids) {
  // One guard serves both classes.
  return renew_here(_data.claim_locks(), ids, [&](std::span<const ObjectId> part) { return _control.renew(part); });
}

uint64_t DistributedStore::reachability_epoch() const noexcept {
  return (_context.events().count(dannan::status::NodeEvents::membership) << 8) + _data.online_backends();
}

// ---- Workers ---------------------------------------------------------------

bool DistributedStore::submit(std::function<void()> job, size_t ephemeral_bytes) {
  {
    Lock lock(_jobs_mutex);
    if (_jobs_stopped) return false;
    if (ephemeral_bytes) {
      if (_ephemeral_bytes + ephemeral_bytes > _options.ephemeral_queue_bytes) return false;
      _ephemeral_bytes += ephemeral_bytes;
      job = [this, inner = std::move(job), ephemeral_bytes] {
        struct Release {
          DistributedStore& store;
          size_t bytes;
          ~Release() {
            Lock lock(store._jobs_mutex);
            store._ephemeral_bytes -= bytes;
          }
        } release{*this, ephemeral_bytes};
        inner();
      };
    }
    _jobs.push_back(std::move(job));
  }
  _jobs_wake.notify_one();
  return true;
}

void DistributedStore::worker_loop(std::stop_token stop) {
  while (true) {
    std::function<void()> job;
    {
      Lock lock(_jobs_mutex);
      _jobs_wake.wait(lock.native(), stop, [&]() DANNAN_REQUIRES(_jobs_mutex) { return !_jobs.empty() || _jobs_stopped; });
      // Jobs still queued as the store goes are dropped: an ephemeral write
      // among them is lost, as its level allows.
      if (stop.stop_requested() || _jobs_stopped) return;
      job = std::move(_jobs.front());
      _jobs.pop_front();
    }
    try {
      job();
    } catch (const std::exception& error) {
      _logger.warn(std::string("store job failed: ") + error.what());
    }
  }
}

// ---- Writes ----------------------------------------------------------------

void DistributedStore::check_write(const ObjectId& id, std::span<const uint8_t> data) const {
  if (object_id(data) != id) throw std::runtime_error("object hash mismatch");
  if (data.size() > _options.extent_size) throw std::runtime_error("DATA object exceeds configured extent size");
}

message::WritePrincipal DistributedStore::writer_of(const std::optional<dannan::contract::Principal>& principal, const std::string& prefix) const {
  message::WritePrincipal out;
  out.principal = principal ? *principal : dannan::contract::Principal{dannan::contract::Principal::Kind::node, dannan::identity::to_string(_self)};
  out.prefix = prefix.empty() ? _options.domain.name : prefix;
  return out;
}

std::optional<std::string> DistributedStore::scope_refusal(const message::WritePrincipal& writer) const {
  const auto decision = _context.identity().verify(writer.principal, writer.prefix);
  if (decision.allowed) return std::nullopt;
  return scope_refusal_text(decision);
}

std::shared_ptr<DistributedStore::TicketRecord> DistributedStore::new_ticket(const ObjectId& id, Durability level, bool deferred) {
  // Each forgotten ticket's waiters, told its own evidence.
  std::vector<std::pair<std::shared_ptr<Waiter>, WriteEvidence>> forgotten;
  size_t over_ceiling = 0;
  std::shared_ptr<TicketRecord> record;
  {
    Lock lock(_shared->mutex);
    record = std::make_shared<TicketRecord>(_shared->next_serial++, id, level, deferred);
    _shared->tickets.emplace(record->serial, record);
    // Past the bound, settled tickets go, oldest first; one still waiting never does, nor
    // a deferred one nobody has yet asked after, as Macha's batch, the caller's, kept
    // every extent it was handed until its publisher consumed it. One walk frees what
    // it can; when tickets still waiting keep the table over its bound, the next walk is
    // put off until it has grown as much again, so a publication of many extents costs
    // amortized constant time a write, not a walk each.
    const auto bound = std::max<size_t>(1, _options.max_tickets);
    if (_shared->tickets.size() > std::max(bound, _shared->ticket_walk_at)) {
      for (auto it = _shared->tickets.begin(); it != _shared->tickets.end() && _shared->tickets.size() > bound;) {
        Lock ticket_lock(it->second->mutex);
        // A deferred ticket nobody has asked after is a publication's extent its
        // publisher has yet to consume: kept, settled or not.
        if (!it->second->evidence_locked().settled || (it->second->deferred && !it->second->asked)) {
          ++it;
          continue;
        }
        auto waiters = std::exchange(it->second->waiters, {});
        if (!waiters.empty()) {
          const auto evidence = it->second->evidence_locked();
          for (auto& waiter : waiters) forgotten.emplace_back(std::move(waiter), evidence);
        }
        ticket_lock.unlock();
        it = _shared->tickets.erase(it);
      }
      _shared->ticket_walk_at = _shared->tickets.size() > bound ? _shared->tickets.size() * 2 : bound;
    }
    // The ceiling on tickets still waiting: the oldest goes, its waiters told.
    const auto ceiling = std::max(bound, _options.max_waiting_tickets);
    while (_shared->tickets.size() > ceiling) {
      auto oldest = _shared->tickets.begin();
      {
        Lock ticket_lock(oldest->second->mutex);
        auto waiters = std::exchange(oldest->second->waiters, {});
        if (!waiters.empty()) {
          const auto evidence = oldest->second->evidence_locked();
          for (auto& waiter : waiters) forgotten.emplace_back(std::move(waiter), evidence);
        }
      }
      _shared->tickets.erase(oldest);
      ++over_ceiling;
    }
  }
  if (over_ceiling)
    _logger.warn("deferred write tickets over their ceiling: " + std::to_string(over_ceiling) +
                 " still waiting forgotten, oldest first; a deferred write nobody waits on holds its ticket until then");
  for (const auto& [waiter, evidence] : forgotten) tell(waiter, evidence);
  return record;
}

WriteEvidence DistributedStore::run_write(const ObjectId& id, std::span<const uint8_t> data, const WriteOptions& options, std::shared_ptr<TicketRecord> into) {
  _activity.note(options.frame, data.size());
  const auto write_started = _time.now();
  // A deadline of the caller's runs from here. With none, no clock runs on the
  // write at all, as Macha's (replicate): its local copy waits under the arbiter's
  // window and each peer's put under call_no_progress, and it ends when each has
  // answered or been spilled past.
  const bool own_deadline = options.deadline.count() > 0;
  const auto deadline = _time.now() + options.deadline;
  // An ephemeral write runs in the background as the store's ordinary write.
  const auto level = options.ack_level == Durability::ephemeral ? Durability::replicated : options.ack_level;
  const bool deferred = options.deferred;
  const auto classes = ledger::PutClasses::written(options.object_class);
  if (message::says_classes(classes)) _wrote_classed.store(true, std::memory_order_relaxed);

  auto placement = write_placement(id);
  const auto set = std::move(placement.set);
  auto nodes = std::move(placement.order);
  // The local store is the first replica tried, then placement order, so an
  // offsite writer's first copy and its readers do not depend on the WAN.
  if (const auto self = std::find_if(nodes.begin(), nodes.end(), [&](const NodeRecord& node) { return node.id == _self; });
      self != nodes.end() && self != nodes.begin())
    std::rotate(nodes.begin(), self, self + 1);
  std::set<NodeId> live;
  for (const auto& node : nodes) live.insert(node.id);
  std::set<NodeId> members;
  for (const auto& node : set) members.insert(node.id);

  // Durable writes to the local store and every live member at once, the
  // rest standing by for a member that refuses. The others seek their floor
  // from the first nodes in order.
  std::vector<NodeRecord> order;
  std::set<NodeId> waited;
  size_t floor = 0;
  size_t initial = 0;
  if (level == Durability::durable) {
    if (!nodes.empty() && nodes.front().id == _self) order.push_back(nodes.front());
    for (const auto& node : nodes)
      if (members.contains(node.id)) {
        waited.insert(node.id);
        if (node.id != _self) order.push_back(node);
      }
    initial = order.size();
    for (const auto& node : nodes)
      if (std::none_of(order.begin(), order.end(), [&](const NodeRecord& o) { return o.id == node.id; })) order.push_back(node);
    floor = waited.size();
  } else {
    order = nodes;
    // Persisted: the disk that took it, this node's first. Replicated: a majority of
    // the replication set on disk, dead members counted (the stack's acknowledgement
    // standard, the maintainer, 2026-11-15), or the spread the write names, at most the
    // copies kept; write_copies no longer decides it.
    const auto kept = std::max<size_t>(1, set.size());
    if (!nodes.empty()) floor = level == Durability::persisted ? 1 : options.spread > 0 ? std::min(options.spread, kept) : kept / 2 + 1;
    initial = std::min(floor, order.size());
  }
  const size_t target = std::min(_options.replication, nodes.size());

  auto run = std::make_shared<WriteRun>();
  run->deferred = deferred;
  run->time = &_time;
  const auto writer = writer_of(options.principal, options.prefix);
  // Encoded at the first peer call, on this thread (every launch is): a write whose
  // only copy is this node's never copies its bytes into a message.
  std::optional<Bytes> payload;
  const auto type = deferred ? message::put_object_deferred : message::put_object;
  size_t next_fallback = initial;
  size_t replacement_needed = 0;
  // A member of the set that ended holding no copy, refusal aside: the object owes it one.
  bool owes = false;

  const auto launch = [&](const NodeRecord& node) {
    size_t index = 0;
    {
      Lock lock(run->mutex);
      run->calls.push_back({});
      run->calls.back().node = node;
      run->calls.back().started = _time.now();
      index = run->calls.size() - 1;
    }
    if (node.id == _self) {
      bool ok = false;
      // A refusal that can pass (busy, stopping, full, no disk) leaves the copy
      // owed to this node, as a peer's would.
      bool passing = false;
      std::string why;
      std::optional<DurabilityTicket> durability;
      try {
        // This replica checks the writer's scope before it stores, as every
        // replica does; a refusal is evidence, never a bare failure.
        const auto refusal = scope_refusal(writer);
        // This node's device admits the write as a peer's would: no lease is
        // held across another node's answer.
        // A write with a deadline of its own keeps it; one with none waits as a
        // peer's server would, and fails in its words.
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - _time.now());
        const auto admitted =
            refusal ? std::nullopt
                    : admit_data(options.frame, data.size(), own_deadline ? std::optional(std::max(left, std::chrono::milliseconds(1))) : no_caller_deadline,
                                 options.cancelled.get());
        if (refusal) {
          why = *refusal;
        } else if (!admitted) {
          passing = true;
          why = own_deadline ? "503 storage_busy: DATA resource admission busy or stopping" : "503 stopping: DATA resource admission stopping";
        } else if (const auto claimed = options.claim ? claim_put(_data.claim_locks(), _claims, contract::RetentionClass::data, id, *options.claim, _time,
                                                                  own_deadline ? deadline : _time.now() + _options.call_no_progress, deferred)
                                                      : PutClaimed::stands;
                   claimed != PutClaimed::stands) {
          passing = claimed == PutClaimed::deleting;
          why = passing ? "503 storage_busy: a delete has the object" : "409 put_closed: the put's number is closed here";
        } else {
          const bool held = _data.has(id);
          if (deferred) {
            durability = _data.put_deferred(id, data, classes);
            ok = durability.has_value();
          } else {
            ok = _data.put(id, data, classes);
          }
          if (ok && !held) _context.events().notify(_storage_event);
          // With no disk online nothing was measured, so the store is not called full.
          if (!ok) why = _data.online_backends() ? "507 storage_full: storage limit reached" : "503 storage_unavailable: no DATA disk is online";
          passing = !ok;
        }
      } catch (const std::exception& error) {
        why = error.what();
      }
      {
        Lock lock(run->mutex);
        auto& call = run->calls[index];
        call.done = true;
        call.ok = ok;
        call.refused = !ok && !passing;
        call.why = why;
        call.durability = durability;
        call.took = std::chrono::duration_cast<std::chrono::milliseconds>(_time.now() - call.started);
      }
      return;
    }
    // A call runs on past the write while it moves, so a slow peer's answer still
    // reaches the ticket.
    if (!payload)
      payload = message::encode_object(id, data, writer, _context.buffers()->take(data.size() + message::object_overhead), classes, options.claim,
                                       _options.object_transfer_call);
    auto handle = _context.routes().call(
        node, type, *payload, options.frame, _options.object_transfer_call, _executor,
        [run, index, weak = std::weak_ptr<Shared>(_shared), peer = node.id, id,
         claims = owe_placed(node.id, contract::RetentionClass::data, id)](CallOutcome outcome) {
          if (const auto shared = weak.lock()) {
            ReadLock alive(shared->alive);
            if (shared->store) shared->store->note_placed(peer, contract::RetentionClass::data, id, claims, outcome);
          }
          run->complete(index, std::move(outcome));
        },
        peer_call_watch());
    Lock lock(run->mutex);
    run->calls[index].handle = std::move(handle);
  };

  // This node, when it holds a copy, is first in order, and only its launch waits.
  for (size_t i = 0; i < initial; ++i) launch(order[i]);

  // The caller's budget over the whole write (Macha's put_impl, 98b816d
  // :352-386): any copy landing, fallback starting, pending call moving within it
  // or move of the caller's counter re-arms it.
  const auto budget = options.no_progress_budget;
  const bool budgeted = budget.count() > 0;
  uint64_t progress_seen = budgeted && options.progress ? options.progress->load(std::memory_order_relaxed) : 0;
  auto window_started = _time.now();
  size_t done_seen = 0;
  // The caller's cancel, seen while the write still waited (Macha's put fails then).
  bool cancelled_seen = false;

  size_t success = 0;
  {
    Lock lock(run->mutex);
    while (true) {
      success = 0;
      size_t unfinished = 0;
      size_t stalled = 0;
      size_t waited_unfinished = 0;
      size_t waited_ok = 0;
      size_t done = 0;
      bool moving = false;
      const auto now = _time.now();
      auto wake = own_deadline ? deadline : now + look_at_the_clock;
      for (auto& call : run->calls) {
        const bool member_waited = waited.contains(call.node.id);
        if (call.done) ++done;
        if (!call.done && call.handle && call.handle->idle_for() < budget) moving = true;
        if (call.done) {
          if (call.ok) {
            ++success;
            if (member_waited) ++waited_ok;
          } else if (!call.counted) {
            call.counted = true;
            if (!call.spilled) ++replacement_needed;
          }
          continue;
        }
        ++unfinished;
        if (member_waited) ++waited_unfinished;
        // A durable write waits on a live member; the others spill past a peer
        // stalled beyond write_stall.
        if (level != Durability::durable && !call.spilled && call.handle) {
          // A call not placed yet has made no progress to judge.
          const auto idle = call.handle->idle_for();
          if (idle == std::chrono::milliseconds::max()) {
            wake = std::min(wake, now + std::max(std::chrono::milliseconds(1), _options.write_stall / 4));
          } else if (idle >= _options.write_stall) {
            call.spilled = true;
            call.counted = true;
            ++replacement_needed;
            _logger.debug("object write stalled; spilling id=" + to_string(id) + " peer=" + dannan::identity::to_string(call.node.id).substr(0, 12) +
                          " no_progress_ms=" + std::to_string(idle.count()));
          } else {
            wake = std::min(wake, now + (_options.write_stall - idle));
          }
        }
        if (call.spilled) ++stalled;
      }
      const bool satisfied = level == Durability::durable ? (waited_ok == waited.size() && success > 0) : (floor && success >= floor);
      if (satisfied) break;
      if (budgeted) {
        const auto counted = options.progress ? options.progress->load(std::memory_order_relaxed) : progress_seen;
        if (done != done_seen || moving || counted != progress_seen) window_started = now;
        done_seen = done;
        progress_seen = counted;
        if (now - window_started >= budget) {
          for (auto& call : run->calls)
            if (!call.done && call.handle) call.handle->cancel();
          _logger.debug("object write made no progress within budget id=" + to_string(id) + " budget_ms=" + std::to_string(budget.count()) +
                        " success=" + std::to_string(success) + " sought=" + std::to_string(floor));
          break;
        }
        wake = std::min(wake, window_started + budget);
      }
      if ((options.cancelled && options.cancelled->load(std::memory_order_relaxed)) || _stopping.load()) {
        for (auto& call : run->calls)
          if (!call.done && call.handle) call.handle->cancel();
        cancelled_seen = options.cancelled && options.cancelled->load(std::memory_order_relaxed);
        break;
      }
      if (own_deadline && now >= deadline) break;
      if (replacement_needed && next_fallback < order.size()) {
        --replacement_needed;
        const auto node = order[next_fallback++];
        lock.unlock();
        launch(node);
        lock.lock();
        window_started = _time.now();
        continue;
      }
      const size_t untried = order.size() - next_fallback;
      if (level == Durability::durable) {
        // Every member has answered; what refused has spilled to whoever
        // would stand in.
        if (!waited_unfinished && !unfinished) break;
      } else {
        // No further copy can be had promptly: what landed is the write. A
        // stalled peer is waited for only while nothing has landed.
        if (success > 0 && success + (unfinished - stalled) + untried < floor) break;
        if (!success && !unfinished && !untried) break;
      }
      if (options.cancelled) wake = std::min(wake, now + std::chrono::milliseconds(20));
      wake = std::max(wake, now + std::chrono::milliseconds(1));
      run->changed.wait_for(lock.native(), std::min<std::chrono::nanoseconds>(wake - now, look_at_the_clock));
    }

    // Each remote copy that landed teaches the network estimate, timed by its own call,
    // as Macha's write does (ds:435 at f0597a4).
    for (const auto& call : run->calls)
      if (call.done && call.ok && call.node.id != _self) note_network(data.size(), call.took);

    // The evidence, built under the run's lock: a call answering from here on
    // lands in the ticket instead.
    auto record = into ? std::move(into) : new_ticket(id, options.ack_level, deferred);
    {
      Lock ticket_lock(record->mutex);
      // A deferred write that ended short is made durable at what landed, as Macha's
      // batch required (ds:375, :475 at f0597a4); the rest is owed to prompt replication.
      // That is landed_durable; met still asks the level's floor.
      record->sought = floor;
      record->landed = deferred && level != Durability::durable && success > 0 && success < floor ? success : floor;
      record->cancelled = cancelled_seen;
      record->frame = options.frame;
      record->claim = options.claim;
      record->replicas.clear();
      const auto from_call = [&](ReplicaRecord& replica, const WriteRun::Call& call) {
        if (!call.done) {
          replica.evidence.state = ReplicaState::pending;
          replica.evidence.why = "no answer yet";
          replica.awaiting = Awaiting::call;
        } else if (call.ok && call.durability) {
          replica.evidence.state = ReplicaState::pending;
          replica.evidence.why = "awaiting barrier";
          replica.evidence.durability = call.durability;
          replica.awaiting = Awaiting::barrier;
        } else if (call.ok) {
          acknowledge(replica);
        } else if (call.refused || !success) {
          // A write that landed nowhere is lost and owes nothing: what it was
          // refused, of whatever kind, is a refusal.
          replica.evidence.state = ReplicaState::refused;
          replica.evidence.why = call.why;
        } else {
          replica.evidence.state = ReplicaState::pending;
          replica.evidence.why = "owed to repair: " + call.why;
        }
      };
      const auto call_on = [&](const NodeId& node) DANNAN_REQUIRES(run->mutex) -> const WriteRun::Call* {
        for (const auto& call : run->calls)
          if (call.node.id == node) return &call;
        return nullptr;
      };
      for (const auto& member : set) {
        ReplicaRecord replica;
        replica.evidence.node = member.id;
        replica.evidence.in_set = true;
        replica.waited = waited.contains(member.id);
        if (const auto* call = call_on(member.id)) {
          from_call(replica, *call);
        } else if (!live.contains(member.id)) {
          // Dead to Dannan: not waited on. A durable write's ticket brings it
          // the object when it is back.
          replica.evidence.state = ReplicaState::pending;
          replica.evidence.why = "dead";
          replica.awaiting = level == Durability::durable ? Awaiting::dead : Awaiting::none;
        } else {
          replica.evidence.state = ReplicaState::pending;
          replica.evidence.why = "owed to repair";
        }
        if (replica.evidence.state == ReplicaState::pending && replica.awaiting != Awaiting::barrier) owes = true;
        record->replicas.push_back(std::move(replica));
      }
      for (const auto& call : run->calls) {
        if (members.contains(call.node.id)) continue;
        // A node outside the set that never answered at all is no evidence.
        if (call.done && !call.ok && !call.refused) continue;
        ReplicaRecord replica;
        replica.evidence.node = call.node.id;
        from_call(replica, call);
        record->replicas.push_back(std::move(replica));
      }
    }
    run->ticket = record;
    into = record;
  }

  if (success > 0 && success < target) queue_prompt_replication(id);
  // Recorded before the write answers, so a debt outlives this node's restart; the drain
  // pays it as the members come back (owed_loop).
  // A set short of the copies kept, while a member is forgotten or still opening its store, may be
  // short for want of it.
  if (!owes && success > 0 && set.size() < _options.replication) owes = !unheard_members(cluster()).empty();
  if (owes && success > 0) note_owed(id, options.claim);
  // Macha's slow-write line (distributed_store.cpp:279-289 at 98b816d): a write of
  // half a second or more says where its time went.
  const auto total = std::chrono::duration_cast<std::chrono::milliseconds>(_time.now() - write_started);
  if (total >= std::chrono::milliseconds(500) && _logger.enabled(dannan::status::LogLevel::debug)) {
    std::chrono::milliseconds local{0};
    std::chrono::milliseconds remote_max{0};
    {
      Lock lock(run->mutex);
      for (const auto& call : run->calls) {
        if (!call.done) continue;
        if (call.node.id == _self)
          local = call.took;
        else
          remote_max = std::max(remote_max, call.took);
      }
    }
    _logger.debug("object write quorum id=" + to_string(id) + " bytes=" + std::to_string(data.size()) + " replicas=" + std::to_string(target) +
                  " required=" + std::to_string(floor) + " minimum=" + std::to_string(floor) + " success=" + std::to_string(success) +
                  " local_ms=" + std::to_string(local.count()) + " remote_max_ms=" + std::to_string(remote_max.count()) +
                  // Macha's result: a copy landed and the caller did not cancel, a write
                  // that ended short of its floor included (ds:475 at f0597a4).
                  " total_ms=" + std::to_string(total.count()) + " result=" + std::to_string(success > 0 && !cancelled_seen ? 1 : 0));
  }
  std::vector<std::shared_ptr<Waiter>> told;
  WriteEvidence evidence;
  {
    Lock lock(into->mutex);
    told = into->due_waiters_locked();
    evidence = into->evidence_locked();
  }
  for (const auto& waiter : told) tell(waiter, evidence);
  if (!success) _logger.debug("object write landed nowhere id=" + to_string(id) + " level=" + durability_name(options.ack_level));
  return evidence;
}

WriteEvidence DistributedStore::write(const ObjectId& id, std::span<const uint8_t> data, WriteOptions options) {
  check_write(id, data);
  if (options.ack_level != Durability::ephemeral) return run_write(id, data, options);
  // Received and queued: the set is named pending until the queued write
  // runs.
  auto record = new_ticket(id, Durability::ephemeral, options.deferred);
  {
    Lock lock(record->mutex);
    for (const auto& member : replication_set(id)) {
      ReplicaRecord replica;
      replica.evidence.node = member.id;
      replica.evidence.in_set = true;
      replica.evidence.why = "queued";
      replica.awaiting = Awaiting::queued;
      record->replicas.push_back(std::move(replica));
    }
    if (record->replicas.empty()) {
      ReplicaRecord replica;
      replica.evidence.node = _self;
      replica.evidence.why = "queued";
      replica.awaiting = Awaiting::queued;
      record->replicas.push_back(std::move(replica));
    }
  }
  Bytes copy(data.begin(), data.end());
  const auto size = copy.size();
  const bool queued =
      submit([this, id, bytes = std::move(copy), options, record]() mutable { (void)run_write(id, bytes, options, record); }, std::max<size_t>(1, size));
  Lock lock(record->mutex);
  if (!queued)
    for (auto& replica : record->replicas) {
      replica.evidence.state = ReplicaState::refused;
      replica.evidence.why = "the ephemeral queue is full";
      replica.awaiting = Awaiting::none;
    }
  return record->evidence_locked();
}

void DistributedStore::write(const ObjectId& id, Bytes data, WriteOptions options, boost::asio::any_io_executor executor, WriteDone done) {
  check_write(id, data);
  if (options.ack_level == Durability::ephemeral) {
    auto evidence = write(id, std::span<const uint8_t>(data), options);
    boost::asio::post(executor, [done = std::move(done), evidence = std::move(evidence)] { done(evidence); });
    return;
  }
  auto job = [this, id, bytes = std::move(data), options, executor, done]() {
    auto evidence = run_write(id, bytes, options);
    boost::asio::post(executor, [done, evidence = std::move(evidence)] { done(evidence); });
  };
  if (!submit(std::move(job))) {
    WriteEvidence refused_evidence;
    refused_evidence.id = id;
    refused_evidence.ack_level = options.ack_level;
    refused_evidence.settled = true;
    refused_evidence.lost = true;
    boost::asio::post(executor, [done = std::move(done), refused_evidence] { done(refused_evidence); });
  }
}

ObjectId DistributedStore::put(std::span<const uint8_t> data, WriteOptions options) {
  const auto started = _time.now();
  const auto id = object_id(data);
  const auto evidence = write(id, data, options);
  // Macha's: a cancel seen while the write waited fails it, whatever landed.
  if (evidence.cancelled) throw std::runtime_error("object replication cancelled");
  if (!evidence.holders() && options.ack_level != Durability::ephemeral) throw StorageUnavailable("object replication quorum unavailable");
  if (_logger.enabled(dannan::status::LogLevel::all))
    _logger.trace("DIAG object-put id=" + to_string(id) + " bytes=" + std::to_string(data.size()) +
                  " ms=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(_time.now() - started).count()));
  return id;
}

bool DistributedStore::put(const ObjectId& id, std::span<const uint8_t> data, WriteOptions options) {
  const auto evidence = write(id, data, options);
  if (evidence.cancelled) return false;
  return options.ack_level == Durability::ephemeral ? !evidence.lost : evidence.holders() > 0;
}

ObjectId DistributedStore::put_deferred(std::span<const uint8_t> data, WriteOptions options) {
  options.deferred = true;
  return put(data, options);
}

WriteEvidence DistributedStore::put_deferred_here(const ObjectId& id, std::span<const uint8_t> data, FrameType frame) {
  WriteOptions options;
  options.deferred = true;
  options.frame = frame;
  // Here is one copy, and this node is tried first; on a node that hosts none, the
  // next in placement order: persisted, the disk that took it (the maintainer, 2026-11-15).
  options.ack_level = Durability::persisted;
  return write(id, data, options);
}

WriteEvidence DistributedStore::put_deferred_here(const ObjectId& id, std::span<const uint8_t> data, FrameType frame, std::chrono::milliseconds deadline) {
  WriteOptions options;
  options.deferred = true;
  options.frame = frame;
  options.ack_level = Durability::persisted;
  // Zero would be no deadline at all.
  options.deadline = std::max(deadline, std::chrono::milliseconds(1));
  return write(id, data, options);
}

bool DistributedStore::put_here(const ObjectId& id, std::span<const uint8_t> data, FrameType frame) { return put_here_by(id, data, frame, std::nullopt); }

bool DistributedStore::put_here(const ObjectId& id, std::span<const uint8_t> data, FrameType frame, std::chrono::milliseconds deadline) {
  return put_here_by(id, data, frame, _time.now() + deadline);
}

bool DistributedStore::put_here_by(const ObjectId& id, std::span<const uint8_t> data, FrameType frame, std::optional<dannan::contract::TimePoint> until) {
  WriteOptions options;
  options.frame = frame;
  options.ack_level = Durability::persisted;
  // Elsewhere, within what is left; with nothing left, nowhere: a zero deadline is none.
  const auto put_elsewhere = [&] {
    if (until) {
      options.deadline = *left_of(until);
      if (options.deadline.count() <= 0) return false;
    }
    return put(id, data, options);
  };
  if (!holds_extents()) return put_elsewhere();
  check_write(id, data);
  if (const auto refusal = scope_refusal(writer_of(std::nullopt, {}))) {
    _logger.debug("local write refused id=" + to_string(id) + " " + *refusal);
    return false;
  }
  bool held = false;
  {
    const auto admitted = admit_data(frame, data.size(), left_of(until));
    if (!admitted) return put_elsewhere();
    held = _data.has(id);
    if (!_data.put(id, data, ledger::PutClasses::written(""))) return put_elsewhere();
  }
  if (!held) _context.events().notify(_storage_event);
  queue_prompt_replication(id);
  return true;
}

ledger::PutClasses DistributedStore::said_or_known(const ObjectId& id, const ledger::PutClasses& said) const {
  if (said.said != ledger::PutClasses::Said::nothing) return said;
  if (auto known = _data.classes(id)) return ledger::PutClasses::copied(std::move(*known));
  if (_cache.names_classes()) return ledger::PutClasses::copied({.unknown = true, .stored_kind = false, .names = {}});
  return _data.copy_classes(id);
}

bool DistributedStore::put_on(const NodeRecord& target, const ObjectId& id, std::span<const uint8_t> data, const ledger::PutClasses& classes, FrameType frame,
                              std::optional<std::chrono::milliseconds> within, const std::optional<contract::PutClaim>& claim, bool* put_closed) {
  if (target.id == _self) {
    // Only a write puts here under a claim, by its own path; one asked for here is not passed over.
    if (claim) return false;
    // A copy this node takes for repair or replication is its own write.
    if (const auto refusal = scope_refusal(writer_of(std::nullopt, {}))) {
      _logger.debug("local copy refused id=" + to_string(id) + " " + *refusal);
      return false;
    }
    const auto admitted = admit_data(frame, data.size(), within ? within : no_caller_deadline);
    if (!admitted) return false;
    const bool held = _data.has(id);
    const bool ok = _data.put(id, data, said_or_known(id, classes));
    if (ok && !held) _context.events().notify(_storage_event);
    return ok;
  }
  // No lease here across the peer's admission: two nodes replicating to each
  // other would each wait on the other's slot.
  const auto bound = within ? std::min(_options.object_transfer_call, *within) : _options.object_transfer_call;
  if (bound.count() <= 0) return false;
  auto payload = message::encode_object(id, data, std::nullopt, _context.buffers()->take(data.size() + message::object_overhead), said_or_known(id, classes),
                                        claim, bound);
  const auto claims = owe_placed(target.id, contract::RetentionClass::data, id);
  const auto started = _time.now();
  const auto outcome = call_and_wait(target, message::put_object, std::move(payload), frame, bound, peer_call_watch());
  note_placed(target.id, contract::RetentionClass::data, id, claims, outcome);
  const bool ok = outcome.reply && outcome.reply->type == dannan::net::message::ok;
  if (put_closed && refused_as(outcome, "put_closed")) *put_closed = true;
  if (ok) note_network(data.size(), _time.now() - started);
  // Foreground bytes moved, as Macha's put_on notes them (ds:1345-1346 at f0597a4).
  if (frame == FrameType::foreground) _activity.note(frame, data.size());
  return ok;
}

DistributedStore::Copied DistributedStore::copy_on(const NodeRecord& target, const ObjectId& id, std::span<const uint8_t> data,
                                                   const ledger::PutClasses& classes, FrameType frame, std::optional<std::chrono::milliseconds> within) {
  if (target.id == _self) return put_on(target, id, data, classes, frame, within) ? Copied::held : Copied::not_taken;
  const auto bound = within ? std::min(_options.object_transfer_call, *within) : _options.object_transfer_call;
  if (bound.count() <= 0) return Copied::not_taken;
  auto message = copy_message(target.id, contract::RetentionClass::data, id, data, bound, said_or_known(id, classes));
  const auto started = _time.now();
  const auto outcome = call_and_wait(target, message.type, std::move(message.payload), frame, bound, peer_call_watch());
  const auto copied = note_placed(message.sent, outcome);
  if (copied == Copied::held) note_network(data.size(), _time.now() - started);
  if (frame == FrameType::foreground) _activity.note(frame, data.size());
  return copied;
}

// ---- Tickets ---------------------------------------------------------------

std::optional<WriteEvidence> DistributedStore::status(Ticket ticket) const {
  std::shared_ptr<TicketRecord> record;
  {
    Lock lock(_shared->mutex);
    const auto found = _shared->tickets.find(ticket.serial);
    if (found == _shared->tickets.end()) return std::nullopt;
    record = found->second;
  }
  Lock lock(record->mutex);
  record->asked = true;
  return record->evidence_locked();
}

void DistributedStore::wait(Ticket ticket, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, WriteDone done) {
  wait_until(ticket, false, deadline, std::move(executor), std::move(done));
}

void DistributedStore::wait_complete(Ticket ticket, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, WriteDone done) {
  wait_until(ticket, true, deadline, std::move(executor), std::move(done));
}

void DistributedStore::wait_until(Ticket ticket, bool complete, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, WriteDone done) {
  auto record = arm_wait(ticket, complete, deadline, std::move(executor), std::move(done));
  if (record) submit([this, record = std::move(record), until = _time.now() + deadline] { run_barriers({record}, until); });
}

void DistributedStore::wait(std::vector<Ticket> tickets, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, ManyDone done) {
  if (tickets.empty()) {
    boost::asio::post(executor, [done = std::move(done)] { done({}); });
    return;
  }
  // Each slot is written by its own completion; the last to finish reads them.
  struct Gathered {
    std::vector<WriteEvidence> evidence;
    std::atomic<size_t> left;
    boost::asio::any_io_executor executor;
    ManyDone done;
  };
  auto gathered = std::make_shared<Gathered>();
  gathered->evidence.resize(tickets.size());
  gathered->left = tickets.size();
  gathered->executor = std::move(executor);
  gathered->done = std::move(done);
  std::vector<std::shared_ptr<TicketRecord>> due;
  for (size_t i = 0; i < tickets.size(); ++i) {
    auto record = arm_wait(tickets[i], false, deadline, _executor, [gathered, i](WriteEvidence evidence) {
      gathered->evidence[i] = std::move(evidence);
      if (gathered->left.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
      boost::asio::post(gathered->executor, [gathered] { gathered->done(std::move(gathered->evidence)); });
    });
    if (record) due.push_back(std::move(record));
  }
  // Only once every ticket is in: the one job sees them all.
  if (!due.empty()) submit([this, due = std::move(due), until = _time.now() + deadline] { run_barriers(due, until); });
}

std::vector<WriteEvidence> DistributedStore::wait(const std::vector<Ticket>& tickets, std::chrono::milliseconds deadline) {
  return wait_here(tickets, false, deadline);
}

std::vector<WriteEvidence> DistributedStore::wait_here(const std::vector<Ticket>& tickets, bool complete, std::chrono::milliseconds deadline) {
  // On the caller's thread, which waits anyway, as Macha's durability_barrier ran
  // (distributed_store.cpp:681 at f0597a4): no timer, worker job or post a ticket,
  // so a publication's barrier crosses no more threads than the barrier's own.
  const auto until = _time.now() + deadline;
  auto sync = std::make_shared<SyncWait>();
  {
    Lock lock(sync->mutex);
    sync->slots.resize(tickets.size());
    sync->left = tickets.size();
  }
  std::vector<std::pair<std::shared_ptr<TicketRecord>, std::shared_ptr<Waiter>>> armed;
  std::vector<std::shared_ptr<TicketRecord>> due;
  for (size_t i = 0; i < tickets.size(); ++i) {
    auto waiter = std::make_shared<Waiter>();
    waiter->complete = complete;
    waiter->sync = sync;
    waiter->slot = i;
    std::shared_ptr<TicketRecord> record;
    {
      Lock lock(_shared->mutex);
      if (const auto found = _shared->tickets.find(tickets[i].serial); found != _shared->tickets.end()) record = found->second;
    }
    if (!record) {
      // Forgotten: an evidence with no ticket, settled.
      WriteEvidence unknown;
      unknown.settled = true;
      tell(waiter, unknown);
      continue;
    }
    bool barriers = false;
    {
      Lock lock(record->mutex);
      record->asked = true;
      for (const auto& replica : record->replicas)
        if (replica.awaiting == Awaiting::barrier && !replica.running) barriers = true;
      const auto evidence = record->evidence_locked();
      if (complete ? evidence.complete : evidence.settled) {
        lock.unlock();
        tell(waiter, evidence);
        continue;
      }
      record->waiters.push_back(waiter);
    }
    armed.emplace_back(record, waiter);
    if (barriers) due.push_back(std::move(record));
  }
  if (!due.empty()) run_barriers(due, until);
  {
    Lock lock(sync->mutex);
    // The deadline is the node's: its clock is looked at each second at least, as the owed
    // loop's is, so a clock that stands still keeps the caller waiting for the answers.
    while (sync->left != 0 && _time.now() < until) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - _time.now());
      (void)sync->filled.wait_for(lock.native(), std::clamp(left, std::chrono::milliseconds(1), std::chrono::milliseconds(1000)),
                                  [&]() DANNAN_REQUIRES(sync->mutex) { return sync->left == 0; });
    }
  }
  // At the deadline, each still waiting is told the evidence as it stands, as the
  // asynchronous wait's timer tells it.
  for (const auto& [record, waiter] : armed) {
    if (waiter->fired.load()) continue;
    WriteEvidence evidence;
    {
      Lock lock(record->mutex);
      std::erase(record->waiters, waiter);
      evidence = record->evidence_locked();
    }
    tell(waiter, evidence);
  }
  std::vector<WriteEvidence> out;
  out.reserve(tickets.size());
  Lock lock(sync->mutex);
  // Every waiter has fired; one told on another thread may still be filling its slot.
  sync->filled.wait(lock.native(), [&]() DANNAN_REQUIRES(sync->mutex) { return sync->left == 0; });
  for (auto& slot : sync->slots) out.push_back(slot ? std::move(*slot) : WriteEvidence{});
  return out;
}

std::shared_ptr<DistributedStore::TicketRecord> DistributedStore::arm_wait(Ticket ticket, bool complete, std::chrono::milliseconds deadline,
                                                                           boost::asio::any_io_executor executor, WriteDone done) {
  std::shared_ptr<TicketRecord> record;
  {
    Lock lock(_shared->mutex);
    if (const auto found = _shared->tickets.find(ticket.serial); found != _shared->tickets.end()) record = found->second;
  }
  if (!record) {
    // Forgotten: an evidence with no ticket, settled.
    WriteEvidence unknown;
    unknown.settled = true;
    boost::asio::post(executor, [done = std::move(done), unknown] { done(unknown); });
    return nullptr;
  }
  auto waiter = std::make_shared<Waiter>();
  waiter->executor = executor;
  waiter->done = std::move(done);
  waiter->complete = complete;
  // The deadline is on the node's time; armed before the waiter is shared, so tell() reads it
  // safely. One that fires before the waiter is listed tells the evidence as it stands.
  waiter->timer = dannan::contract::TimeWait::start(_executor, _time, _time.now() + deadline, [waiter, record] {
    WriteEvidence evidence;
    {
      Lock lock(record->mutex);
      std::erase(record->waiters, waiter);
      evidence = record->evidence_locked();
    }
    tell(waiter, evidence);
  });
  bool barriers = false;
  {
    Lock lock(record->mutex);
    record->asked = true;
    for (const auto& replica : record->replicas)
      if (replica.awaiting == Awaiting::barrier && !replica.running) barriers = true;
    const auto evidence = record->evidence_locked();
    if (complete ? evidence.complete : evidence.settled) {
      lock.unlock();
      tell(waiter, evidence);
      return nullptr;
    }
    // Told already (its deadline passed while it was armed): nothing is left to tell it.
    if (!waiter->fired.load()) record->waiters.push_back(waiter);
  }
  return barriers ? record : nullptr;
}

std::optional<WriteEvidence> DistributedStore::wait(Ticket ticket, std::chrono::milliseconds deadline) {
  if (!status(ticket)) return std::nullopt;
  auto evidence = std::move(wait_here({ticket}, false, deadline).front());
  if (!evidence.ticket.valid()) return std::nullopt;
  return evidence;
}

namespace {

// Macha's line when a barrier leaves a write short of its durability
// (distributed_store.cpp:753-764 at 98b816d): each copy, its place and why. Written by
// the barrier round, whoever waits.
void note_unmet_barrier(const dannan::status::ScopedLogger& logger, const WriteEvidence& evidence) {
  if (!evidence.deferred || evidence.landed_durable || !evidence.ticket.valid() || !logger.enabled(dannan::status::LogLevel::debug)) return;
  bool transient = false;
  std::string detail;
  for (const auto& replica : evidence.replicas) {
    if (replica.state == ReplicaState::pending) transient = true;
    detail += " replica=" + dannan::identity::to_string(replica.node).substr(0, 12);
    if (replica.durability)
      detail += " epoch=" + dannan::identity::to_string(replica.durability->epoch).substr(0, 8) + " gen=" + std::to_string(replica.durability->generation);
    const auto outcome = replica.state == ReplicaState::acknowledged ? std::string("durable") : replica.why.empty() ? std::string("unexamined") : replica.why;
    detail += " outcome=\"" + outcome + "\"";
  }
  logger.debug("object durability quorum unavailable id=" + to_string(evidence.id) + " required=" + std::to_string(evidence.sought) +
               " durable=" + std::to_string(evidence.acknowledged()) + (transient ? " transient=yes" : " transient=no") + detail);
}

}  // namespace

std::optional<WriteEvidence> DistributedStore::wait_complete(Ticket ticket, std::chrono::milliseconds deadline) {
  if (!status(ticket)) return std::nullopt;
  auto evidence = std::move(wait_here({ticket}, true, deadline).front());
  if (!evidence.ticket.valid()) return std::nullopt;
  return evidence;
}

void DistributedStore::run_barriers(const std::vector<std::shared_ptr<TicketRecord>>& records, dannan::contract::TimePoint until) {
  // One place, and every ticket with a copy awaiting its barrier there.
  struct Place {
    NodeId node;
    DurabilityTicket ticket;
    // The most urgent frame of the writes it makes durable.
    FrameType frame = FrameType::speculative;
    std::vector<std::shared_ptr<TicketRecord>> records;
  };
  using PlaceKey = std::tuple<NodeId, NodeId, uint64_t, uint64_t>;
  std::map<PlaceKey, std::shared_ptr<Place>> places;
  for (const auto& record : records) {
    Lock lock(record->mutex);
    for (auto& replica : record->replicas) {
      if (replica.awaiting != Awaiting::barrier || replica.running || !replica.evidence.durability) continue;
      replica.running = true;
      const auto& ticket = *replica.evidence.durability;
      auto& place = places[{replica.evidence.node, ticket.epoch, ticket.domain, ticket.backend_instance}];
      if (!place) {
        place = std::make_shared<Place>();
        place->node = replica.evidence.node;
        place->ticket = ticket;
        place->frame = record->frame;
      }
      place->ticket.generation = std::max(place->ticket.generation, ticket.generation);
      if (dannan::sched::frame_priority(record->frame) < dannan::sched::frame_priority(place->frame)) place->frame = record->frame;
      place->records.push_back(record);
    }
  }
  // Once every place of this round has answered, acknowledged, refused or failed
  // for now, a wait for its tickets to settle answers with the evidence as it stands,
  // as Macha's barrier answered false at once on a transient failure and ignored a
  // peer spilled past (distributed_store.cpp:766-767 at f0597a4). A wait for the
  // ticket to complete waits on.
  // Its lines are Macha's barrier's (distributed_store.cpp:725-727, 760-764 at f0597a4),
  // written as it ends and before any wait for its tickets to settle is told: one line
  // for what was re-derived, here and on every peer probed, and one for each write left
  // short.
  struct Round {
    explicit Round(dannan::status::ScopedLogger logger_) : logger(std::move(logger_)) {}
    const dannan::status::ScopedLogger logger;
    std::atomic<size_t> left{0};
    std::vector<std::shared_ptr<TicketRecord>> records;
    std::atomic<bool> rederived{false};
    std::atomic<size_t> reasserted{0};
    std::atomic<size_t> absent{0};
    std::atomic<size_t> peers_probed{0};
  };
  auto round = std::make_shared<Round>(_logger);
  round->left = places.size();
  round->records = records;
  const auto place_done = [round] {
    if (round->left.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
    if (round->rederived.load())
      round->logger.info("object durability re-derived after incarnation change reasserted=" + std::to_string(round->reasserted.load()) +
                         " absent=" + std::to_string(round->absent.load()) + " peers=" + std::to_string(round->peers_probed.load()));
    for (const auto& record : round->records) {
      std::vector<std::shared_ptr<Waiter>> due;
      WriteEvidence evidence;
      {
        Lock lock(record->mutex);
        evidence = record->evidence_locked();
        std::erase_if(record->waiters, [&](const std::shared_ptr<Waiter>& waiter) {
          if (waiter->complete) return false;
          due.push_back(waiter);
          return true;
        });
      }
      note_unmet_barrier(round->logger, evidence);
      for (const auto& waiter : due) tell(waiter, evidence);
    }
  };
  // A replica changed by the round: a wait for its ticket to complete is told when it
  // does; one for it to settle, when the round ends (place_done).
  const auto in_round = [](const std::shared_ptr<TicketRecord>& record, const NodeId& node, const auto& change) {
    std::vector<std::shared_ptr<Waiter>> told;
    WriteEvidence evidence;
    {
      Lock lock(record->mutex);
      change(record->replica_locked(node));
      evidence = record->evidence_locked();
      if (evidence.complete)
        std::erase_if(record->waiters, [&](const std::shared_ptr<Waiter>& waiter) {
          if (!waiter->complete) return false;
          told.push_back(waiter);
          return true;
        });
    }
    for (const auto& waiter : told) tell(waiter, evidence);
  };
  // A refusal because a peer's process or backend changed means "your ticket
  // is dead", not "your bytes are gone" (discipline 1): asked again with the
  // ids, the peer answers from disk with fresh tickets.
  const auto transient = [](ReplicaRecord& replica, const std::string& why) {
    replica.evidence.why = "awaiting barrier: " + why;
    replica.running = false;
  };
  const auto refuse = [](ReplicaRecord& replica, BarrierLoss loss, const std::string& why) {
    replica.evidence.state = ReplicaState::refused;
    replica.evidence.loss = loss;
    replica.evidence.why = why;
    replica.awaiting = Awaiting::none;
    replica.running = false;
  };
  const auto each = [in_round](const std::vector<std::shared_ptr<TicketRecord>>& tickets, const NodeId& node, const auto& change) {
    for (const auto& record : tickets) in_round(record, node, change);
  };
  // Remote barriers go out first, so the local one's batch window does not
  // serialise them.
  // The roster is read only when a place is a peer: a publication whose copies are all
  // this node's copies no record for its barrier.
  std::map<NodeId, NodeRecord> peers;
  if (std::any_of(places.begin(), places.end(), [&](const auto& entry) { return entry.second->node != _self; }))
    for (auto& peer : _context.nodes().roster()) peers.emplace(peer.id, std::move(peer));
  for (const auto& [key, place] : places) {
    if (place->node == _self) continue;
    const auto found = peers.find(place->node);
    if (found == peers.end()) {
      each(place->records, place->node, [&](ReplicaRecord& replica) { refuse(replica, BarrierLoss::unknown_node, "unknown node"); });
      place_done();
      continue;
    }
    const auto peer = found->second;
    const auto left = *left_of(until);
    if (left.count() <= 0) {
      each(place->records, place->node, [&](ReplicaRecord& replica) { transient(replica, "the wait's deadline passed"); });
      place_done();
      continue;
    }
    message::BarrierRequest request{place->ticket, {}};
    _context.routes().call(
        peer, message::object_durability_barrier, message::encode_barrier(request), place->frame, left, _executor,
        [this, weak = std::weak_ptr<Shared>(_shared), asked = place, peer, until, transient, refuse, each, in_round, round, place_done](CallOutcome outcome) {
          if (outcome.reply && outcome.reply->type == dannan::net::message::ok) {
            each(asked->records, asked->node, [](ReplicaRecord& replica) { acknowledge(replica); });
            place_done();
            return;
          }
          if (!refused_with(outcome, 409)) {
            const auto why = outcome_text(outcome);
            each(asked->records, asked->node, [&](ReplicaRecord& replica) { transient(replica, why); });
            place_done();
            return;
          }
          const auto shared = weak.lock();
          if (!shared) {
            place_done();
            return;
          }
          ReadLock alive(shared->alive);
          if (!shared->store) {
            each(asked->records, asked->node, [](ReplicaRecord& replica) { replica.running = false; });
            place_done();
            return;
          }
          // The probe has what the first call left of the wait's deadline, not the whole of it
          // again: a copy whose probe runs on is not asked after by the next wait.
          const auto remaining = *left_of(until);
          if (remaining.count() <= 0) {
            each(asked->records, asked->node, [&](ReplicaRecord& replica) { transient(replica, "the wait's deadline passed before the probe"); });
            place_done();
            return;
          }
          // Every id that named this place, a probe for each claim they were put
          // under and as many ids as a request may carry, counted on the round's
          // line; the place is done once every part has answered.
          round->rederived = true;
          round->peers_probed.fetch_add(1);
          struct Part {
            std::optional<contract::PutClaim> claim;
            std::vector<std::shared_ptr<TicketRecord>> records;
          };
          std::vector<Part> asks;
          for (const auto& record : asked->records) {
            std::optional<contract::PutClaim> claim;
            {
              Lock lock(record->mutex);
              claim = record->claim;
            }
            // The last part of a claim is the one with room.
            const auto open = std::find_if(asks.rbegin(), asks.rend(), [&](const Part& part) { return part.claim == claim; });
            if (open != asks.rend() && open->records.size() < message::max_barrier_probe)
              open->records.push_back(record);
            else
              asks.push_back({claim, {record}});
          }
          auto parts = std::make_shared<std::atomic<size_t>>(asks.size());
          const auto part_done = [parts, place_done] {
            if (parts->fetch_sub(1) == 1) place_done();
          };
          for (const auto& [claim, part] : asks) {
            message::BarrierRequest probe{asked->ticket, {}, claim, remaining};
            for (const auto& record : part) probe.probe.push_back(record->id);
            _context.routes().call(peer, message::object_durability_barrier, message::encode_barrier(probe), asked->frame, remaining, _executor,
                                   [part = part, node = asked->node, transient, refuse, each, in_round, round, part_done](CallOutcome answer) {
                                     if (!answer.reply || answer.reply->type != dannan::net::message::ok) {
                                       const auto why = outcome_text(answer);
                                       each(part, node, [&](ReplicaRecord& replica) { transient(replica, "probe: " + why); });
                                       part_done();
                                       return;
                                     }
                                     try {
                                       const auto fresh = message::decode_probe_answer(answer.reply->payload);
                                       const std::map<ObjectId, DurabilityTicket> present(fresh.present.begin(), fresh.present.end());
                                       for (const auto& record : part) {
                                         const auto held = present.find(record->id);
                                         // Definitive when absent: the peer no longer holds it. Put it again.
                                         (held != present.end() ? round->reasserted : round->absent).fetch_add(1);
                                         in_round(record, node, [&](ReplicaRecord& replica) {
                                           if (held != present.end())
                                             acknowledge(replica, held->second);
                                           else
                                             refuse(replica, BarrierLoss::absent_on_peer, "absent on the peer after its restart");
                                         });
                                       }
                                     } catch (const std::exception& error) {
                                       const std::string why = error.what();
                                       each(part, node, [&](ReplicaRecord& replica) { transient(replica, "probe: " + why); });
                                     }
                                     part_done();
                                   });
          }
        });
  }
  for (const auto& [key, place] : places) {
    if (place->node != _self) continue;
    // Apart from the bytes' barrier, whose failure is answered from disk: a claim that is not durable is not.
    try {
      _claims.sync_claims();
    } catch (const std::exception& error) {
      const std::string why = std::string("the claims cannot be made durable: ") + error.what();
      _logger.warn("local storage durability barrier failed: " + why);
      each(place->records, place->node, [&](ReplicaRecord& replica) { transient(replica, why); });
      place_done();
      continue;
    }
    try {
      _data.durability_barrier(place->ticket, DurabilityUrgency::batchable);
      each(place->records, place->node, [](ReplicaRecord& replica) { acknowledge(replica); });
    } catch (const std::exception& error) {
      // A stale ticket, or a barrier that failed: either way the answer comes from
      // disk, no call, and heals (the maintainer, 2026-11-14: "healing is better", as Macha's
      // re-derivation at f0597a4, distributed_store.cpp:606-646). Only another
      // process's ticket is not worth a warning. A copy that cannot be re-derived is
      // absent, and the object is put again.
      if (place->ticket.epoch == _context.identity().durability_epoch() || !dynamic_cast<const StaleDurabilityTicket*>(&error))
        _logger.warn("local storage durability barrier failed: " + std::string(error.what()));
      // Counted on the round's line, as Macha counts its stale local tokens.
      round->rederived = true;
      for (const auto& record : place->records) {
        const auto fresh = _data.reassert_durable(record->id, place->ticket);
        (fresh ? round->reasserted : round->absent).fetch_add(1);
        in_round(record, place->node, [&](ReplicaRecord& replica) {
          if (fresh)
            acknowledge(replica, fresh);
          else
            refuse(replica, BarrierLoss::absent_here, "absent here: not re-derived from disk");
        });
      }
    }
    place_done();
  }
}

void DistributedStore::note_acknowledged(const ObjectId& id, const NodeId& node, const std::optional<contract::PutClaim>& claim) {
  std::vector<std::shared_ptr<TicketRecord>> records;
  {
    Lock lock(_shared->mutex);
    for (const auto& [serial, record] : _shared->tickets)
      if (record->id == id) records.push_back(record);
  }
  for (const auto& record : records) {
    {
      Lock lock(record->mutex);
      if (record->claim && record->claim != claim) continue;
    }
    update(record, node, [](ReplicaRecord& replica) {
      if (replica.evidence.state == ReplicaState::pending && replica.awaiting == Awaiting::barrier) return;
      if (replica.evidence.state != ReplicaState::acknowledged) replica.evidence.repaired = true;
      acknowledge(replica);
    });
  }
}

void DistributedStore::note_put_closed(const ObjectId& id, const NodeId& node, const contract::PutClaim& claim, const std::string& why) {
  std::vector<std::shared_ptr<TicketRecord>> records;
  {
    Lock lock(_shared->mutex);
    for (const auto& [serial, record] : _shared->tickets)
      if (record->id == id) records.push_back(record);
  }
  for (const auto& record : records) {
    {
      Lock lock(record->mutex);
      if (record->claim != claim) continue;
    }
    update(record, node, [&](ReplicaRecord& replica) {
      if (replica.evidence.state != ReplicaState::pending || replica.awaiting == Awaiting::barrier) return;
      replica.evidence.state = ReplicaState::refused;
      replica.evidence.why = why;
      replica.awaiting = Awaiting::none;
    });
  }
}

bool DistributedStore::released_here(contract::RetentionClass object_class, const ObjectId& id, const contract::PutClaim& claim) const {
  const auto states = _claims.named_claims(object_class, id);
  return std::any_of(states.begin(), states.end(), [&](const contract::NamedClaimState& state) {
    return state.kind == contract::ClaimKind::put && state.space == claim.space && state.author == claim.author && state.released >= claim.number;
  });
}

void DistributedStore::on_roster(const dannan::RosterChange& change) {
  if (change.kind == dannan::RosterChange::Kind::left) return;
  // A changed record is most often an advert's; one that restarted is told by its incarnation.
  if (change.kind == dannan::RosterChange::Kind::joined) _owed_lanes->back(change.node.id);
  // A node back, or new: what is owed may now be paid.
  if ((_owed && (_owed->size() || _owed->control_size())) || (_claim_debts && !_claim_debts->behind().empty())) wake_owed();
  // A member a durable write found dead is back: its ticket brings it the
  // object.
  std::vector<std::shared_ptr<TicketRecord>> records;
  {
    Lock lock(_shared->mutex);
    for (const auto& [serial, record] : _shared->tickets) records.push_back(record);
  }
  for (const auto& record : records) {
    bool due = false;
    std::optional<contract::PutClaim> claim;
    {
      Lock lock(record->mutex);
      claim = record->claim;
      for (auto& replica : record->replicas)
        if (replica.evidence.node == change.node.id && replica.awaiting == Awaiting::dead && !replica.running) {
          replica.running = true;
          due = true;
        }
    }
    if (due)
      submit([this, id = record->id, node = change.node, claim, record] {
        catch_up(id, node, claim);
        update(record, node.id, [](ReplicaRecord& replica) { replica.running = false; });
      });
  }
}

void DistributedStore::catch_up(const ObjectId& id, const NodeRecord& node, const std::optional<contract::PutClaim>& claim) {
  // The head that closed the number has passed: a claim made there now would wait for the next.
  if (claim && released_here(contract::RetentionClass::data, id, *claim)) {
    note_put_closed(id, node.id, *claim, released_why);
    return;
  }
  ObjectData bytes = read_local(_data, _context.buffers(), id);
  if (!bytes) {
    ReadOptions options;
    options.frame = FrameType::speculative;
    bytes = read_impl(id, options).object;
  }
  if (!bytes) {
    _logger.debug("catch-up found no copy id=" + to_string(id));
    return;
  }
  bool closed = false;
  if (put_on(node, id, bytes->bytes, bytes->classes, FrameType::speculative, std::nullopt, claim, &closed)) note_acknowledged(id, node.id, claim);
  if (closed) note_put_closed(id, node.id, *claim, closed_there_why);
}

// ---- Owed copies -----------------------------------------------------------

void DistributedStore::note_owed(const ObjectId& id, const std::optional<contract::PutClaim>& claim) {
  if (!_owed) return;
  // Recorded only: a member's return or the retry pays it. A pass now would race the write's
  // own calls still in flight and prompt replication with second copies (the maintainer's 1c:
  // drained on a peer's return and by the retry).
  try {
    (void)_owed->owe(id, claim);
  } catch (const std::exception& error) {
    // The write stands; only its record is lost, and repair and prompt replication remain.
    _logger.warn("owed copies: cannot record id=" + to_string(id) + ": " + error.what());
  }
}

void DistributedStore::wake_owed() {
  {
    Lock lock(_owed_mutex);
    _owed_due = true;
  }
  _owed_wake.notify_all();
}

size_t DistributedStore::owed_count() const { return _owed ? _owed->size() : 0; }

std::set<NodeId> DistributedStore::everyone() const {
  // The nodes known first, so a member forgotten between the two readings is in one of them.
  std::set<NodeId> out{_self};
  for (const auto& node : cluster()) out.insert(node.id);
  out.merge(_context.nodes().members());
  return out;
}

std::set<NodeId> DistributedStore::unheard_members(const std::vector<NodeRecord>& known) const {
  auto unheard = _context.nodes().members();
  unheard.erase(_self);
  // One that will hold DATA and has not opened its store is in no set yet: still to be heard from.
  for (const auto& node : known)
    if (!node.adverts.contains(hosting_advert) || node.adverts.contains(extents_advert)) unheard.erase(node.id);
  return unheard;
}

DistributedStore::ClaimedOn DistributedStore::claimed_on(const NodeRecord& target, const ObjectId& id, const contract::PutClaim& claim, bool* silent) {
  if (target.id == _self) {
    switch (claim_put(_data.claim_locks(), _claims, contract::RetentionClass::data, id, claim, _time, _time.now() + _options.control_call)) {
      case PutClaimed::closed:
        return ClaimedOn::closed;
      case PutClaimed::late:
      case PutClaimed::deleting:
        return ClaimedOn::silent;
      case PutClaimed::stands:
        break;
    }
    return _data.reassert_durable(id, std::nullopt) ? ClaimedOn::holds : ClaimedOn::lacks;
  }
  // The barrier's probe with nobody's epoch, which no process can hold: answered from disk, the claim made first.
  // Background work, and a type the control frame refuses.
  message::BarrierRequest probe{DurabilityTicket{}, {id}, claim, _options.control_call};
  const auto outcome = call_and_wait(target, message::object_durability_barrier, message::encode_barrier(probe), FrameType::speculative, _options.control_call);
  if (silent && !outcome.reply) *silent = true;
  if (!outcome.reply || outcome.reply->type != dannan::net::message::ok) return ClaimedOn::silent;
  try {
    const auto answer = message::decode_probe_answer(outcome.reply->payload);
    const bool held = std::any_of(answer.present.begin(), answer.present.end(), [&](const auto& entry) { return entry.first == id; });
    return held ? ClaimedOn::holds : ClaimedOn::lacks;
  } catch (const std::exception& error) {
    _logger.debug("owed copies: probe peer=" + target.host + " error=" + error.what());
    return ClaimedOn::silent;
  }
}

namespace {

// A member heard whose record shows no Dagda. One whose store is not open yet shows it already, and
// answers a store's message with the same refusal.
bool runs_no_store(const NodeRecord& member) { return member.incarnation != NodeId{} && !shows_dagda(member); }

}  // namespace

void DistributedStore::settle_data(OwedPass& pass, size_t debt, const std::set<NodeId>& yes) {
  if (yes.size() < pass.set_size[debt]) return;
  const auto& [id, claim] = pass.data[debt];
  // One reading for both, so a member forgotten meanwhile is in the set or unheard, never neither.
  const auto known = cluster();
  const auto set = replication_set(id, known);
  if (set.size() < _options.replication && !unheard_members(known).empty()) return;
  if (!std::all_of(set.begin(), set.end(), [&](const NodeRecord& member) { return yes.contains(member.id); })) return;
  if (pass.votes.end(debt) && _owed->paid(id, claim, pass.since)) _owed_paid.fetch_add(1, std::memory_order_relaxed);
}

void DistributedStore::settle_control(OwedPass& pass, size_t slice, const std::set<NodeId>& yes) {
  const auto& owed = pass.control[slice];
  const auto all = everyone();
  if (owed.writer) {
    // Claimed on as many as the commit sought, whichever they are.
    const auto sought = owed.debts.front().sought;
    const size_t target = sought == ledger::ControlDebt::every_node ? all.size() : std::min<size_t>(sought, all.size());
    if (static_cast<size_t>(std::count_if(all.begin(), all.end(), [&](const NodeId& node) { return yes.contains(node); })) < target) return;
  } else if (!std::all_of(all.begin(), all.end(), [&](const NodeId& node) { return node == _self || yes.contains(node); })) {
    return;
  }
  if (!pass.votes.end(pass.data.size() + slice)) return;
  for (const auto& debt : owed.debts) (void)_owed->paid_control(debt, pass.since);
}

void DistributedStore::owe_plainly(const ledger::DataDebt& debt) {
  // The object may be one a head names: its copies are owed still, with no claim. Recorded before the
  // claimed debt goes, so a crash between them loses neither.
  (void)_owed->owe(debt.id);
  (void)_owed->paid(debt.id, debt.claim);
}

void DistributedStore::owe_plainly(const std::vector<ledger::ControlDebt>& debts) {
  auto plain = debts;
  for (auto& debt : plain) debt.put.reset();
  (void)_owed->owe_control(plain);
  for (const auto& debt : debts) (void)_owed->paid_control(debt);
}

std::shared_ptr<DistributedStore::OwedPass> DistributedStore::build_owed_pass(std::set<ObjectId>& lost, const std::stop_token& stop) {
  auto pass = std::make_shared<OwedPass>();
  pass->self = _self;
  const auto known = cluster();
  pass->all_heard = unheard_members(known).empty();
  for (const auto& node : _context.nodes().active()) pass->peers.emplace(node.id, node);
  if (!pass->peers.contains(_self)) {
    NodeRecord self;
    self.id = _self;
    pass->peers.emplace(_self, std::move(self));
  }
  if (_owed) {
    // A number a head has closed here is owed to nobody: its copies are, plainly, and are read with the rest.
    for (const auto& debt : _owed->debts()) {
      if (stopping(stop)) return nullptr;
      if (!debt.claim || !released_here(contract::RetentionClass::data, debt.id, *debt.claim)) continue;
      for (const auto& member : replication_set(debt.id, known)) note_put_closed(debt.id, member.id, *debt.claim, released_why);
      owe_plainly(debt);
    }
    std::vector<ledger::ControlDebt> over;
    for (const auto& debt : _owed->owed_control())
      if (debt.put && released_here(contract::RetentionClass::control, debt.id, *debt.put)) over.push_back(debt);
    if (!over.empty()) owe_plainly(over);

    pass->since = _owed->mark();
    pass->data = _owed->debts();
    for (size_t i = 0; i < pass->data.size(); ++i) {
      if (stopping(stop)) return nullptr;
      const auto set = replication_set(pass->data[i].id, known);
      pass->set_size.push_back(set.size());
      for (const auto& member : set)
        if (pass->peers.contains(member.id)) pass->data_of[member.id].push_back(i);
    }

    std::map<std::tuple<ledger::ControlDebt::Kind, std::optional<contract::PutClaim>, contract::RetentionDot, uint32_t, std::vector<uint8_t>>,
             std::vector<ledger::ControlDebt>>
        groups;
    for (auto& debt : _owed->owed_control()) {
      if (stopping(stop)) return nullptr;
      if (!_control.has(debt.id)) {
        lost.insert(debt.id);
        continue;
      }
      auto& group = groups[{debt.kind, debt.put, debt.dot, debt.sought, debt.writer}];
      group.push_back(std::move(debt));
    }
    for (auto& [key, group] : groups) {
      std::optional<message::WritePrincipal> writer;
      if (std::get<0>(key) != ledger::ControlDebt::Kind::offer) {
        try {
          dannan::net::Reader reader(std::get<4>(key));
          writer = message::decode_principal(reader);
          reader.finish();
        } catch (const std::exception& error) {
          _logger.warn("owed copies: a CONTROL claim's writer cannot be read, forgotten: " + std::string(error.what()));
          for (const auto& debt : group) (void)_owed->paid_control(debt);
          continue;
        }
      }
      std::sort(group.begin(), group.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
      for (size_t at = 0; at < group.size(); at += OwedPass::slice_ids) {
        OwedPass::Slice slice;
        slice.put = std::get<1>(key);
        slice.writer = writer;
        for (size_t i = at; i < std::min(group.size(), at + OwedPass::slice_ids); ++i) {
          slice.ids.push_back(group[i].id);
          slice.debts.push_back(std::move(group[i]));
        }
        pass->control.push_back(std::move(slice));
      }
    }
    // The order a lane goes round in, whatever has been paid between two passes.
    std::sort(pass->control.begin(), pass->control.end(), [](const auto& a, const auto& b) { return a.debts.front() < b.debts.front(); });
  }
  pass->votes.reset(pass->data.size() + pass->control.size());
  // What is owed to nobody any more has no lane to say so.
  for (size_t i = 0; i < pass->data.size(); ++i)
    if (!pass->set_size[i]) settle_data(*pass, i, {});
  for (size_t i = 0; i < pass->control.size(); ++i)
    if (!pass->control[i].writer) settle_control(*pass, i, {});
  mark_walks(*pass);
  return pass;
}

void DistributedStore::mark_walks(OwedPass& pass) {
  if (!_claim_debts) return;
  auto known = everyone();
  known.erase(_self);
  if (!known.empty()) (void)_claim_debts->begin({known.begin(), known.end()});
  _members_seen.insert(known.begin(), known.end());
  // Marked, and holding no claim by object back: a member that runs no store, which holds no copy, and
  // one unknown since the start, which would hold them for good if it never returns.
  for (const auto& node : _context.nodes().roster())
    if (runs_no_store(node)) pass.apart.insert(node.id);
  for (const auto& member : _claim_debts->behind()) {
    // Seen and gone is retired. One not seen since the start may be a join that a crash lost.
    if (!known.contains(member)) {
      if (!_members_seen.contains(member))
        pass.apart.insert(member);
      else
        (void)_claim_debts->retired(member);
    } else if (pass.peers.contains(member) && !pass.apart.contains(member)) {
      pass.behind.insert(member);
    }
  }
  (void)_claim_debts->drop_covered(pass.apart);
}

bool DistributedStore::stopping(const std::stop_token& stop) const { return stop.stop_requested() || _stopping.load(std::memory_order_acquire); }

void DistributedStore::owed_lane(const std::stop_token& stop, const NodeId& peer, std::shared_ptr<OwedPass> pass, std::vector<PlacedCopy> placed) {
  // Stopped, it still takes what it was given, asking nothing: the copies that landed unmarked are marked.
  while (pass || !placed.empty()) {
    if (!placed.empty()) claim_placed_on(stop, peer, placed);
    std::optional<NodeId> quiet;
    if (pass) quiet = pay_pass(stop, peer, *pass);
    auto next = _owed_lanes->done(peer, quiet);
    pass = std::move(next.pass);
    placed = std::move(next.placed);
  }
}

std::optional<NodeId> DistributedStore::pay_pass(const std::stop_token& stop, const NodeId& peer, OwedPass& pass) {
  // Each section ends on its own silence: what one question is not answered for keeps nothing after it waiting.
  bool silent = false;
  const auto section = [&](const char* what, const std::function<bool()>& run) {
    if (stopping(stop)) return;
    try {
      if (!run()) silent = true;
    } catch (const std::exception& error) {
      _logger.debug(std::string("owed copies: ") + what + " peer=" + dannan::identity::to_string(peer) + " error=" + error.what());
    }
  };
  const auto& target = pass.peers.at(peer);
  section("CONTROL", [&] { return pay_control(stop, target, pass); });
  section("DATA", [&] { return pay_data(stop, target, pass); });
  if (pass.behind.contains(peer))
    section("claims", [&] {
      walk_claims(stop, target, pass.apart);
      return true;
    });
  return silent ? std::optional(target.incarnation) : std::nullopt;
}

bool DistributedStore::pay_control(const std::stop_token& stop, const NodeRecord& target, OwedPass& pass) {
  const auto& slices = pass.control;
  if (slices.empty()) return true;
  size_t from = 0;
  if (const auto after = _owed_lanes->control_after(target.id))
    from = static_cast<size_t>(std::upper_bound(slices.begin(), slices.end(), *after, [](const auto& a, const auto& b) { return a < b.debts.front(); }) -
                               slices.begin());
  for (size_t n = 0; n < slices.size(); ++n) {
    if (stopping(stop)) return true;
    const size_t at = (from + n) % slices.size();
    const auto& slice = slices[at];
    const size_t debt = pass.data.size() + at;
    if (pass.votes.over(debt) || (target.id == _self && !slice.writer)) continue;
    bool silent = false;
    ControlOffer sent;
    // A claim goes first and the object only where it is lacked, both in one message: offered on its own, an
    // object a delete had removed there would come back.
    const bool yes = slice.writer ? pay_control_claim(target, slice.ids, slice.debts.front().dot, *slice.writer, silent)
                                  : offer_control_on(target, slice.ids, FrameType::speculative, sent, {}, slice.put, &silent);
    if (sent.put_closed) {
      if (pass.votes.end(debt)) {
        owe_plainly(slice.debts);
        wake_owed();
      }
      continue;
    }
    if (silent) {
      _owed_lanes->control_unanswered(target.id, slice.debts.front());
      return false;
    }
    if (yes) settle_control(pass, at, pass.votes.add(debt, target.id));
  }
  return true;
}

bool DistributedStore::pay_control_claim(const NodeRecord& target, const std::vector<ObjectId>& ids, const contract::RetentionDot& dot,
                                         const message::WritePrincipal& writer, bool& silent) {
  const auto ends = _time.now() + claim_bound();
  const std::function<std::chrono::milliseconds()> remaining = [&] {
    return std::max(std::chrono::milliseconds(0), std::chrono::duration_cast<std::chrono::milliseconds>(ends - _time.now()));
  };
  std::vector<message::RepeatedClaim> claims{{std::nullopt, dot, ids}};
  std::optional<std::vector<message::Repeated>> answers;
  if (target.id == _self) {
    if (const auto refusal = scope_refusal(writer)) {
      _logger.debug("claims owed: local claim refused " + *refusal);
      return false;
    }
    const message::RepeatRequest request{contract::RetentionClass::control, claim_bound(), std::move(claims), std::nullopt, std::nullopt, std::nullopt};
    const RepeatHere here({_data, _control, _claims, _ledger, _deletes.records}, _space_heads, request, _logger);
    const auto slot = admit_control();
    if (!slot) return false;
    auto made = here.make([&] { return remaining().count() <= 0; });
    if (made.end == RepeatHere::End::done) answers = std::move(made.answers);
  } else {
    answers = repeat_on(target, contract::RetentionClass::control, std::move(claims), remaining, nullptr, &writer, &silent);
  }
  if (!answers) return false;
  std::vector<ObjectId> lacking;
  for (size_t i = 0; i < ids.size(); ++i) {
    if ((*answers)[i] == message::Repeated::unchecked) return false;
    if ((*answers)[i] == message::Repeated::absent) lacking.push_back(ids[i]);
  }
  if (lacking.empty()) return true;
  return target.id != _self && send_control_claimed(target, std::nullopt, dot, lacking, remaining, writer);
}

bool DistributedStore::pay_data(const std::stop_token& stop, const NodeRecord& target, OwedPass& pass) {
  const auto found = pass.data_of.find(target.id);
  if (found == pass.data_of.end()) return true;
  const auto& mine = found->second;
  size_t from = 0;
  if (const auto after = _owed_lanes->data_after(target.id))
    from = static_cast<size_t>(std::upper_bound(mine.begin(), mine.end(), *after, [&](const auto& a, size_t b) { return a < pass.data[b]; }) - mine.begin());
  for (size_t n = 0; n < mine.size(); ++n) {
    if (stopping(stop)) return true;
    const size_t at = mine[(from + n) % mine.size()];
    if (pass.votes.over(at)) continue;
    bool silent = false;
    try {
      if (pay_copy(stop, target, pass, at, silent)) settle_data(pass, at, pass.votes.add(at, target.id));
    } catch (const std::exception& error) {
      _logger.debug("owed copies id=" + to_string(pass.data[at].id) + " error=" + error.what());
    }
    if (silent) {
      _owed_lanes->data_unanswered(target.id, pass.data[at]);
      return false;
    }
  }
  return true;
}

bool DistributedStore::pay_copy(const std::stop_token& stop, const NodeRecord& target, OwedPass& pass, size_t debt, bool& silent) {
  const auto& [id, claim] = pass.data[debt];
  // The claim is owed to nobody: the copies are, plainly, by the next pass. The other members are asked
  // still, since each has its own answer for a ticket of that claim.
  const auto close = [&](const std::string& why) {
    note_put_closed(id, target.id, *claim, why);
    if (pass.votes.close(debt)) {
      owe_plainly(pass.data[debt]);
      wake_owed();
    }
    return false;
  };
  if (claim && released_here(contract::RetentionClass::data, id, *claim)) return close(released_why);
  // No answer is not "lacks it": the copy stays owed, and is asked about again.
  std::optional<bool> held;
  if (claim) {
    const auto said = claimed_on(target, id, *claim, &silent);
    if (said == ClaimedOn::closed) return close(closed_there_why);
    if (said != ClaimedOn::silent) held = said == ClaimedOn::holds;
  } else {
    held = has_on(target, id, _options.control_call, &silent);
  }
  if (!held) return false;
  if (*held) {
    // Under the claim, and durably: what a ticket of that claim waits for.
    if (claim) note_acknowledged(id, target.id, claim);
    return true;
  }
  if (!_owed_lanes->take_body(stop)) return false;
  struct Body {
    OwedLanes& lanes;
    ~Body() { lanes.give_body(); }
  } body{*_owed_lanes};
  ObjectData data = read_local(_data, _context.buffers(), id);
  if (!data) {
    ReadOptions options;
    options.frame = FrameType::speculative;
    const auto read = read_impl(id, options);
    // Gone everywhere: deleted, nothing left to copy.
    if (read.answer == FetchAnswer::not_found && pass.all_heard && unheard_members(cluster()).empty() && pass.votes.end(debt) &&
        _owed->paid(id, claim, pass.since))
      _owed_paid.fetch_add(1, std::memory_order_relaxed);
    data = read.object;
  }
  if (!data) return false;
  // This node's own claim was made above, before its copy.
  if (claim && target.id != _self) {
    bool refused_closed = false;
    if (!put_on(target, id, data->bytes, data->classes, FrameType::speculative, std::nullopt, claim, &refused_closed))
      return refused_closed ? close(closed_there_why) : false;
  } else {
    const auto copied = copy_on(target, id, data->bytes, data->classes, FrameType::speculative);
    // Every claim here has ended there, so that member is owed no copy.
    if (copied == Copied::over) return true;
    if (copied == Copied::not_taken) return false;
  }
  _owed_copies.fetch_add(1, std::memory_order_relaxed);
  note_acknowledged(id, target.id, claim);
  return true;
}

void DistributedStore::owed_loop(std::stop_token stop) {
  auto next_pass = _time.now();
  // A pass over many debts is dear to read: passes made due by an event leave it most of the time free.
  auto rested = next_pass;
  while (!stop.stop_requested()) {
    bool all = false;
    bool pass = false;
    {
      Lock lock(_owed_mutex);
      // Woken by a node's return, a debt owed again or the retry's time; the node's clock is checked
      // at least each second, as prompt replication's is.
      const auto due = [&]() DANNAN_REQUIRES(_owed_mutex) { return _time.now() >= (_owed_due ? std::min(rested, next_pass) : next_pass); };
      while (!stop.stop_requested() && _placed.empty() && _placed_missed.empty() && !due()) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>((_owed_due ? std::min(rested, next_pass) : next_pass) - _time.now());
        const bool was_due = _owed_due;
        _owed_wake.wait_for(lock.native(), stop, std::clamp(left, std::chrono::milliseconds(1), std::chrono::milliseconds(1000)),
                            [&]() DANNAN_REQUIRES(_owed_mutex) { return _owed_due != was_due || !_placed.empty() || !_placed_missed.empty(); });
      }
      if (stop.stop_requested()) return;
      pass = due();
      all = _time.now() >= next_pass;
      if (pass) _owed_due = false;
    }
    claim_placed();
    // Copies landing bring no pass forward: a pass clears the marks of those that are owed nothing more,
    // and a long repair would have a mark written and cleared for each copy.
    if (!pass) continue;
    const auto began = _time.now();
    // Its own time only: passes between them do not put it off.
    if (all) next_pass = began + _options.owed_retry;
    std::set<ObjectId> lost;
    try {
      const auto built = build_owed_pass(lost, stop);
      if (!built || stopping(stop)) return;
      _owed_lanes->give(built, all, [this](std::stop_token lane, NodeId peer, OwedLanes::Work given) {
        _context.threads().once("dagda.owed-lane", [&] { owed_lane(lane, peer, std::move(given.pass), std::move(given.placed)); });
      });
    } catch (const std::exception& error) {
      _logger.warn("owed copies: the pass stopped: " + std::string(error.what()));
    }
    const auto ended = _time.now();
    rested = ended + 10 * (ended - began);
    if (!lost.empty()) recover_lost_control(lost, stop);
  }
}

// ---- Claims owed to the members ---------------------------------------------

uint64_t DistributedStore::owe_claims(const contract::RetentionDot& dot, const std::vector<ObjectId>& elsewhere) {
  if (!_claim_debts) return 0;
  auto members = everyone();
  members.erase(_self);
  std::vector<ledger::ElsewhereClaim> claims;
  claims.reserve(elsewhere.size());
  for (const auto& id : elsewhere) claims.push_back({contract::RetentionClass::data, id, dot});
  return _claim_debts->owe({members.begin(), members.end()}, claims);
}

uint64_t DistributedStore::owe_placed(const NodeId& peer, contract::RetentionClass object_class, const ObjectId& id) {
  if (!_claim_debts) return 0;
  try {
    return _claims.retained(object_class, id) ? _claim_debts->owe({peer}) : 0;
  } catch (const std::exception& error) {
    // The copy goes all the same. Once it lands the mark is tried again.
    _logger.warn("claims owed: cannot mark peer=" + dannan::identity::to_string(peer) + " before a copy id=" + to_string(id) + ": " + error.what());
    return 0;
  }
}

DistributedStore::CopyMessage DistributedStore::copy_message(const NodeId& peer, contract::RetentionClass object_class, const ObjectId& id,
                                                             std::span<const uint8_t> data, std::chrono::milliseconds within,
                                                             const ledger::PutClasses& classes) {
  const bool is_data = object_class == contract::RetentionClass::data;
  CopyMessage out;
  out.sent = {peer, object_class, id, owe_placed(peer, object_class, id), {}};
  std::vector<message::RepeatedClaim> claims;
  for (const auto& [origin, sequence] : _claims.claims(object_class, id).adds) {
    // Any past the message's bound are made by the lane once the copy is there.
    if (claims.size() == most_claims_with_a_copy) break;
    claims.push_back({std::nullopt, {origin, sequence}, {id}});
    out.sent.claims.push_back({origin, sequence});
  }
  auto into = is_data ? _context.buffers()->take(data.size() + message::object_overhead + claims.size() * message::repeat_claim_overhead) : Bytes{};
  if (claims.empty()) {
    out.type = is_data ? message::put_object : message::put_control_object;
    out.payload = message::encode_object(id, data, std::nullopt, std::move(into), classes);
    return out;
  }
  message::RepeatRequest request;
  request.object_class = object_class;
  request.time_left = within;
  request.claims = std::move(claims);
  request.data = data;
  request.principal = writer_of(std::nullopt, {});
  if (is_data) request.classes = classes;
  out.type = is_data ? message::repeat_object : message::repeat_claims;
  out.payload = message::encode_repeat(request, std::move(into));
  return out;
}

DistributedStore::Copied DistributedStore::note_placed(const CopySent& sent, const CallOutcome& outcome) {
  using message::Repeated;
  if (sent.claims.empty()) {
    note_placed(sent.peer, sent.object_class, sent.id, sent.ticket, outcome);
    return outcome.reply && outcome.reply->type == dannan::net::message::ok ? Copied::held : Copied::not_taken;
  }
  auto copied = Copied::not_taken;
  // Refused by name, by a busy peer or a full one: nothing is there to claim. One that ran out of time part way
  // may have the copy.
  auto answer = outcome.reply && !refused_as(outcome, "too_late") ? PlacedCopy::Answer::refused : PlacedCopy::Answer::none;
  std::vector<contract::RetentionDot> made;
  if (outcome.reply && outcome.reply->type == message::repeat_reply) {
    try {
      const auto answers = message::decode_repeated(outcome.reply->payload, sent.claims.size());
      bool owed = false;
      for (size_t i = 0; i < answers.size(); ++i) {
        if (answers[i] == Repeated::stands) answer = PlacedCopy::Answer::landed;
        if (answers[i] == Repeated::stands || answers[i] == Repeated::over)
          made.push_back(sent.claims[i]);
        else
          owed = true;
      }
      if (answer == PlacedCopy::Answer::landed)
        copied = Copied::held;
      else if (owed)
        answer = PlacedCopy::Answer::none;
      else
        copied = Copied::over;
    } catch (const std::exception& error) {
      _logger.debug("copy with its claims peer=" + dannan::identity::to_string(sent.peer) + " id=" + to_string(sent.id) + " error=" + error.what());
      answer = PlacedCopy::Answer::none;
    }
  }
  settle_placed({sent.peer, sent.object_class, sent.id, sent.ticket, answer, std::move(made)});
  return copied;
}

void DistributedStore::note_placed(const NodeId& peer, contract::RetentionClass object_class, const ObjectId& id, uint64_t ticket, const CallOutcome& outcome) {
  const bool landed = outcome.reply && outcome.reply->type == dannan::net::message::ok;
  // Any other answer is a copy not taken, by a busy peer or a full one: nothing is there to claim.
  const auto answer = landed ? PlacedCopy::Answer::landed : outcome.reply ? PlacedCopy::Answer::refused : PlacedCopy::Answer::none;
  settle_placed({peer, object_class, id, ticket, answer, {}});
}

void DistributedStore::settle_placed(PlacedCopy copy) {
  if (!_claim_debts || (copy.answer == PlacedCopy::Answer::refused && !copy.ticket)) return;
  const auto peer = copy.peer;
  const auto ticket = copy.ticket;
  bool kept = false;
  {
    Lock lock(_owed_mutex);
    kept = _placed.size() < _options.placed_claims;
    if (kept)
      _placed.push_back(std::move(copy));
    else if (!ticket)
      _placed_missed.insert(peer);
  }
  if (!kept && ticket) _claim_debts->failed(peer, ticket);
  _owed_wake.notify_all();
}

void DistributedStore::claim_placed() {
  std::vector<PlacedCopy> placed;
  std::set<NodeId> missed;
  {
    Lock lock(_owed_mutex);
    placed.swap(_placed);
    missed.swap(_placed_missed);
  }
  if (placed.empty() && missed.empty()) return;
  std::map<NodeId, std::vector<PlacedCopy>> by_peer;
  for (const auto& copy : placed) {
    if (copy.answer == PlacedCopy::Answer::refused)
      _claim_debts->landed(copy.peer, copy.ticket);
    else if (copy.answer == PlacedCopy::Answer::landed)
      by_peer[copy.peer].push_back(copy);
    else if (copy.ticket)
      _claim_debts->failed(copy.peer, copy.ticket);
    else if (_claims.retained(copy.object_class, copy.id))
      missed.insert(copy.peer);
  }
  for (auto& [peer, copies] : by_peer) {
    try {
      _owed_lanes->give_placed(peer, copies, _options.placed_claims, [this](std::stop_token lane, NodeId on, OwedLanes::Work given) {
        _context.threads().once("dagda.owed-lane", [&] { owed_lane(lane, on, std::move(given.pass), std::move(given.placed)); });
      });
    } catch (const std::exception& error) {
      _logger.warn("claims owed: no lane for peer=" + dannan::identity::to_string(peer) + ": " + error.what());
    }
    // Past the lane's bound: the member is walked for every claim it lacks instead.
    for (const auto& copy : copies)
      if (copy.ticket)
        _claim_debts->failed(peer, copy.ticket);
      else if (_claims.retained(copy.object_class, copy.id))
        missed.insert(peer);
  }
  for (const auto& peer : missed) {
    try {
      _claim_debts->failed(peer, _claim_debts->owe({peer}));
    } catch (const std::exception& error) {
      _logger.warn("claims owed: cannot mark peer=" + dannan::identity::to_string(peer) + ": " + error.what());
    }
  }
}

void DistributedStore::claim_placed_on(const std::stop_token& stop, const NodeId& peer, std::vector<PlacedCopy>& placed) {
  std::map<contract::RetentionClass, std::vector<PlacedCopy>> by_class;
  for (const auto& copy : placed) by_class[copy.object_class].push_back(copy);
  placed.clear();
  std::optional<NodeRecord> target;
  for (const auto& node : _context.nodes().active())
    if (node.id == peer) target = node;
  // One step not made, and the rest are left to the walk unasked.
  bool made = target.has_value();
  for (auto& [object_class, copies] : by_class) {
    std::sort(copies.begin(), copies.end(), [](const PlacedCopy& a, const PlacedCopy& b) { return a.id < b.id; });
    for (size_t at = 0; at < copies.size();) {
      const size_t first = at;
      std::vector<ObjectId> ids;
      ClaimsByDot by_dot;
      bool unmarked = false;
      for (; at < copies.size() && ids.size() < std::max<size_t>(1, _options.retain_batch) && by_dot.size() < most_dots_a_step; ++at) {
        // Read now: a commit may have named it since the copy was sent.
        // One made with the copy, or over there, needs no second message.
        auto adds = _claims.claims(object_class, copies[at].id).adds;
        for (const auto& dot : copies[at].made) {
          const auto found = adds.find(dot.origin);
          if (found != adds.end() && found->second == dot.sequence) adds.erase(found);
        }
        if (adds.empty()) continue;
        unmarked = unmarked || !copies[at].ticket;
        if (!ids.empty() && ids.back() == copies[at].id) continue;
        ids.push_back(copies[at].id);
        for (const auto& [origin, sequence] : adds) by_dot[{origin, sequence}].push_back(copies[at].id);
      }
      uint64_t late = 0;
      try {
        if (unmarked) late = _claim_debts->owe({peer});
        made = made && !stopping(stop);
        if (made && !ids.empty()) made = claim_step(*target, object_class, by_dot);
      } catch (const std::exception& error) {
        _logger.warn("claims owed: copies placed on peer=" + dannan::identity::to_string(peer) + ": " + error.what());
        made = false;
      }
      const auto settle = [&](uint64_t ticket) {
        if (!ticket) return;
        if (made || ids.empty())
          _claim_debts->landed(peer, ticket);
        else
          _claim_debts->failed(peer, ticket);
      };
      for (size_t i = first; i < at; ++i) settle(copies[i].ticket);
      settle(late);
    }
  }
}

void DistributedStore::leave_claims_to_walk(uint64_t ticket) noexcept {
  if (_claim_debts && ticket) _claim_debts->failed(ticket);
}

struct DistributedStore::MemberClaims {
  bool settled = true;
  std::vector<ObjectId> standing;
  std::vector<ObjectId> lacking;
};

DistributedStore::MemberClaims DistributedStore::claim_on_member(const NodeRecord& target, const contract::SpaceId& space, const contract::RetentionDot& dot,
                                                                 const std::vector<ObjectId>& data, const std::vector<ObjectId>& control,
                                                                 const std::function<std::chrono::milliseconds()>& remaining) {
  MemberClaims out;
  if (_options.claim_repeat_trace)
    for (const auto* ids : {&control, &data})
      for (const auto& id : *ids) _options.claim_repeat_trace(target.id, id);
  std::vector<ObjectId> control_lacking;
  const auto ask = [&](contract::RetentionClass object_class, const std::vector<ObjectId>& ids, std::vector<ObjectId>& lacking) {
    for (size_t at = 0; at < ids.size(); at += message::max_repeat_batch) {
      const auto from = ids.begin() + static_cast<std::ptrdiff_t>(at);
      const auto count = std::min<size_t>(ids.size() - at, message::max_repeat_batch);
      std::vector<message::RepeatedClaim> claims;
      claims.push_back({space, dot, {from, from + static_cast<std::ptrdiff_t>(count)}});
      const auto answers = repeat_on(target, object_class, std::move(claims), remaining);
      if (!answers) {
        out.settled = false;
        return;
      }
      for (size_t i = 0; i < count; ++i) switch ((*answers)[i]) {
          case message::Repeated::stands:
            if (object_class == contract::RetentionClass::data) out.standing.push_back(ids[at + i]);
            break;
          case message::Repeated::over:
            break;
          case message::Repeated::absent:
            lacking.push_back(ids[at + i]);
            break;
          case message::Repeated::unchecked:
            out.settled = false;
            break;
        }
    }
  };
  ask(contract::RetentionClass::control, control, control_lacking);
  ask(contract::RetentionClass::data, data, out.lacking);
  if (!control_lacking.empty() && !send_control_claimed(target, space, dot, control_lacking, remaining, writer_of({}, {}))) out.settled = false;
  return out;
}

bool DistributedStore::send_control_claimed(const NodeRecord& target, const std::optional<contract::SpaceId>& space, const contract::RetentionDot& dot,
                                            const std::vector<ObjectId>& lacking, const std::function<std::chrono::milliseconds()>& remaining,
                                            const message::WritePrincipal& writer) {
  // Pipelined as an offer's puts are. A window at a time, so each message says the time left when it goes.
  const size_t window = std::max<size_t>(1, std::min(dannan::net::max_pending_replies, dannan::net::max_outbound_messages) / 4);
  bool settled = true;
  for (size_t at = 0; at < lacking.size(); at += window) {
    const auto bound = std::min(_options.metadata_call, remaining());
    if (bound.count() <= 0) return false;
    std::vector<Request> requests;
    std::vector<size_t> sizes;
    for (size_t i = at; i < std::min(lacking.size(), at + window); ++i) {
      const auto bytes = _control.get(lacking[i]);
      if (!bytes) {
        settled = false;
        continue;
      }
      message::RepeatRequest request{contract::RetentionClass::control, bound, {{space, dot, {lacking[i]}}}, *bytes, writer, std::nullopt};
      sizes.push_back(bytes->size());
      requests.push_back({target, message::repeat_claims, message::encode_repeat(request), FrameType::control});
    }
    if (requests.empty()) continue;
    const auto started = _time.now();
    const auto outcomes = call_all(_context.routes(), _executor, std::move(requests), window, bound, {}, &_calls, remaining);
    uint64_t sent = 0;
    for (size_t i = 0; i < outcomes.size(); ++i) {
      std::optional<message::Repeated> answer;
      try {
        if (outcomes[i].reply && outcomes[i].reply->type == message::repeat_reply) answer = message::decode_repeated(outcomes[i].reply->payload, 1).front();
      } catch (const std::exception& error) {
        _logger.debug("claims owed: CONTROL copy peer=" + target.host + " error=" + error.what());
      }
      if (!answer) _logger.debug("claims owed: CONTROL copy peer=" + target.host + " error=" + outcome_text(outcomes[i]));
      if (answer == message::Repeated::stands) sent += sizes[i];
      if (answer != message::Repeated::stands && answer != message::Repeated::over) settled = false;
    }
    if (sent) note_network(sent, _time.now() - started);
  }
  return settled;
}

std::optional<message::Repeated> DistributedStore::repeat_here(const message::RepeatedClaim& claim, const std::function<std::chrono::milliseconds()>& remaining,
                                                               const ObjectData& object) {
  if (const auto refusal = scope_refusal(writer_of(std::nullopt, {}))) {
    _logger.debug("claims owed: local copy refused " + *refusal);
    return std::nullopt;
  }
  const auto within = remaining();
  if (within.count() <= 0) return std::nullopt;
  const message::RepeatRequest request{contract::RetentionClass::data, within, {claim}, object->bytes, std::nullopt, object->classes};
  // Before the admission: it reads the heads, perhaps from the device.
  const RepeatHere here({_data, _control, _claims, _ledger, _deletes.records}, _space_heads, request, _logger);
  RepeatHere::Outcome made;
  {
    const auto admitted = admit_data(FrameType::speculative, object->bytes.size(), within);
    if (!admitted) return std::nullopt;
    made = here.make([&] { return remaining().count() <= 0; });
  }
  if (made.stored) _context.events().notify(_storage_event);
  if (made.end != RepeatHere::End::done) return std::nullopt;
  return made.answers.front();
}

void DistributedStore::claim_on_members(const contract::SpaceId& space, const contract::RetentionDot& dot, const std::vector<ObjectId>& data,
                                        const std::vector<ObjectId>& control, uint64_t ticket) {
  std::vector<NodeRecord> peers;
  for (const auto& node : _context.nodes().active())
    if (node.id != _self && !runs_no_store(node)) peers.push_back(node);
  const auto ends = _time.now() + claim_bound();
  const std::function<std::chrono::milliseconds()> remaining = [&] {
    return std::max(std::chrono::milliseconds(0), std::chrono::duration_cast<std::chrono::milliseconds>(ends - _time.now()));
  };
  std::map<NodeId, MemberClaims> answered;
  {
    std::vector<std::future<MemberClaims>> running;
    running.reserve(peers.size());
    for (const auto& peer : peers)
      running.push_back(std::async(std::launch::async, [&, &target = peer] {
        try {
          return claim_on_member(target, space, dot, data, control, remaining);
        } catch (const std::exception& error) {
          _logger.debug("claims owed: peer=" + target.host + " error=" + error.what());
          return MemberClaims{.settled = false, .standing = {}, .lacking = {}};
        }
      }));
    for (size_t p = 0; p < peers.size(); ++p) answered.emplace(peers[p].id, running[p].get());
  }
  // On fewer nodes than a write must reach: placed again, and only where a member said it lacks the object.
  // One that said the claim is over has let it go, and one that could not tell may have.
  std::map<ObjectId, size_t> holders;
  std::map<ObjectId, std::set<NodeId>> lacking;
  for (const auto& id : data) {
    holders[id] = _data.has(id) ? 1 : 0;
    if (!holders[id]) lacking[id].insert(_self);
  }
  for (const auto& [member, said] : answered) {
    for (const auto& id : said.standing) ++holders[id];
    for (const auto& id : said.lacking) lacking[id].insert(member);
  }
  const auto wanted = std::max<size_t>(1, _options.write_copies);
  for (auto& [id, count] : holders) {
    const auto& on = lacking[id];
    if (count >= wanted || on.empty()) continue;
    try {
      ReadOptions options;
      options.frame = FrameType::speculative;
      options.deadline = remaining() / 2;
      const ObjectData object = options.deadline.count() > 0 ? read_impl(id, options).object : ObjectData{};
      for (const auto& target : ranked(id)) {
        if (count >= wanted) break;
        if (!on.contains(target.id)) continue;
        const message::RepeatedClaim claim{space, dot, {id}};
        std::optional<message::Repeated> answer;
        if (object && target.id == _self) {
          answer = repeat_here(claim, remaining, object);
        } else if (object) {
          const auto answers = repeat_on(target, contract::RetentionClass::data, {claim}, remaining, &object);
          if (answers) answer = answers->front();
        }
        if (answer == message::Repeated::stands) ++count;
        const bool settled = answer == message::Repeated::stands || answer == message::Repeated::over;
        if (!settled && target.id != _self) answered.at(target.id).settled = false;
      }
    } catch (const std::exception& error) {
      for (const auto& member : on)
        if (member != _self) answered.at(member).settled = false;
      _logger.debug("claims owed: placing id=" + to_string(id) + " error=" + error.what());
    }
  }
  if (!_claim_debts || !ticket) return;
  for (const auto& [member, said] : answered)
    if (said.settled) _claim_debts->landed(member, ticket);
  _claim_debts->failed(ticket);
}

void DistributedStore::walk_claims(const std::stop_token& stop, const NodeRecord& member, const std::set<NodeId>& apart) {
  const auto ends = _time.now() + _options.owed_retry;
  while (!stopping(stop) && _time.now() < ends) {
    auto cursor = _claim_debts->next(member.id);
    if (!cursor) return;
    bool done = false;
    if (!walk_step(member, *cursor, done)) return;
    if (!done) {
      _claim_debts->advanced(member.id, *cursor);
      continue;
    }
    _claim_debts->finished(member.id);
    _logger.info("claims owed: every claim made here is made on " + member.host);
    (void)_claim_debts->drop_covered(apart);
    return;
  }
}

DistributedStore::ClaimsOwed DistributedStore::claims_owed() const {
  ClaimsOwed out;
  if (!_claim_debts) return out;
  const auto known = everyone();
  std::set<NodeId> without_store;
  for (const auto& node : _context.nodes().roster())
    if (runs_no_store(node)) without_store.insert(node.id);
  for (const auto& member : _claim_debts->lacking())
    (!known.contains(member) ? out.unknown : without_store.contains(member) ? out.no_store : out.behind).push_back(member);
  out.elsewhere = _claim_debts->elsewhere_size();
  out.elsewhere_bound = _claim_debts->elsewhere_bound();
  return out;
}

bool DistributedStore::claim_step(const NodeRecord& target, contract::RetentionClass object_class, const ClaimsByDot& by_dot) {
  const auto ends = _time.now() + claim_bound();
  const std::function<std::chrono::milliseconds()> remaining = [&] {
    return std::max(std::chrono::milliseconds(0), std::chrono::duration_cast<std::chrono::milliseconds>(ends - _time.now()));
  };
  // The member says itself what it holds, so nothing is asked first. A claim on what it lacks is not owed it:
  // the claim comes with the copy, whoever brings that.
  std::vector<message::RepeatedClaim> claims;
  size_t count = 0;
  const auto send = [&] {
    const auto answers = repeat_on(target, object_class, std::exchange(claims, {}), remaining);
    count = 0;
    return answers && std::none_of(answers->begin(), answers->end(), [](message::Repeated answer) { return answer == message::Repeated::unchecked; });
  };
  bool made = true;
  for (const auto& [dot, claimed] : by_dot)
    for (size_t at = 0; at < claimed.size();) {
      const auto part = std::min(claimed.size() - at, message::max_repeat_batch - count);
      const auto from = claimed.begin() + static_cast<std::ptrdiff_t>(at);
      claims.push_back({std::nullopt, dot, {from, from + static_cast<std::ptrdiff_t>(part)}});
      at += part;
      count += part;
      if (count == message::max_repeat_batch) made = send() && made;
    }
  if (!claims.empty()) made = send() && made;
  return made;
}

std::optional<std::vector<message::Repeated>> DistributedStore::repeat_on(const NodeRecord& target, contract::RetentionClass object_class,
                                                                          std::vector<message::RepeatedClaim> claims,
                                                                          const std::function<std::chrono::milliseconds()>& remaining, const ObjectData* object,
                                                                          const message::WritePrincipal* writer, bool* silent) {
  size_t expected = 0;
  for (const auto& claim : claims) expected += claim.ids.size();
  const bool data = object && object_class == contract::RetentionClass::data;
  const auto bound = std::min(object ? _options.object_transfer_call : _options.control_call, remaining());
  if (bound.count() <= 0) return std::nullopt;
  message::RepeatRequest request{object_class, bound, std::move(claims), std::nullopt, writer ? *writer : writer_of({}, {}), std::nullopt};
  if (object) request.data = (*object)->bytes;
  if (data) request.classes = (*object)->classes;
  const auto outcome = call_and_wait(target, data ? message::repeat_object : message::repeat_claims, message::encode_repeat(request),
                                     data ? FrameType::speculative : FrameType::control, bound);
  if (silent && !outcome.reply) *silent = true;
  if (!outcome.reply || outcome.reply->type != message::repeat_reply) {
    _logger.debug("claims owed: repeat peer=" + target.host + " claims=" + std::to_string(expected) + " error=" + outcome_text(outcome));
    return std::nullopt;
  }
  try {
    return message::decode_repeated(outcome.reply->payload, expected);
  } catch (const std::exception& error) {
    _logger.debug("claims owed: repeat peer=" + target.host + " error=" + error.what());
    return std::nullopt;
  }
}

bool DistributedStore::record_claims(const ClaimsByDot& by_dot) {
  if (by_dot.empty()) return true;
  std::vector<ObjectId> ids;
  for (const auto& [dot, claimed] : by_dot) ids.insert(ids.end(), claimed.begin(), claimed.end());
  const auto slot = admit_control();
  if (!slot) return false;
  try {
    const auto guard = _data.claim_locks().lock(ids);
    _claims.retain_dots(contract::RetentionClass::data, by_dot);
    return true;
  } catch (const std::exception& error) {
    _logger.warn(std::string("claims of a fetched copy not recorded: ") + error.what());
    return false;
  }
}

size_t DistributedStore::adopt_claims(const NodeRecord& source, std::span<const ObjectId> ids, std::chrono::milliseconds within) {
  const auto ends = _time.now() + within;
  size_t adopted = 0;
  while (adopted < ids.size()) {
    const auto bound = std::min(_options.control_call, std::chrono::duration_cast<std::chrono::milliseconds>(ends - _time.now()));
    if (bound.count() <= 0) break;
    const auto asked = ids.subspan(adopted, std::min<size_t>(ids.size() - adopted, message::max_fetch_batch));
    const auto outcome = call_and_wait(source, message::object_claims, message::encode_ids(asked), FrameType::loader, bound, control_call_watch());
    if (!outcome.reply || outcome.reply->type != message::object_claims_reply) {
      _logger.debug("claims of fetched copies: peer=" + source.host + " error=" + outcome_text(outcome));
      break;
    }
    ClaimsByDot by_dot;
    size_t answered = 0;
    try {
      const auto claims = message::decode_claims(outcome.reply->payload, asked.size());
      answered = claims.size();
      for (size_t i = 0; i < answered; ++i)
        for (const auto& dot : claims[i]) by_dot[dot].push_back(asked[i]);
    } catch (const std::exception& error) {
      _logger.debug("claims of fetched copies: peer=" + source.host + " error=" + error.what());
      break;
    }
    if (!record_claims(by_dot)) break;
    adopted += answered;
  }
  return adopted;
}

bool DistributedStore::adopt_claims(const ObjectId& id, const std::optional<NodeId>& source, std::chrono::milliseconds within) {
  const std::span<const ObjectId> one(&id, 1);
  std::vector<Request> requests;
  for (const auto& node : _context.nodes().active()) {
    if (source && node.id == *source) return adopt_claims(node, one, within) == 1;
    if (node.id != _self && !runs_no_store(node)) requests.push_back({node, message::object_claims, message::encode_ids(one), FrameType::loader});
  }
  // The node that served it has gone: it is fetched again from another.
  if (source) return false;
  if (requests.empty()) return true;
  const auto asked = requests.size();
  const auto outcomes =
      call_all(_context.routes(), _executor, std::move(requests), asked, std::min(_options.control_call, within), control_call_watch(), &_calls);
  ClaimsByDot by_dot;
  bool answered = false;
  for (const auto& outcome : outcomes) {
    if (!outcome.reply || outcome.reply->type != message::object_claims_reply) continue;
    try {
      const auto claims = message::decode_claims(outcome.reply->payload, 1);
      for (const auto& dot : claims.front()) by_dot[dot] = {id};
      answered = true;
    } catch (const std::exception& error) {
      _logger.debug(std::string("claims of a cached copy: ") + error.what());
    }
  }
  return answered && record_claims(by_dot);
}

bool DistributedStore::walk_step(const NodeRecord& target, ledger::WalkCursor& cursor, bool& done) {
  using Stage = ledger::WalkCursor::Stage;
  const auto object_class = cursor.stage == Stage::control ? contract::RetentionClass::control : contract::RetentionClass::data;
  std::vector<ObjectId> ids;
  ClaimsByDot by_dot;
  bool ended = false;
  if (cursor.stage == Stage::elsewhere) {
    ended = true;
    for (const auto& claim : _claim_debts->elsewhere()) {
      if (claim.object_class != object_class || (cursor.after != ObjectId{} && claim.id <= cursor.after)) continue;
      if (ids.empty() || ids.back() != claim.id) {
        if (ids.size() >= _options.retain_batch || by_dot.size() >= most_dots_a_step) {
          ended = false;
          break;
        }
        ids.push_back(claim.id);
      }
      by_dot[claim.dot].push_back(claim.id);
    }
  } else {
    std::optional<ObjectId> at;
    if (cursor.after != ObjectId{}) at = cursor.after;
    while (ids.size() < _options.retain_batch && by_dot.size() < most_dots_a_step) {
      const auto id = _claims.next_retained(object_class, at, ended);
      if (!id) break;
      ids.push_back(*id);
      for (const auto& [origin, sequence] : _claims.claims(object_class, *id).adds) by_dot[{origin, sequence}].push_back(*id);
    }
  }
  if (!ids.empty()) {
    if (!claim_step(target, object_class, by_dot)) return false;
    cursor.after = ids.back();
  }
  if (!ended) return true;
  done = cursor.stage == Stage::elsewhere;
  if (!done) cursor = {cursor.stage == Stage::data ? Stage::control : Stage::elsewhere, {}};
  return true;
}

void DistributedStore::note_control_owed(const std::vector<ledger::ControlDebt>& debts) {
  if (!_owed || debts.empty()) return;
  try {
    (void)_owed->owe_control(debts);
  } catch (const std::exception& error) {
    // The offer or claim stands as far as it reached; only the record of the rest is lost.
    _logger.warn("owed copies: cannot record " + std::to_string(debts.size()) + " CONTROL debts: " + error.what());
  }
}

void DistributedStore::recover_lost_control(const std::set<ObjectId>& lost, const std::stop_token& stop) {
  const auto bound = std::min(_options.control_call, _options.metadata_call);
  const auto ends = _time.now() + _options.owed_retry;
  bool recovered = false;
  auto next = _lost_cursor ? lost.upper_bound(*_lost_cursor) : lost.begin();
  for (size_t asked = 0; asked < lost.size(); ++asked) {
    if (stop.stop_requested() || _stopping.load(std::memory_order_acquire)) return;
    if (asked && _time.now() >= ends) break;
    if (next == lost.end()) next = lost.begin();
    const auto id = *next++;
    _lost_cursor = id;
    try {
      const auto local = ensure_control_local(id, bound);
      if (local.held) {
        recovered = true;
        continue;
      }
      // Read after the answers, so a node learned of meanwhile counts as one that has not said.
      const auto all = everyone();
      const bool gone = !local.lacking.empty() && std::all_of(all.begin(), all.end(), [&](const NodeId& node) {
        return node == _self || std::binary_search(local.lacking.begin(), local.lacking.end(), node);
      });
      if (gone) (void)_owed->forget_control({id}, [this](const ObjectId& owed) { return !_control.has(owed); });
    } catch (const std::exception& error) {
      _logger.debug("owed copies CONTROL id=" + to_string(id) + " error=" + error.what());
    }
  }
  if (recovered) wake_owed();
}

DistributedStore::CopyCount DistributedStore::copies(const ObjectId& id, std::chrono::milliseconds deadline) {
  CopyCount out;
  out.id = id;
  const auto set = replication_set(id);
  out.wanted = set.size();
  out.owed = _owed && _owed->contains(id);
  const auto present = hosting(_context.nodes().active());
  std::set<NodeId> asked;
  std::vector<Request> requests;
  std::vector<NodeId> targets;
  if (_data.has(id)) out.holders.push_back(_self);
  asked.insert(_self);
  for (const auto& node : present) {
    if (!asked.insert(node.id).second) continue;
    requests.push_back({node, message::have_object, message::encode_id(id), FrameType::speculative});
    targets.push_back(node.id);
  }
  // Every node present asked at once, the whole wait bounded by the deadline.
  const auto outcomes = call_all(_context.routes(), _executor, std::move(requests), std::max<size_t>(1, targets.size()), deadline, {}, &_calls);
  for (size_t i = 0; i < targets.size(); ++i) {
    const auto& outcome = outcomes[i];
    bool holds = false;
    bool answered = false;
    if (outcome.reply && outcome.reply->type == message::bool_reply) {
      try {
        holds = message::decode_bool(outcome.reply->payload);
        answered = true;
      } catch (const std::exception&) {
      }
    }
    if (!answered)
      out.unanswered.push_back(targets[i]);
    else if (holds)
      out.holders.push_back(targets[i]);
  }
  for (const auto& member : set)
    if (!asked.contains(member.id)) out.absent.push_back(member.id);
  std::sort(out.holders.begin(), out.holders.end());
  std::sort(out.unanswered.begin(), out.unanswered.end());
  std::sort(out.absent.begin(), out.absent.end());
  out.held = out.holders.size();
  return out;
}

void DistributedStore::copies(const ObjectId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                              std::function<void(CopyCount)> done) {
  send_copies(id, deadline, std::move(executor), std::move(done), false);
}

DistributedStore::CopyCount DistributedStore::control_copies(const ObjectId& id, std::chrono::milliseconds deadline) {
  CopyCount out;
  out.id = id;
  const auto all = everyone();
  out.wanted = all.size();
  out.owed = _owed && _owed->control_contains(id);
  std::set<NodeId> asked{_self};
  if (_control.has(id)) out.holders.push_back(_self);
  std::vector<Request> requests;
  std::vector<NodeId> targets;
  for (const auto& node : _context.nodes().active()) {
    if (!asked.insert(node.id).second) continue;
    requests.push_back({node, message::have_control_objects, message::encode_ids(std::span<const ObjectId>(&id, 1)), FrameType::control});
    targets.push_back(node.id);
  }
  // Every node present asked at once, the whole wait bounded by the deadline.
  const auto outcomes = call_all(_context.routes(), _executor, std::move(requests), std::max<size_t>(1, targets.size()), deadline, {}, &_calls);
  for (size_t i = 0; i < targets.size(); ++i) {
    const auto& outcome = outcomes[i];
    std::optional<bool> holds;
    if (outcome.reply && outcome.reply->type == message::have_control_objects_reply) {
      try {
        holds = message::decode_presence(outcome.reply->payload, 1).front();
      } catch (const std::exception&) {
      }
    }
    if (!holds)
      out.unanswered.push_back(targets[i]);
    else if (*holds)
      out.holders.push_back(targets[i]);
  }
  for (const auto& member : all)
    if (!asked.contains(member)) out.absent.push_back(member);
  std::sort(out.holders.begin(), out.holders.end());
  std::sort(out.unanswered.begin(), out.unanswered.end());
  std::sort(out.absent.begin(), out.absent.end());
  out.held = out.holders.size();
  return out;
}

void DistributedStore::control_copies(const ObjectId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                                      std::function<void(CopyCount)> done) {
  send_copies(id, deadline, std::move(executor), std::move(done), true);
}

size_t DistributedStore::control_owed_count() const { return _owed ? _owed->control_size() : 0; }

void DistributedStore::send_copies(const ObjectId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                                   std::function<void(CopyCount)> done, bool control) {
  auto shared = std::make_shared<std::function<void(CopyCount)>>(std::move(done));
  const bool queued = submit([this, id, deadline, executor, shared, control] {
    auto count = control ? control_copies(id, deadline) : copies(id, deadline);
    boost::asio::post(executor, [shared, count = std::move(count)]() mutable { (*shared)(std::move(count)); });
  });
  if (!queued) {
    CopyCount none;
    none.id = id;
    boost::asio::post(executor, [shared, none]() mutable { (*shared)(std::move(none)); });
  }
}

// ---- Prompt replication ----------------------------------------------------

DistributedStore::PromptReplicationStats DistributedStore::prompt_replication_stats() const {
  PromptReplicationStats out;
  {
    Lock lock(_prompt_mutex);
    out.queued = _prompt_queue.size();
  }
  out.copies = _prompt_copies.load(std::memory_order_relaxed);
  out.failures = _prompt_failures.load(std::memory_order_relaxed);
  out.skipped_no_room = _prompt_skipped_no_room.load(std::memory_order_relaxed);
  out.dropped = _prompt_dropped.load(std::memory_order_relaxed);
  return out;
}

void DistributedStore::time_advanced() {
  _prompt_wake.notify_all();
  _owed_wake.notify_all();
}

void DistributedStore::queue_prompt_replication(const ObjectId& id) {
  {
    Lock lock(_prompt_mutex);
    if (!_prompt_queued.insert(id).second) return;
    _prompt_queue.push_back(id);
  }
  _prompt_wake.notify_one();
}

void DistributedStore::prompt_replication_loop(std::stop_token stop) {
  // One object at a time: the local copy is pushed to the first owner that
  // lacks it, as speculative DATA work. Copies beyond the second are
  // repair's; this loop only closes the single-copy window. Repair is the
  // guarantee, so it sends only where there is room and gives up on an
  // object after a few refusals.
  struct Retry {
    ObjectId id;
    dannan::contract::TimePoint due;
    unsigned attempts = 0;
  };
  constexpr unsigned max_attempts = 5;
  std::deque<Retry> retry;
  while (!stop.stop_requested()) {
    std::optional<ObjectId> id;
    unsigned attempts = 0;
    {
      Lock lock(_prompt_mutex);
      const auto ready = [&]() DANNAN_REQUIRES(_prompt_mutex) { return !_prompt_queue.empty() || (!retry.empty() && retry.front().due <= _time.now()); };
      while (!stop.stop_requested() && !ready()) {
        if (retry.empty()) {
          _prompt_wake.wait(lock.native(), stop, ready);
        } else {
          const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(retry.front().due - _time.now());
          _prompt_wake.wait_for(lock.native(), stop, std::clamp(left, std::chrono::milliseconds(1), std::chrono::milliseconds(1000)), ready);
        }
      }
      if (stop.stop_requested()) return;
      if (!_prompt_queue.empty()) {
        id = _prompt_queue.front();
        _prompt_queue.pop_front();
        _prompt_queued.erase(*id);
      }
    }
    if (!id) {
      id = retry.front().id;
      attempts = retry.front().attempts;
      retry.pop_front();
    }
    const auto retry_later = [&] {
      _prompt_failures.fetch_add(1, std::memory_order_relaxed);
      if (attempts + 1 >= max_attempts) {
        _prompt_dropped.fetch_add(1, std::memory_order_relaxed);
        return;  // repair's to finish
      }
      // 30 s, 60 s, 120 s, 240 s at Macha's first delay.
      retry.push_back({*id, _time.now() + _options.prompt_retry * (1u << attempts), attempts + 1});
      std::sort(retry.begin(), retry.end(), [](const Retry& a, const Retry& b) { return a.due < b.due; });
    };
    try {
      if (!_data.has(*id)) continue;  // gone, or never local
      const auto nodes = ranked(*id);
      const size_t target = std::min(_options.replication, nodes.size());
      if (target < 2) continue;
      const uint64_t room_needed = std::max<uint64_t>(_options.extent_size, 1);
      size_t holders = 1;  // the local copy
      bool skipped_full = false;
      bool unanswered = false;
      std::optional<NodeRecord> destination;
      for (const auto& node : nodes) {
        if (node.id == _self) continue;
        // No answer is neither "holds it" nor "lacks it": such a node is sent nothing.
        const auto held = has_on(node, *id, _options.control_call);
        if (!held) {
          unanswered = true;
          continue;
        }
        if (*held) {
          if (++holders >= 2) break;
          continue;
        }
        // Room as the node advertises it; a refused put wastes the link.
        const auto capacity = node.advert_u64(capacity_advert).value_or(0);
        const auto used = used_of(node);
        if (capacity && used + room_needed > capacity) {
          skipped_full = true;
          continue;
        }
        if (!destination) destination = node;
      }
      if (holders >= 2) continue;
      if (!destination) {
        if (unanswered) {
          retry_later();
          continue;
        }
        if (skipped_full) {
          _prompt_skipped_no_room.fetch_add(1, std::memory_order_relaxed);
          _prompt_dropped.fetch_add(1, std::memory_order_relaxed);
        }
        continue;
      }
      ObjectData data;
      {
        std::optional<DataAdmission> admitted;
        if (_options.prompt_read_admission) {
          admitted = admit_data(FrameType::speculative, _options.extent_size, no_caller_deadline);
          if (!admitted) throw std::runtime_error("DATA resource admission busy or stopping");
        }
        data = read_local(_data, _context.buffers(), *id);
      }
      if (!data) continue;
      const auto copied = copy_on(*destination, *id, data->bytes, data->classes, FrameType::speculative);
      if (copied == Copied::held) {
        _prompt_copies.fetch_add(1, std::memory_order_relaxed);
        _context.events().notify(_storage_event);
        note_acknowledged(*id, destination->id);
      } else if (copied == Copied::not_taken) {
        retry_later();
      }
    } catch (const std::exception& error) {
      _logger.debug("prompt replication id=" + to_string(*id) + " error=" + error.what());
      retry_later();
    }
    if (retry.size() > 4096) {
      retry.pop_front();
      _prompt_dropped.fetch_add(1, std::memory_order_relaxed);
    }
  }
}

// ---- Reads -----------------------------------------------------------------

ReadResult DistributedStore::read(const ObjectId& id, ReadOptions options) { return read_impl(id, options); }

void DistributedStore::read(const ObjectId& id, ReadOptions options, boost::asio::any_io_executor executor, ReadDone done) {
  auto job = [this, id, options, executor, done]() {
    auto result = read_impl(id, options);
    boost::asio::post(executor, [done, result = std::move(result)] { done(result); });
  };
  if (!submit(std::move(job))) boost::asio::post(executor, [done = std::move(done)] { done(ReadResult{}); });
}

std::optional<Bytes> DistributedStore::get(const ObjectId& id, ReadOptions options) {
  auto result = read_impl(id, options);
  if (!result.object) return std::nullopt;
  return result.object->bytes;
}

ReadResult DistributedStore::read_impl(const ObjectId& id, const ReadOptions& options) {
  const auto until = _time.now() + options.deadline;
  auto result = read_stages(id, options);
  if (result.end == ReadEnd::no_memory) return result;
  if (options.settle_absence && !result.object) {
    AbsenceRounds rounds;
    auto again = options;
    while (rounds.take(result.absent, result.claimed)) {
      if (_stopping.load() || (options.cancelled && options.cancelled->load(std::memory_order_relaxed))) break;
      if (options.deadline.count() > 0) {
        again.deadline = std::chrono::ceil<std::chrono::milliseconds>(until - _time.now());
        if (again.deadline.count() <= 0) break;
      }
      result = read_stages(id, again);
      if (result.object) break;
    }
    if (!result.object) rounds.tell(result);
  }
  if (result.object)
    result.end = ReadEnd::served;
  else if (result.answer == FetchAnswer::not_found)
    result.end = ReadEnd::not_found;
  else if (options.cancelled && options.cancelled->load(std::memory_order_relaxed))
    result.end = ReadEnd::cancelled;
  else if (options.deadline.count() > 0 && _time.now() >= until)
    result.end = ReadEnd::timed_out;
  else
    result.end = ReadEnd::unavailable;
  return result;
}

ReadResult DistributedStore::read_stages(const ObjectId& id, const ReadOptions& options) {
  const bool foreground = options.frame == FrameType::foreground;
  const bool interactive = foreground || options.frame == FrameType::read_ahead;
  // Foreground demand is recorded before any storage access, so the first
  // read already holds back lower classes.
  if (foreground) _activity.note(options.frame, 0);
  // Macha's read lines (distributed_store.cpp:1731-1811 at 98b816d): a slow
  // foreground read by source, and every read at trace.
  const auto started = _time.now();
  const auto said = [&](std::string_view source, size_t bytes, bool ok) {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(_time.now() - started);
    if (foreground && elapsed >= std::chrono::milliseconds(250))
      _logger.debug("playback object read source=" + std::string(source) + " stripe=" + std::to_string(options.stripe) + " id=" + to_string(id) +
                    " result=" + std::to_string(ok ? 1 : 0) + " bytes=" + std::to_string(bytes) + " elapsed_ms=" + std::to_string(elapsed.count()));
    if (_logger.enabled(dannan::status::LogLevel::all)) {
      std::string line = "DIAG object-get id=" + to_string(id) + " source=" + std::string(source);
      if (source == "remote") line += " result=" + std::to_string(ok ? 1 : 0);
      _logger.trace(line + " bytes=" + std::to_string(bytes) + " ms=" + std::to_string(elapsed.count()));
    }
  };
  // A caller's deadline is one time across the local, cache and remote stages,
  // as Macha's is: a stage reached past it goes no further.
  const bool own_deadline = options.deadline.count() > 0;
  const auto until = _time.now() + options.deadline;
  const auto past_deadline = [&] { return own_deadline && _time.now() >= until; };
  const auto wait = [&] { return own_deadline ? std::optional(std::chrono::ceil<std::chrono::milliseconds>(until - _time.now())) : no_caller_deadline; };
  // Once the size is known, the extent leased before the read gives way to what the
  // buffer holds (its capacity), so a buffer a hosted system keeps holds its own size
  // (Ilmarinen, 2026-12-06). The smaller lease is taken first and the extent let go
  // after; refused, the extent stays, which over-counts but never under-counts.
  const auto right_size = [&](dannan::sched::RetainedMemoryLedger::Lease& lease, uint64_t held) {
    if (held >= lease.bytes()) return;
    if (held == 0) {
      lease = {};
      return;
    }
    if (auto smaller = _context.budget().reserve(dannan::sched::work_class(options.frame), object_payload_owner, held)) lease = std::move(*smaller);
  };
  std::shared_ptr<ObjectBuffer> local;
  // The reader's class of memory, held by the buffer until its last reader lets it go
  // (Macha's ds:1749-1753 at f0597a4). Before the DATA credit: a read that waits for memory
  // keeps no place from work that needs none.
  auto memory = read_memory(options, own_deadline, until);
  if (!memory.lease) {
    ReadResult none;
    if (memory.never_fits) none.end = ReadEnd::no_memory;
    return none;
  }
  bool missed = false;
  {
    const auto admitted = admit_data(options.frame, _options.extent_size, wait(), options.cancelled.get());
    if (!admitted) return {};
    const bool every_backend = _data.every_backend_online();
    local = read_local(_data, _context.buffers(), id);
    missed = !local && every_backend && _data.every_backend_online();
  }
  if (_options.read_trace) _options.read_trace("local");
  if (local) {
    if (interactive) _activity.note(options.frame, local->bytes.size());
    said("owned", local->bytes.size(), true);
    local->lease = std::move(*memory.lease);
    right_size(local->lease, local->bytes.capacity());
    return {std::move(local), ReadSource::local, _self, FetchAnswer::ok};
  }
  if (past_deadline()) return {};
  std::optional<Bytes> cached;
  {
    const auto admitted = admit_data(options.frame, _options.extent_size, wait(), options.cancelled.get());
    if (!admitted) return {};
    cached = _cache.get(id);
  }
  if (_options.read_trace) _options.read_trace("cache");
  if (cached) {
    if (interactive) _activity.note(options.frame, cached->size());
    if (should_own(id)) enqueue_local_copy(id, *cached, {}, true, std::nullopt);
    said("cache", cached->size(), true);
    right_size(*memory.lease, cached->capacity());
    return {buffer_of(std::move(*cached), std::move(*memory.lease)), ReadSource::cache, _self, FetchAnswer::ok};
  }
  memory.lease.reset();
  if (past_deadline() || (options.cancelled && options.cancelled->load(std::memory_order_relaxed))) return {};
  auto result = get_remote(id, options, interactive, own_deadline ? std::optional(until) : std::nullopt);
  if (result.object && options.frame == FrameType::read_ahead) _activity.note(options.frame, result.object->bytes.size());
  said("remote", result.object ? result.object->bytes.size() : 0, static_cast<bool>(result.object));
  if (options.settle_absence && !result.object) add_own_absence(id, missed, result);
  return result;
}

void DistributedStore::add_own_absence(const ObjectId& id, bool missed, ReadResult& result) const {
  if (!missed) return;
  result.absent.insert(std::lower_bound(result.absent.begin(), result.absent.end(), _self), _self);
  result.claimed = result.claimed || _claims.retained(contract::RetentionClass::data, id);
}

DistributedStore::ReadMemory DistributedStore::read_memory(const ReadOptions& options, bool own_deadline, dannan::contract::TimePoint until) {
  const auto work = dannan::sched::work_class(options.frame);
  auto& budget = _context.budget();
  if (auto lease = budget.reserve(work, object_payload_owner, _options.extent_size)) return {std::move(lease)};
  if (const auto room = memory_room(budget.stats(), work); _options.extent_size > room) {
    _memory_never_fits.fetch_add(1, std::memory_order_relaxed);
    // Once a class: the node says it as an error when it opens, and in its status while it stands.
    if (!_memory_refusal_said[static_cast<size_t>(work)].exchange(true, std::memory_order_relaxed))
      _logger.warn("read refused: larger than its class of memory can ever hold class=" + memory_class(work) +
                   " extent_bytes=" + std::to_string(_options.extent_size) + " room_bytes=" + std::to_string(room));
    return {std::nullopt, true};
  }
  // On the node's time, which the budget reads a deadline on.
  const auto bound = options.frame == FrameType::foreground ? _options.call_no_progress : _options.control_call;
  const auto end = own_deadline ? until : _time.now() + bound;
  if (_time.now() < end) {
    if (auto lease = _memory_waits->acquire(work, _options.extent_size, end, options.cancelled.get())) return {std::move(lease)};
  }
  const bool cancelled = options.cancelled && options.cancelled->load(std::memory_order_relaxed);
  if (!cancelled && !_stopping.load(std::memory_order_relaxed) && _time.now() >= end) _memory_timed_out.fetch_add(1, std::memory_order_relaxed);
  return {};
}

void DistributedStore::stop_memory_waits() noexcept { _memory_waits->stop(); }

ReadResult DistributedStore::get_remote(const ObjectId& id, const ReadOptions& options, bool opportunistic_persist,
                                        std::optional<dannan::contract::TimePoint> until) {
  // None of the caller's: no clock of its own, as Macha's. The wait ends when the
  // fetch does, and each peer's answer is under call_no_progress.
  // No deadline is the end of time.
  const auto deadline = until ? *until : options.deadline.count() > 0 ? _time.now() + options.deadline : dannan::contract::TimePoint::max();
  bool joined = false;
  auto out = await_fetch(id, options, opportunistic_persist, deadline, joined);
  // A fetch already in flight may have been told of an absence older than this read: it
  // proves nothing here, and the holders are asked afresh while there is time.
  if (options.settle_absence && joined && !out.object && !_stopping.load() && _time.now() < deadline &&
      !(options.cancelled && options.cancelled->load(std::memory_order_relaxed)))
    out = await_fetch(id, options, opportunistic_persist, deadline, joined);
  return out;
}

ReadResult DistributedStore::await_fetch(const ObjectId& id, const ReadOptions& options, bool opportunistic_persist, dannan::contract::TimePoint deadline,
                                         bool& joined) {
  const bool foreground = options.frame == FrameType::foreground;
  const auto fetch = start_fetch(id, options, opportunistic_persist, {}, true, &joined);

  // A holder that has sent no byte for half of what this reader had left when it was asked
  // has the next asked beside it, so a silent one leaves time for one that answers. Its own
  // call runs on: a lone holder that is only busy still has the rest of the time.
  const bool bounded = deadline != dannan::contract::TimePoint::max();
  size_t seen = 0;
  std::chrono::nanoseconds patience{0};
  auto move_on = dannan::contract::TimePoint::max();
  while (true) {
    bool ask = false;
    {
      Lock lock(fetch->mutex);
      const auto now = _time.now();
      if (fetch->done || _stopping.load() || now >= deadline || (options.cancelled && options.cancelled->load(std::memory_order_relaxed))) break;
      if (bounded && fetch->attempt != seen) {
        seen = fetch->attempt;
        patience = (deadline - now) / 2;
        move_on = now + patience;
      }
      if (now >= move_on && !fetch->active.empty()) {
        ask = true;
        for (const auto& [node, call] : fetch->active)
          if (call.handle && call.handle->idle_for() < patience) ask = false;
      }
      if (ask)
        move_on = dannan::contract::TimePoint::max();
      else
        fetch->changed.wait_for(lock.native(), bounded ? std::min<std::chrono::nanoseconds>(deadline - now, look_at_the_clock) : look_at_the_clock);
    }
    if (ask) fetch_next(fetch);
  }

  ReadResult out;
  std::vector<std::shared_ptr<dannan::net::CallHandle>> abandon;
  {
    // The map's lock too, so no reader joins a fetch as its last one leaves.
    Lock fetches(_fetch_mutex);
    Lock lock(fetch->mutex);
    --fetch->waiters;
    if (!fetch->done || !fetch->result) {
      out.given_up.assign(fetch->silent.begin(), fetch->silent.end());
      for (const auto& [node, call] : fetch->active)
        if (!fetch->silent.contains(node)) out.given_up.push_back(node);
      std::sort(out.given_up.begin(), out.given_up.end());
      if (options.settle_absence) {
        out.absent.assign(fetch->absent.begin(), fetch->absent.end());
        out.claimed = fetch->claimed;
      }
    }
    if (!fetch->done) {
      // The transfer belongs to the object, not to any one reader: it is
      // abandoned only when nobody waits for it. It is over from here, not from when its
      // cancelled calls are told: a reader who comes meanwhile asks the holders afresh.
      if (!fetch->waiters) {
        for (const auto& [node, call] : fetch->active)
          if (call.handle) abandon.push_back(call.handle);
        fetch->done = true;
        if (const auto found = _fetches.find(id); found != _fetches.end() && found->second.lock() == fetch) _fetches.erase(found);
      }
    } else {
      out.object = fetch->result;
      out.answer = fetch->answer;
      out.served_by = fetch->served_by;
      out.source = out.object ? ReadSource::remote : ReadSource::none;
    }
  }
  for (const auto& handle : abandon) handle->cancel();
  if (out.object && foreground) _activity.note(options.frame, out.object->bytes.size());
  return out;
}

std::shared_ptr<DistributedStore::SharedFetch> DistributedStore::start_fetch(const ObjectId& id, const ReadOptions& options, bool opportunistic_persist,
                                                                             FetchDone on_done, bool sample_link, bool* joined) {
  const bool foreground = options.frame == FrameType::foreground;
  std::shared_ptr<SharedFetch> fetch;
  bool leader = false;
  std::vector<std::shared_ptr<dannan::net::CallHandle>> promote;
  {
    Lock lock(_fetch_mutex);
    if (const auto found = _fetches.find(id); found != _fetches.end()) fetch = found->second.lock();
    if (fetch) {
      Lock fetch_lock(fetch->mutex);
      if (fetch->done) {
        fetch.reset();
      } else {
        ++fetch->waiters;
        // A higher class joining raises the transfer it joins.
        if (dannan::sched::frame_priority(options.frame) < dannan::sched::frame_priority(fetch->frame)) {
          fetch->frame = options.frame;
          for (const auto& [node, call] : fetch->active)
            if (call.handle) promote.push_back(call.handle);
        }
        if (foreground && !fetch->foreground) {
          fetch->foreground = true;
          for (auto& [node, call] : fetch->active) {
            if (call.work != ReplicaWorkClass::speculative) continue;
            _selector.promoted(node);
            call.work = ReplicaWorkClass::foreground;
          }
        }
        if (opportunistic_persist) fetch->persist = true;
        // Copied, not moved: the move is the new fetch's below, so no path reads a
        // moved-from callback (this branch leaves `fetch` set and that one runs only
        // when it is not).
        if (on_done) fetch->on_done.push_back(on_done);
      }
    }
    if (!fetch) {
      fetch = std::make_shared<SharedFetch>(id);
      Lock fetch_lock(fetch->mutex);
      fetch->waiters = 1;
      fetch->frame = options.frame;
      fetch->foreground = foreground;
      fetch->persist = opportunistic_persist;
      fetch->stripe = options.stripe;
      fetch->sample_link = sample_link;
      if (on_done) fetch->on_done.push_back(std::move(on_done));
      _fetches[id] = fetch;
      leader = true;
    }
  }
  if (joined) *joined = !leader;
  if (options.frame == FrameType::foreground || options.frame == FrameType::read_ahead)
    for (const auto& handle : promote) handle->promote(options.frame);
  if (leader) {
    // A fetch that cannot be scheduled finds nothing, as Macha's
    // (distributed_store.cpp:1694-1700 at 98b816d).
    const auto unscheduled = [&](const std::string& why) {
      _logger.debug("remote object scheduling " + to_string(id) + ": " + why);
      std::vector<FetchDone> told;
      {
        Lock lock(fetch->mutex);
        fetch->done = true;
        told.swap(fetch->on_done);
      }
      fetch->changed.notify_all();
      for (const auto& tell : told) tell({}, FetchAnswer::try_later, std::nullopt);
    };
    try {
      auto owners = ranked(id);
      if (owners.size() > _options.replication) owners.resize(_options.replication);
      {
        Lock lock(fetch->mutex);
        for (const auto& node : owners) fetch->preferred.insert(node.id);
        for (auto& node : owners)
          if (node.id != _self) fetch->candidates.push_back(std::move(node));
      }
      fetch_next(fetch);
    } catch (const std::exception& error) {
      unscheduled(error.what());
    } catch (...) {
      unscheduled("unknown error");
    }
  }
  return fetch;
}

bool DistributedStore::whole_cluster() const {
  if (!_options.founder) return false;
  // The agreed roster outlives a restart and a peer forgotten for its silence; only a retire
  // shortens it. The known nodes as well: a join reaches the agreed roster's file a little later.
  const auto alone = [&](const NodeId& id) { return id == _self; };
  const auto members = _context.nodes().members();
  const auto known = _context.nodes().roster();
  return std::all_of(members.begin(), members.end(), alone) && std::all_of(known.begin(), known.end(), [&](const NodeRecord& node) { return alone(node.id); });
}

void DistributedStore::fetch_next(const std::shared_ptr<SharedFetch>& fetch) {
  NodeRecord target;
  ReplicaWorkClass work = ReplicaWorkClass::speculative;
  FrameType frame = FrameType::speculative;
  bool conclude = false;
  bool not_found = false;
  {
    Lock lock(fetch->mutex);
    if (fetch->done) return;
    if (!fetch->waiters) {
      conclude = true;
    } else {
      // Objects may live on fallback nodes when an owner is full, and on old
      // owners while the membership changes.
      if (fetch->candidates.empty() && !fetch->fallback_phase) {
        fetch->fallback_phase = true;
        for (auto& node : ranked(fetch->id))
          if (node.id != _self && !fetch->preferred.contains(node.id)) fetch->candidates.push_back(std::move(node));
      }
      // Last, the active peers without the extents advert: one whose advert has not
      // reached this node yet, as at startup, may hold what it wrote, and one that
      // stopped hosting keeps what it has not drained. An absent advert is not an
      // absent node; each answers with the object or not found.
      if (fetch->candidates.empty() && !fetch->peers_phase) {
        fetch->peers_phase = true;
        for (auto& node : _context.nodes().active())
          if (node.id != _self && !node.adverts.contains(extents_advert)) fetch->candidates.push_back(std::move(node));
      }
      if (fetch->candidates.empty()) {
        // Nobody else to ask; one asked may still answer.
        if (!fetch->active.empty()) return;
        conclude = true;
        // Not found needs every candidate asked and every one saying so, or no other
        // node to have ever been a member.
        not_found = fetch->asked ? fetch->all_absent : whole_cluster();
      } else {
        work = fetch->foreground ? ReplicaWorkClass::foreground : ReplicaWorkClass::speculative;
        const auto ordered =
            _selector.order(fetch->candidates, fetch->stripe + fetch->attempt, work, [this](const NodeId& node) { return _context.nodes().latency(node); });
        target = ordered.front();
        std::erase_if(fetch->candidates, [&](const NodeRecord& node) { return node.id == target.id; });
        ++fetch->attempt;
        fetch->active[target.id] = {work, nullptr};
        frame = fetch->frame;
        _selector.started(target.id, work);
      }
    }
  }
  if (conclude) {
    finish_fetch(fetch, {}, not_found ? FetchAnswer::not_found : FetchAnswer::try_later, std::nullopt);
    return;
  }
  const auto started = _time.now();
  auto handle = _context.routes().call(
      target, message::get_object, message::encode_id(fetch->id), frame, _options.object_transfer_call, _executor,
      [weak = std::weak_ptr<Shared>(_shared), fetch, target, work, started](CallOutcome outcome) {
        const auto shared = weak.lock();
        if (shared) {
          ReadLock alive(shared->alive);
          if (shared->store) {
            shared->store->fetched(fetch, target, work, started, std::move(outcome));
            return;
          }
        }
        {
          Lock lock(fetch->mutex);
          fetch->done = true;
        }
        fetch->changed.notify_all();
      },
      peer_call_watch());
  {
    Lock lock(fetch->mutex);
    // Already answered.
    const auto call = fetch->active.find(target.id);
    if (call == fetch->active.end()) return;
    call->second.handle = handle;
    if (!fetch->done) return;
  }
  // Another holder answered while this one was being asked.
  handle->cancel();
}

void DistributedStore::fetched(const std::shared_ptr<SharedFetch>& fetch, const NodeRecord& target, ReplicaWorkClass work, Clock::time_point started,
                               CallOutcome outcome) {
  ObjectData data;
  bool absent = false;
  bool claimed = false;
  if (outcome.reply && outcome.reply->type == message::object_reply) {
    try {
      data = take_object_reply(std::move(*outcome.reply), fetch->id, _context.buffers());
      // A fetch teaches the network estimate, as Macha's (ds:1427-1428 at f0597a4),
      // unless repair's window does.
      bool sample = false;
      {
        Lock lock(fetch->mutex);
        sample = fetch->sample_link;
      }
      if (data && sample) note_network(data->bytes.size(), _time.now() - started);
    } catch (const std::exception& error) {
      _logger.debug("object read: " + std::string(error.what()));
    }
  } else {
    absent = refused_with(outcome, 404);
    claimed = absent && refused_as(outcome, message::not_found_claimed);
    if (!outcome.reply) _logger.debug("object read: " + outcome_text(outcome));
  }
  {
    Lock lock(fetch->mutex);
    // Its class now, a reader's joining having raised it perhaps.
    if (const auto call = fetch->active.find(target.id); call != fetch->active.end()) {
      work = call->second.work;
      fetch->active.erase(call);
    }
    _selector.finished(target.id, work, data ? data->bytes.size() : 0, _time.now() - started, static_cast<bool>(data));
    if (!data) {
      if (!outcome.reply) fetch->silent.insert(target.id);
      ++fetch->asked;
      fetch->all_absent = fetch->all_absent && absent;
      if (absent) {
        fetch->absent.insert(target.id);
        fetch->claimed = fetch->claimed || claimed;
      }
    }
  }
  if (data) {
    finish_fetch(fetch, std::move(data), FetchAnswer::ok, target.id);
    return;
  }
  fetch_next(fetch);
}

void DistributedStore::finish_fetch(const std::shared_ptr<SharedFetch>& fetch, ObjectData result, FetchAnswer answer, std::optional<NodeId> served_by) {
  bool persist = false;
  {
    Lock lock(fetch->mutex);
    if (fetch->done) return;
    persist = result && fetch->persist;
  }
  // The local copy is queued before any reader is told, so a reader that
  // then waits for the copies settled waits for this one too.
  if (persist) enqueue_local_copy(fetch->id, result->bytes, result->classes, should_own(fetch->id), served_by);
  std::vector<FetchDone> told;
  std::vector<std::shared_ptr<dannan::net::CallHandle>> unneeded;
  {
    Lock lock(fetch->mutex);
    if (fetch->done) return;
    fetch->done = true;
    for (const auto& [node, call] : fetch->active) {
      fetch->silent.insert(node);
      if (call.handle) unneeded.push_back(call.handle);
    }
    fetch->result = result;
    fetch->answer = answer;
    fetch->served_by = served_by;
    told.swap(fetch->on_done);
  }
  fetch->changed.notify_all();
  for (const auto& handle : unneeded) handle->cancel();
  {
    Lock lock(_fetch_mutex);
    if (const auto found = _fetches.find(fetch->id); found != _fetches.end() && found->second.lock() == fetch) _fetches.erase(found);
  }
  for (const auto& tell : told) tell(result, answer, served_by);
}

void DistributedStore::enqueue_local_copy(const ObjectId& id, std::span<const uint8_t> data, const ledger::PutClasses& classes, bool promote,
                                          std::optional<NodeId> source) {
  const bool cache = _cache.enabled();
  if (!cache && !promote) return;
  // Held in speculative memory while queued, and dropped when there is none
  // (Macha's ds:3111-3119 at f0597a4), so the queue never passes the node's memory.
  auto memory = _context.budget().reserve(dannan::sched::WorkClass::speculative, object_payload_owner, data.size());
  if (!memory) {
    // Logged, so an unfilled cache is told from a broken one.
    _logger.debug("opportunistic persistence skipped object=" + to_string(id) + " reason=retained_memory bytes=" + std::to_string(data.size()) +
                  " cache=" + (cache ? "1" : "0") + " promote=" + (promote ? "1" : "0"));
    return;
  }
  // Opportunistic persistence must not hold back a reader: past the bound
  // the copy is dropped and repair converges later.
  {
    Lock lock(_local_copy_mutex);
    if (data.size() > _options.local_copy_bytes || _local_copy_bytes + data.size() > _options.local_copy_bytes) {
      _logger.debug("opportunistic persistence skipped object=" + to_string(id) + " reason=queue_full queued_bytes=" + std::to_string(_local_copy_bytes));
      return;
    }
    _local_copy_bytes += data.size();
    LocalCopy copy{id, Bytes(data.begin(), data.end()), promote, source, classes, std::move(*memory)};
    _local_copies.push_back(std::move(copy));
  }
  _local_copy_wake.notify_one();
}

void DistributedStore::wait_local_copies_settled() {
  Lock lock(_local_copy_mutex);
  _local_copy_settled.wait(lock.native(), [&]() DANNAN_REQUIRES(_local_copy_mutex) { return _local_copies.empty() && !_local_copy_writing; });
}

void DistributedStore::local_writer_loop(std::stop_token stop) {
  while (true) {
    LocalCopy job;
    {
      Lock lock(_local_copy_mutex);
      _local_copy_wake.wait(lock.native(), stop, [&]() DANNAN_REQUIRES(_local_copy_mutex) { return !_local_copies.empty(); });
      if (_local_copies.empty()) return;
      job = std::move(_local_copies.front());
      _local_copies.pop_front();
      _local_copy_bytes -= job.data.size();
      _local_copy_writing = true;
    }
    try {
      const auto admit = [&] {
        auto admitted = admit_data(FrameType::speculative, job.data.size(), no_caller_deadline);
        if (admitted) return admitted;
        if (!stop.stop_requested()) _logger.debug("opportunistic persistence skipped object=" + to_string(job.id) + " reason=data_credit");
        throw Skipped{};
      };
      const bool cache = _cache.enabled();
      const bool classed = message::says_classes(job.classes);
      bool cached = false;
      if (cache) {
        const auto admitted = admit();
        cached = _cache.put(job.id, job.data, classed);
        if (!cached) _logger.debug("opportunistic persistence skipped object=" + to_string(job.id) + " reason=cache_put_failed");
      }
      // With a persistent cache, fetches land on the cache device and
      // promotion is left to idle maintenance. If the cache write fails (or
      // there is no cache), promote here rather than fetch again. One that says a class
      // is promoted now: the cache would forget it.
      if (job.promote && (!cached || classed)) {
        if (!adopt_claims(job.id, job.source, claim_bound())) {
          _logger.debug("opportunistic persistence skipped object=" + to_string(job.id) + " reason=claims");
          throw Skipped{};
        }
        const auto admitted = admit();
        (void)_data.put(job.id, job.data, said_or_known(job.id, job.classes));
      }
    } catch (const Skipped&) {
    } catch (const std::exception& error) {
      _logger.debug("opportunistic persistence failed object=" + to_string(job.id) + ": " + error.what());
    }
    {
      Lock lock(_local_copy_mutex);
      _local_copy_writing = false;
    }
    _local_copy_settled.notify_all();
    if (stop.stop_requested()) return;
  }
}

// ---- Presence and claims ---------------------------------------------------

bool DistributedStore::has_on(const NodeRecord& target, const ObjectId& id) { return probe_on(target, id, _options.control_call).value_or(false); }

std::optional<bool> DistributedStore::has_on(const NodeRecord& target, const ObjectId& id, std::chrono::milliseconds deadline, bool* silent) {
  if (target.id == _self) return _data.has(id);
  if (deadline.count() <= 0) return std::nullopt;
  const auto outcome = call_and_wait(target, message::have_object, message::encode_id(id), FrameType::speculative, deadline);
  if (silent && !outcome.reply) *silent = true;
  // A refusal is no answer to the question either.
  if (!outcome.reply || outcome.reply->type != message::bool_reply) return std::nullopt;
  try {
    return message::decode_bool(outcome.reply->payload);
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

std::optional<bool> DistributedStore::probe_on(const NodeRecord& target, const ObjectId& id, std::chrono::milliseconds bound) {
  // A presence probe, not a claim: no decrypt here, an index lookup.
  if (target.id == _self) return _data.has(id);
  const auto outcome = call_and_wait(target, message::have_object, message::encode_id(id), FrameType::speculative, bound);
  if (!outcome.reply) return std::nullopt;
  if (outcome.reply->type != message::bool_reply) return false;
  try {
    return message::decode_bool(outcome.reply->payload);
  } catch (const std::exception&) {
    return false;
  }
}

std::map<NodeId, std::map<ObjectId, bool>> DistributedStore::batched_have_objects(const std::map<NodeId, NodeRecord>& node_info,
                                                                                  const std::map<NodeId, std::vector<ObjectId>>& ids_by_node,
                                                                                  ClaimBound& bound) {
  std::map<NodeId, std::map<ObjectId, bool>> results;
  // This node: an index lookup, no call.
  if (const auto self = ids_by_node.find(_self); self != ids_by_node.end()) {
    auto& out = results[_self];
    for (const auto& id : self->second) out[id] = _data.has(id);
  }
  const size_t batch = std::max<size_t>(1, _options.retention_check_batch_size);
  std::vector<Request> requests;
  std::vector<std::pair<NodeId, std::vector<ObjectId>>> chunks;
  for (const auto& [node, ids] : ids_by_node) {
    if (node == _self) continue;
    const auto found = node_info.find(node);
    for (size_t offset = 0; offset < ids.size(); offset += batch) {
      std::vector<ObjectId> chunk(ids.begin() + static_cast<std::ptrdiff_t>(offset),
                                  ids.begin() + static_cast<std::ptrdiff_t>(std::min(ids.size(), offset + batch)));
      if (found == node_info.end()) {
        for (const auto& id : chunk) results[node].emplace(id, false);
        continue;
      }
      requests.push_back({found->second, message::have_objects, message::encode_ids(chunk), FrameType::loader});
      chunks.emplace_back(node, std::move(chunk));
    }
  }
  // Half of what is left at most: a node that does not answer leaves time for the others.
  const auto round_ends = _time.now() + bound.remaining() / 2;
  const std::function<std::chrono::milliseconds()> in_round = [&] {
    return std::max(std::chrono::milliseconds(0), std::chrono::duration_cast<std::chrono::milliseconds>(round_ends - _time.now()));
  };
  const auto outcomes =
      call_all(_context.routes(), _executor, std::move(requests), _options.retention_check_concurrency, _options.presence_call, {}, &_calls, in_round);
  for (size_t i = 0; i < chunks.size(); ++i) {
    const auto& [node, ids] = chunks[i];
    std::vector<bool> present(ids.size(), false);
    const auto& outcome = outcomes[i];
    const auto host = node_info.contains(node) ? node_info.at(node).host : std::string();
    if (outcome.reply && outcome.reply->type == message::have_objects_reply) {
      try {
        present = message::decode_presence(outcome.reply->payload, ids.size());
      } catch (const std::exception& error) {
        _logger.debug("retention presence batch peer=" + host + " error=" + error.what());
      }
    } else if (!outcome.reply) {
      bound.silent.insert(node);
      _logger.debug("retention presence batch peer=" + host + " error=" + outcome_text(outcome));
    }
    auto& out = results[node];
    for (size_t j = 0; j < ids.size(); ++j) out[ids[j]] = present[j];
  }
  return results;
}

std::map<ObjectId, std::vector<NodeRecord>> DistributedStore::select_present_batched(const std::map<ObjectId, std::vector<NodeRecord>>& candidates_by_object,
                                                                                     size_t floor, ClaimBound& bound) {
  // For each object, its candidates in preference order until `floor` hold
  // it, the presence asked a node at a time for every object in one batch.
  std::map<ObjectId, std::vector<NodeRecord>> selected;
  std::map<ObjectId, size_t> next_index;
  std::vector<ObjectId> pending;
  for (const auto& [id, candidates] : candidates_by_object) {
    selected[id];
    next_index[id] = 0;
    if (!candidates.empty()) pending.push_back(id);
  }
  while (!pending.empty()) {
    std::map<NodeId, NodeRecord> node_info;
    std::map<NodeId, std::vector<ObjectId>> ids_by_node;
    std::vector<ObjectId> next_pending;
    for (const auto& id : pending) {
      if (selected[id].size() >= floor) continue;
      auto& index = next_index[id];
      const auto& candidates = candidates_by_object.at(id);
      while (index < candidates.size() && bound.silent.contains(candidates[index].id)) ++index;
      if (index >= candidates.size()) continue;
      const auto& candidate = candidates[index++];
      node_info[candidate.id] = candidate;
      ids_by_node[candidate.id].push_back(id);
      next_pending.push_back(id);
    }
    if (ids_by_node.empty()) break;
    const auto results = batched_have_objects(node_info, ids_by_node, bound);
    for (const auto& [node, ids] : ids_by_node) {
      const auto found = results.find(node);
      for (const auto& id : ids)
        if (found != results.end() && found->second.contains(id) && found->second.at(id)) selected[id].push_back(node_info.at(node));
    }
    pending = std::move(next_pending);
    std::erase_if(pending, [&](const ObjectId& id) { return selected[id].size() >= floor || next_index[id] >= candidates_by_object.at(id).size(); });
  }
  return selected;
}

bool DistributedStore::retain_on(const NodeRecord& target, contract::RetentionClass object_class, const std::vector<ObjectId>& input,
                                 const contract::RetentionDot& dot, const message::WritePrincipal& writer, std::vector<ObjectId>* claimed,
                                 const std::function<std::chrono::milliseconds()>& remaining, bool* silent) {
  if (input.empty()) return true;
  auto ids = input;
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  if (target.id == _self) {
    // A claim is checked as a write is: this node claims nothing for a
    // writer it refuses.
    if (const auto refusal = scope_refusal(writer)) {
      _logger.debug("local claim refused " + *refusal);
      return false;
    }
    // A claim says "this node holds the object": index presence, not a
    // read. The bytes were verified when put; scrub finds later corruption.
    // Under the objects' claim guard a sub-batch at a time, as the server's
    // claim is. A claim's journal is control work: a control slot, never DATA
    // credit, and none is waited for under the guard.
    const auto slot = admit_control();
    if (!slot) return false;
    const auto claim = [&](std::span<const ObjectId> part) {
      for (const auto& id : part)
        if (_data.claim_locks().deleting(id) || !(object_class == contract::RetentionClass::data ? _data.has(id) : _control.has(id))) return false;
      _claims.retain_batch(object_class, std::vector<ObjectId>(part.begin(), part.end()), dot);
      return true;
    };
    if (!_data.claim_locks().in_batches(ids, claim)) return false;
    if (claimed) claimed->insert(claimed->end(), ids.begin(), ids.end());
    return true;
  }
  // A peer refuses more than max_retain_batch ids in one message.
  for (size_t offset = 0; offset < ids.size(); offset += _options.retain_batch) {
    const auto end = std::min(ids.size(), offset + _options.retain_batch);
    std::vector<ObjectId> batch(ids.begin() + static_cast<std::ptrdiff_t>(offset), ids.begin() + static_cast<std::ptrdiff_t>(end));
    const auto bound = remaining ? std::min(_options.control_call, remaining()) : _options.control_call;
    if (bound.count() <= 0) {
      if (silent) *silent = true;
      return false;
    }
    const auto outcome =
        call_and_wait(target, message::retain_objects, message::encode_retain({object_class, dot, batch, writer, bound}), FrameType::loader, bound);
    if (silent && !outcome.reply) *silent = true;
    if (!outcome.reply || outcome.reply->type != dannan::net::message::ok) {
      _logger.debug("retention claim peer=" + target.host + " ids=" + std::to_string(batch.size()) + " error=" + outcome_text(outcome));
      return false;
    }
    if (claimed) claimed->insert(claimed->end(), batch.begin(), batch.end());
  }
  return true;
}

std::vector<ObjectId> DistributedStore::retain_data(const std::vector<ObjectId>& input, const contract::RetentionDot& dot, const WriteScope& scope) {
  return retain_data(input, dot, scope, claim_bound()).unheld;
}

DataClaim DistributedStore::retain_data(const std::vector<ObjectId>& input, const contract::RetentionDot& dot, const WriteScope& scope,
                                        std::chrono::milliseconds deadline) {
  auto ids = input;
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  DataClaim out;
  auto& unheld = out.unheld;
  if (ids.empty()) return out;
  const auto writer = writer_of(scope.principal, scope.prefix);
  // Claims sought per object. A holder that is away is not claimed on: its
  // own head and the deletion grace protect its copy until it returns.
  const size_t floor = std::max<size_t>(1, _options.write_copies);
  const auto started = _time.now();
  const auto since_ms = [&] { return std::chrono::duration_cast<std::chrono::milliseconds>(_time.now() - started).count(); };
  // Every call is placed within what is left of the caller's deadline, and a node that did not
  // answer is not asked again: serially, each silent holder held a commit's claim, and a store
  // worker, a whole call bound.
  ClaimBound bound;
  bound.remaining = [this, ends = started + deadline] {
    return std::max(std::chrono::milliseconds(0), std::chrono::duration_cast<std::chrono::milliseconds>(ends - _time.now()));
  };
  std::map<ObjectId, std::vector<NodeRecord>> candidates_by_object;
  for (const auto& id : ids) candidates_by_object.emplace(id, ranked(id));
  auto selected_by_object = select_present_batched(candidates_by_object, floor, bound);
  const auto scan_ms = since_ms();

  // An object found on no node present has nothing to copy from and nobody
  // to claim on: it is unheld, and nothing more is asked about it. One found
  // on fewer nodes than sought is placed again first.
  std::set<ObjectId> absent;
  std::vector<ObjectId> short_ids;
  for (const auto& id : ids) {
    const auto present = selected_by_object[id].size();
    if (!present)
      absent.insert(id);
    else if (present < floor)
      short_ids.push_back(id);
  }
  if (!short_ids.empty()) {
    std::map<ObjectId, std::vector<NodeRecord>> rescan;
    for (const auto& id : short_ids) {
      ReadOptions read_options;
      read_options.frame = FrameType::speculative;
      read_options.deadline = bound.remaining() / 2;
      if (read_options.deadline.count() <= 0) break;
      const auto data = read_impl(id, read_options).object;
      if (!data) continue;
      // Placed on the ranked nodes that lack it until `floor` hold it, as Macha's put
      // waited for write_copies copies: a write answered at a majority would leave
      // the rest to prompt replication, after this barrier has claimed.
      const auto& present = selected_by_object[id];
      size_t holders = present.size();
      bool placed = false;
      for (const auto& candidate : candidates_by_object[id]) {
        if (holders >= floor) break;
        if (std::any_of(present.begin(), present.end(), [&](const NodeRecord& held) { return held.id == candidate.id; })) continue;
        if (bound.silent.contains(candidate.id)) continue;
        const auto within = bound.remaining() / 2;
        if (within.count() <= 0) break;
        if (put_on(candidate, id, data->bytes, data->classes, FrameType::loader, within)) {
          ++holders;
          placed = true;
        }
      }
      if (!placed) continue;
      auto candidates = ranked(id);
      candidates_by_object[id] = candidates;
      rescan.emplace(id, std::move(candidates));
    }
    for (auto& [id, selected] : select_present_batched(rescan, floor, bound)) selected_by_object[id] = std::move(selected);
  }

  std::map<NodeId, NodeRecord> node_info;
  std::map<NodeId, std::vector<ObjectId>> batches;
  for (const auto& id : ids)
    for (const auto& candidate : selected_by_object[id]) {
      node_info[candidate.id] = candidate;
      batches[candidate.id].push_back(id);
    }
  // One claim per selected node, all at once: claims are independent, so a claim costs
  // the slowest holder, not their sum (Macha's std::async a node, distributed_store.cpp
  // :924-954 at f0597a4). The futures join before anything they read goes.
  // A node's claim may go in several messages: the ids of each one acknowledged count,
  // whether or not a later one failed.
  // A quarter of what is left is kept for the objects still short after it.
  std::map<ObjectId, std::set<NodeId>> claimed;
  struct Acknowledged {
    std::vector<ObjectId> ids;
    bool silent = false;
  };
  const auto claims_end = _time.now() + bound.remaining() * 3 / 4;
  const std::function<std::chrono::milliseconds()> for_claims = [&] {
    return std::max(std::chrono::milliseconds(0), std::chrono::duration_cast<std::chrono::milliseconds>(claims_end - _time.now()));
  };
  std::vector<std::pair<NodeId, std::future<Acknowledged>>> running;
  running.reserve(batches.size());
  for (const auto& [node, batch] : batches)
    running.emplace_back(node, std::async(std::launch::async, [this, &target = node_info.at(node), &batch, &dot, &writer, &for_claims] {
                           Acknowledged acknowledged;
                           (void)retain_on(target, contract::RetentionClass::data, batch, dot, writer, &acknowledged.ids, for_claims, &acknowledged.silent);
                           return acknowledged;
                         }));
  for (auto& [node, done] : running) {
    const auto acknowledged = done.get();
    for (const auto& id : acknowledged.ids) claimed[id].insert(node);
    if (acknowledged.silent) bound.silent.insert(node);
  }

  // Where a slow claim spends its time, as Macha's says (distributed_store.cpp:878-895
  // at 98b816d): the presence scan, objects placed again, per-object fallbacks.
  size_t fallback_claims = 0;
  size_t under_claimed = 0;
  for (const auto& id : ids) {
    auto& successful = claimed[id];
    if (successful.size() >= floor) continue;
    if (absent.contains(id)) {
      ++under_claimed;
      unheld.push_back(id);
      continue;
    }
    for (const auto& candidate : candidates_by_object[id]) {
      if (successful.size() >= floor) break;
      if (successful.contains(candidate.id) || bound.silent.contains(candidate.id)) continue;
      const auto within = std::min(_options.control_call, bound.remaining() / 2);
      if (within.count() <= 0) break;
      ++fallback_claims;
      const auto held = probe_on(candidate, id, within);
      if (!held) bound.silent.insert(candidate.id);
      if (!held.value_or(false)) continue;
      bool silent = false;
      if (retain_on(candidate, contract::RetentionClass::data, {id}, dot, writer, nullptr, bound.remaining, &silent)) successful.insert(candidate.id);
      if (silent) bound.silent.insert(candidate.id);
    }
    if (successful.size() < floor) ++under_claimed;
    if (successful.empty()) unheld.push_back(id);
  }
  // Macha's figures for every barrier (ds:881-887 at f0597a4).
  auto& observations = _context.observations();
  observations.record("claim.data_barrier_us", static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(_time.now() - started).count()));
  observations.add("claim.data_barrier.ids", ids.size());
  observations.add("claim.data_barrier.under_claimed", under_claimed);
  if (const auto total = since_ms(); total >= 250)
    _logger.debug("DATA retention barrier ids=" + std::to_string(ids.size()) + " nodes=" + std::to_string(batches.size()) +
                  " total_ms=" + std::to_string(total) + " scan_ms=" + std::to_string(scan_ms) + " short=" + std::to_string(short_ids.size()) +
                  " fallback_claims=" + std::to_string(fallback_claims) + " under_claimed=" + std::to_string(under_claimed) +
                  " silent=" + std::to_string(bound.silent.size()));
  out.given_up.assign(bound.silent.begin(), bound.silent.end());
  return out;
}

// The pull's transfers teach the network estimate, as Macha's (ds:2292-2295 at f0597a4).
bool DistributedStore::ensure_control_local(const ObjectId& id) {
  return _control_fetch.pull(id, [this](uint64_t bytes, std::chrono::steady_clock::duration elapsed) { note_network(bytes, elapsed); });
}

ControlLocal DistributedStore::ensure_control_local_in_turn(const ObjectId& id, std::chrono::milliseconds deadline) {
  return _control_fetch.pull_in_turn(id, deadline, [this](uint64_t bytes, std::chrono::steady_clock::duration elapsed) { note_network(bytes, elapsed); });
}

// Every peer asked at once, the work ended by the caller's deadline (deadline item 2, 2026-12-14:
// asked in turn, a one-way cut held the caller the per-peer bound once per peer).
ControlLocal DistributedStore::ensure_control_local(const ObjectId& id, std::chrono::milliseconds deadline) {
  return _control_fetch.fetch_within(id, deadline, dannan::sched::FrameType::speculative,
                                     [this](uint64_t bytes, std::chrono::steady_clock::duration elapsed) { note_network(bytes, elapsed); });
}

void DistributedStore::ensure_control_local(const ObjectId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                                            std::function<void(ControlLocal)> done) {
  auto shared = std::make_shared<std::function<void(ControlLocal)>>(std::move(done));
  const bool queued = submit([this, id, deadline, executor, shared] {
    auto local = ensure_control_local(id, deadline);
    boost::asio::post(executor, [shared, local = std::move(local)]() mutable { (*shared)(std::move(local)); });
  });
  if (!queued) {
    ControlLocal stopping;
    stopping.why = "the store is stopping";
    boost::asio::post(executor, [shared, stopping = std::move(stopping)]() mutable { (*shared)(std::move(stopping)); });
  }
}

bool DistributedStore::ensure_control_local_within(const ObjectId& id, std::chrono::milliseconds bound, dannan::sched::FrameType frame) {
  return _control_fetch.pull_within(id, bound, frame, [this](uint64_t bytes, std::chrono::steady_clock::duration elapsed) { note_network(bytes, elapsed); });
}

bool DistributedStore::offer_control_on(const NodeRecord& target, const std::vector<ObjectId>& ids, FrameType frame, ControlOffer& out,
                                        const std::function<std::chrono::milliseconds()>& remaining, const std::optional<contract::PutClaim>& claim,
                                        bool* silent) {
  // Ask the peer what it lacks before sending anything, so the cost scales
  // with what changed, not with the graph. A peer that cannot answer is sent
  // everything, unless it was to make a claim, bytes there would stand unclaimed,
  // or the offer is an owed one, which is made again.
  std::vector<ObjectId> missing;
  constexpr size_t probe_batch = 4096;
  for (size_t offset = 0; offset < ids.size(); offset += probe_batch) {
    const auto end = std::min(ids.size(), offset + probe_batch);
    const std::span<const ObjectId> chunk(ids.data() + offset, end - offset);
    const auto bound = remaining ? std::min(_options.control_call, remaining()) : _options.control_call;
    if (bound.count() <= 0) return false;
    const auto outcome = call_and_wait(target, message::have_control_objects, message::encode_control_question(chunk, claim, bound), FrameType::control, bound);
    try {
      if (!outcome.reply || outcome.reply->type != message::have_control_objects_reply) throw std::runtime_error(outcome_text(outcome));
      const auto present = message::decode_presence(outcome.reply->payload, chunk.size());
      for (size_t i = 0; i < chunk.size(); ++i)
        if (!present[i]) missing.push_back(chunk[i]);
    } catch (const std::exception& error) {
      if (silent && !outcome.reply) *silent = true;
      if (claim || silent) {
        _logger.debug("CONTROL presence probe peer=" + target.host + " error=" + error.what() + "; nothing sent");
        if (refused_as(outcome, "put_closed")) out.put_closed = true;
        return false;
      }
      _logger.debug("CONTROL presence probe peer=" + target.host + " error=" + error.what() + "; sending the whole graph");
      missing = ids;
      break;
    }
  }
  if (missing.size() != ids.size())
    _logger.debug("CONTROL graph peer=" + target.host + " referenced=" + std::to_string(ids.size()) + " missing=" + std::to_string(missing.size()));
  if (missing.empty()) return true;
  // Puts to a peer are pipelined within a quarter of what one connection
  // holds, since the graph shares the lane with health and commits.
  const size_t window = std::max<size_t>(1, std::min(dannan::net::max_pending_replies, dannan::net::max_outbound_messages) / 4);
  std::vector<Request> requests;
  std::vector<size_t> sizes;
  for (const auto& id : missing) {
    // Bytes are read only for what is sent.
    const auto bytes = _control.get(id);
    if (!bytes) return false;
    sizes.push_back(bytes->size());
    requests.push_back({target, message::put_control_object, message::encode_object(id, *bytes), frame});
  }
  const auto put_started = _time.now();
  const auto outcomes = call_all(_context.routes(), _executor, std::move(requests), window, _options.metadata_call, {}, &_calls, remaining);
  bool ok = true;
  uint64_t bytes_sent = 0;
  for (size_t i = 0; i < outcomes.size(); ++i) {
    if (outcomes[i].reply && outcomes[i].reply->type == dannan::net::message::ok) {
      bytes_sent += sizes[i];
      ++out.objects_sent;
    } else {
      _logger.debug("CONTROL object store peer=" + target.host + " error=" + outcome_text(outcomes[i]));
      if (silent && !outcomes[i].reply) *silent = true;
      ok = false;
    }
  }
  out.bytes_sent += bytes_sent;
  // One sample for the offer: its sends shared the link (Macha's ds:2197-2200).
  if (bytes_sent) note_network(bytes_sent, _time.now() - put_started);
  return ok;
}

ControlPush DistributedStore::push_control_to(const NodeRecord& target, std::span<const ObjectId> ids, uint64_t budget, std::chrono::milliseconds deadline) {
  ControlPush out;
  const auto ends = _time.now() + deadline;
  const std::function<std::chrono::milliseconds()> remaining = [this, ends] {
    return std::max(std::chrono::milliseconds(0), std::chrono::duration_cast<std::chrono::milliseconds>(ends - _time.now()));
  };
  const auto bound = std::min(_options.control_call, remaining());
  if (ids.empty() || bound.count() <= 0) return out;
  const auto question = call_and_wait(target, message::have_control_objects, message::encode_control_question(ids, std::nullopt), FrameType::control, bound);
  std::vector<ObjectId> lacking;
  try {
    if (!question.reply || question.reply->type != message::have_control_objects_reply) throw std::runtime_error(outcome_text(question));
    const auto present = message::decode_presence(question.reply->payload, ids.size());
    for (size_t i = 0; i < ids.size(); ++i)
      if (!present[i]) lacking.push_back(ids[i]);
  } catch (const std::exception& error) {
    _logger.debug("CONTROL repair probe peer=" + target.host + " error=" + error.what() + "; not sent");
    return out;
  }
  out.answered = true;
  // A window at a time, so each message says the time left when it goes.
  const size_t window = std::max<size_t>(1, std::min(dannan::net::max_pending_replies, dannan::net::max_outbound_messages) / 4);
  const auto keep = [&](size_t from) { out.left.assign(lacking.begin() + static_cast<std::ptrdiff_t>(from), lacking.end()); };
  for (size_t at = 0; at < lacking.size() && out.left.empty();) {
    const auto within = std::min(_options.metadata_call, remaining());
    if (within.count() <= 0) {
      keep(at);
      break;
    }
    std::vector<Request> requests;
    std::vector<CopySent> sent;
    std::vector<uint64_t> sizes;
    for (; at < lacking.size() && requests.size() < window; ++at) {
      if (out.bytes && out.bytes >= budget) {
        keep(at);
        break;
      }
      // One that has gone since it was listed is nobody's to send.
      const auto bytes = _control.get(lacking[at]);
      if (!bytes) continue;
      out.bytes += bytes->size();
      sizes.push_back(bytes->size());
      auto message = copy_message(target.id, contract::RetentionClass::control, lacking[at], *bytes, within, {});
      requests.push_back({target, message.type, std::move(message.payload), FrameType::speculative});
      sent.push_back(std::move(message.sent));
    }
    if (requests.empty()) continue;
    const auto started = _time.now();
    const auto outcomes = call_all(_context.routes(), _executor, std::move(requests), window, within, {}, &_calls, remaining);
    uint64_t landed = 0;
    for (size_t i = 0; i < outcomes.size(); ++i) {
      const auto copied = note_placed(sent[i], outcomes[i]);
      if (copied == Copied::held) {
        landed += sizes[i];
        ++out.objects_sent;
      } else if (copied == Copied::not_taken) {
        _logger.debug("CONTROL repair push peer=" + target.host + " object=" + to_string(sent[i].id) + " not taken: " + outcome_text(outcomes[i]));
        out.refused.push_back(sent[i].id);
      }
    }
    if (landed) note_network(landed, _time.now() - started);
  }
  return out;
}

ControlOffer DistributedStore::offer_control(const std::vector<ObjectId>& ids) { return offer_control(ids, _options.control_call + _options.metadata_call); }

void DistributedStore::offer_control(std::vector<ObjectId> ids, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                                     std::function<void(ControlOffer)> done, std::optional<contract::PutClaim> claim) {
  auto shared = std::make_shared<std::function<void(ControlOffer)>>(std::move(done));
  auto input = std::make_shared<std::vector<ObjectId>>(std::move(ids));
  const bool queued = submit([this, input, deadline, executor, shared, claim] {
    auto offered = offer_control(*input, deadline, claim);
    boost::asio::post(executor, [shared, offered = std::move(offered)]() mutable { (*shared)(std::move(offered)); });
  });
  if (!queued) boost::asio::post(executor, [shared]() mutable { (*shared)(ControlOffer{}); });
}

ControlOffer DistributedStore::offer_control(const std::vector<ObjectId>& input, std::chrono::milliseconds deadline,
                                             const std::optional<contract::PutClaim>& claim) {
  auto ids = input;
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  ControlOffer out;
  // Every call is placed within what is left of the caller's deadline (Ilmarinen's finding,
  // 2026-12-14: asked in turn, a one-way cut held the caller both call bounds per peer).
  const auto ends = _time.now() + deadline;
  // Claimed here first, then looked for: a copy a delete took before the claim is not held here.
  if (claim && !ids.empty()) {
    const auto claimed = claim_put(_data.claim_locks(), _claims, contract::RetentionClass::control, ids, *claim, _time, ends);
    out.put_closed = claimed == PutClaimed::closed;
    if (claimed != PutClaimed::stands) return out;
  }
  // What this node does not hold is not offered.
  if (std::any_of(ids.begin(), ids.end(), [&](const ObjectId& id) { return !_control.has(id); })) return out;
  const std::function<std::chrono::milliseconds()> remaining = [&] {
    return std::max(std::chrono::milliseconds(0), std::chrono::duration_cast<std::chrono::milliseconds>(ends - _time.now()));
  };
  const auto all = everyone();
  std::vector<NodeRecord> peers;
  std::set<NodeId> present;
  for (const auto& node : _context.nodes().active()) {
    if (!present.insert(node.id).second) continue;
    if (node.id == _self)
      ++out.held_by;
    else
      peers.push_back(node);
  }
  for (const auto& member : all)
    if (!present.contains(member)) out.absent.push_back(member);
  std::sort(out.absent.begin(), out.absent.end());
  if (ids.empty()) {
    out.held_by += peers.size();
    return out;
  }

  std::vector<bool> failed(peers.size(), false);
  try {
    // Every peer asked at once what it lacks, so the cost scales with what changed, not with
    // the graph. A peer that cannot answer is sent everything, while time is left.
    std::vector<std::vector<ObjectId>> missing(peers.size());
    {
      constexpr size_t probe_batch = 4096;
      std::vector<Request> requests;
      std::vector<std::pair<size_t, size_t>> asked;
      // All go at once. With nothing left call_all sends none of them.
      const auto bound = std::max(std::chrono::milliseconds(1), std::min(_options.control_call, remaining()));
      for (size_t p = 0; p < peers.size(); ++p)
        for (size_t offset = 0; offset < ids.size(); offset += probe_batch) {
          const auto end = std::min(ids.size(), offset + probe_batch);
          requests.push_back({peers[p], message::have_control_objects,
                              message::encode_control_question(std::span<const ObjectId>(ids.data() + offset, end - offset), claim, bound),
                              FrameType::control});
          asked.emplace_back(p, offset);
        }
      const auto outcomes =
          call_all(_context.routes(), _executor, std::move(requests), std::max<size_t>(1, asked.size()), _options.control_call, {}, &_calls, remaining);
      std::vector<bool> probed(peers.size(), true);
      for (size_t i = 0; i < outcomes.size(); ++i) {
        const auto [p, offset] = asked[i];
        if (!probed[p]) continue;
        const auto size = std::min(ids.size(), offset + probe_batch) - offset;
        try {
          if (!outcomes[i].reply || outcomes[i].reply->type != message::have_control_objects_reply) throw std::runtime_error(outcome_text(outcomes[i]));
          const auto held = message::decode_presence(outcomes[i].reply->payload, size);
          for (size_t k = 0; k < size; ++k)
            if (!held[k]) missing[p].push_back(ids[offset + k]);
        } catch (const std::exception& error) {
          _logger.debug("CONTROL presence probe peer=" + peers[p].host + " error=" + error.what() +
                        (claim ? "; not claimed, so not sent" : "; sending the whole graph"));
          probed[p] = false;
          if (const auto refusal = outcomes[i].reply ? dannan::net::refusal_of(*outcomes[i].reply) : std::nullopt;
              claim && refusal && refusal->code == "put_closed")
            out.put_closed = true;
        }
      }
      for (size_t p = 0; p < peers.size(); ++p) {
        // Bytes sent to a peer that did not say it claimed them would stand there unclaimed.
        if (!probed[p] && claim) {
          missing[p].clear();
          failed[p] = true;
          continue;
        }
        if (!probed[p]) missing[p] = ids;
        if (missing[p].size() != ids.size())
          _logger.debug("CONTROL graph peer=" + peers[p].host + " referenced=" + std::to_string(ids.size()) + " missing=" + std::to_string(missing[p].size()));
      }
    }

    // Puts to each peer are pipelined within a quarter of what one connection holds, since the
    // graph shares the lane with health and commits; the peers' puts interleaved, side by side.
    const size_t window = std::max<size_t>(1, std::min(dannan::net::max_pending_replies, dannan::net::max_outbound_messages) / 4);
    std::vector<Request> requests;
    std::vector<size_t> owner;
    std::vector<size_t> sizes;
    size_t longest = 0;
    for (const auto& lacking : missing) longest = std::max(longest, lacking.size());
    for (size_t k = 0; k < longest; ++k)
      for (size_t p = 0; p < peers.size(); ++p) {
        if (k >= missing[p].size() || failed[p]) continue;
        // Bytes are read only for what is sent.
        const auto bytes = _control.get(missing[p][k]);
        if (!bytes) {
          failed[p] = true;
          continue;
        }
        sizes.push_back(bytes->size());
        owner.push_back(p);
        requests.push_back({peers[p], message::put_control_object, message::encode_object(missing[p][k], *bytes), FrameType::speculative});
      }
    const auto put_started = _time.now();
    const auto outcomes =
        call_all(_context.routes(), _executor, std::move(requests), window * std::max<size_t>(1, peers.size()), _options.metadata_call, {}, &_calls, remaining);
    uint64_t bytes_sent = 0;
    for (size_t i = 0; i < outcomes.size(); ++i) {
      if (outcomes[i].reply && outcomes[i].reply->type == dannan::net::message::ok) {
        bytes_sent += sizes[i];
        ++out.objects_sent;
      } else {
        _logger.debug("CONTROL object store peer=" + peers[owner[i]].host + " error=" + outcome_text(outcomes[i]));
        failed[owner[i]] = true;
      }
    }
    out.bytes_sent += bytes_sent;
    // One sample for the offer: its sends shared the link (Macha's ds:2197-2200).
    if (bytes_sent) note_network(bytes_sent, _time.now() - put_started);
  } catch (const std::exception& error) {
    _logger.debug(std::string("CONTROL offer error=") + error.what());
    std::fill(failed.begin(), failed.end(), true);
  }
  for (size_t p = 0; p < peers.size(); ++p) {
    if (failed[p])
      out.given_up.push_back(peers[p].id);
    else
      ++out.held_by;
  }
  std::sort(out.given_up.begin(), out.given_up.end());
  // Short of everyone (away, cut off, or failing its puts): the rest is owed, and paid
  // as they return (contract 8).
  if (out.held_by < all.size()) {
    std::vector<ledger::ControlDebt> debts;
    for (const auto& id : ids) {
      ledger::ControlDebt debt;
      debt.id = id;
      debt.kind = ledger::ControlDebt::Kind::offer;
      // A number closed at a peer is over: the objects are owed, its claim is not.
      if (!out.put_closed) debt.put = claim;
      debts.push_back(std::move(debt));
    }
    note_control_owed(debts);
  }
  return out;
}

bool DistributedStore::retain_control(const std::vector<ObjectId>& ids, const contract::RetentionDot& dot, ClaimScope scope, const WriteScope& by) {
  return retain_control(ids, dot, scope, by, claim_bound()).held_here;
}

ControlClaim DistributedStore::retain_control(const std::vector<ObjectId>& input, const contract::RetentionDot& dot, ClaimScope scope, const WriteScope& by,
                                              std::chrono::milliseconds deadline) {
  ControlClaim out;
  // Every call is placed within what is left of the caller's deadline, and none once it has
  // passed (the coordinator's ruling, 2026-12-14: asked in turn, a one-way cut held a commit's
  // claim, and a store worker, the call bounds of every peer one after another).
  const auto ends = _time.now() + deadline;
  const std::function<std::chrono::milliseconds()> remaining = [&] {
    return std::max(std::chrono::milliseconds(0), std::chrono::duration_cast<std::chrono::milliseconds>(ends - _time.now()));
  };
  auto ids = input;
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  if (ids.empty()) {
    out.held_here = true;
    return out;
  }
  const auto writer = writer_of(by.principal, by.prefix);
  const size_t sought = scope == ClaimScope::here         ? 1
                        : scope == ClaimScope::every_node ? std::numeric_limits<size_t>::max()
                                                          : std::max<size_t>(1, _options.metadata_write_copies);
  const auto started = _time.now();
  auto active = _context.nodes().active();
  if (scope == ClaimScope::here) std::erase_if(active, [&](const NodeRecord& node) { return node.id != _self; });
  // Local first, then the nearest measured peer: this runs inside a writer's
  // commit.
  active = dannan::placement::order_commit_replicas(active, _self, [this](const NodeId& peer) { return _context.nodes().latency(peer); });
  // A claim asserts this node holds the object and peers' copies derive from
  // it. An object that cannot be made local now is not claimed here; its
  // holder's own head protects it.
  std::erase_if(ids, [&](const ObjectId& id) {
    const auto left = remaining();
    const bool local = left.count() > 0 ? ensure_control_local_within(id, left, FrameType::speculative) : _control.valid(id);
    if (!local) out.not_local.push_back(id);
    return !local;
  });
  if (ids.empty()) {
    out.held_here = true;
    return out;
  }

  const auto repeating = [&](const NodeRecord& target, const ObjectId& id) {
    if (scope == ClaimScope::every_node && _options.claim_repeat_trace) _options.claim_repeat_trace(target.id, id);
  };
  const auto put_graph_on = [&](const NodeRecord& target) {
    if (target.id == _self) {
      // Made young, so collection cannot race a commit that reuses an old orphan, and never written: a
      // copy removed since it was found here stays gone, and is claimed no more than one never found.
      const auto slot = admit_control();
      if (!slot) return false;
      for (const auto& id : ids) repeating(target, id);
      const auto gone = renew_control_here(ids);
      std::erase_if(ids, [&](const ObjectId& id) { return std::binary_search(gone.begin(), gone.end(), id); });
      out.not_local.insert(out.not_local.end(), gone.begin(), gone.end());
      std::sort(out.not_local.begin(), out.not_local.end());
      return true;
    }
    for (const auto& id : ids) repeating(target, id);
    ControlOffer sent;
    return offer_control_on(target, ids, FrameType::control, sent, remaining);
  };
  const auto claim_on = [&](const NodeRecord& target) {
    try {
      return put_graph_on(target) && retain_on(target, contract::RetentionClass::control, ids, dot, writer, nullptr, remaining);
    } catch (const std::exception& error) {
      _logger.debug("CONTROL retention claim peer=" + target.host + " error=" + error.what());
      return false;
    }
  };
  // A commit claims on a few nodes, not on the membership: what it falls short of its scope
  // is owed, under the same dot, and paid as members return (contract 8). The local claim is
  // the one that must hold, and is made first.
  size_t retained = 0;
  size_t tried = 0;
  bool local_retained = false;
  std::vector<NodeRecord> peers;
  for (const auto& candidate : active) {
    if (candidate.id != _self) {
      peers.push_back(candidate);
      continue;
    }
    ++tried;
    if (claim_on(candidate)) {
      ++retained;
      out.claimed_on.push_back(_self);
      local_retained = true;
    }
  }
  // Then the peers it still needs, nearest first, side by side: a wave of as many as it lacks,
  // and another from the next nearest for those that failed, while time is left.
  size_t next = 0;
  while (retained < sought && next < peers.size() && remaining().count() > 0) {
    const size_t lacking = sought == std::numeric_limits<size_t>::max() ? peers.size() : sought - retained;
    const size_t wave = std::min(lacking, peers.size() - next);
    std::vector<std::future<bool>> running;
    running.reserve(wave);
    for (size_t k = 0; k < wave; ++k) running.push_back(std::async(std::launch::async, [&claim_on, &target = peers[next + k]] { return claim_on(target); }));
    for (size_t k = 0; k < wave; ++k) {
      ++tried;
      if (running[k].get()) {
        ++retained;
        out.claimed_on.push_back(peers[next + k].id);
      } else {
        out.given_up.push_back(peers[next + k].id);
      }
    }
    next += wave;
  }
  std::sort(out.claimed_on.begin(), out.claimed_on.end());
  std::sort(out.given_up.begin(), out.given_up.end());
  if (scope != ClaimScope::here) {
    if (retained < std::min(sought, everyone().size())) {
      out.owed = true;
      dannan::net::Writer encoded;
      message::encode_principal(encoded, writer);
      const auto bytes = encoded.take();
      std::vector<ledger::ControlDebt> debts;
      for (const auto& id : ids) {
        ledger::ControlDebt debt;
        debt.id = id;
        debt.kind = ledger::ControlDebt::Kind::claim;
        debt.dot = dot;
        debt.sought = sought == std::numeric_limits<size_t>::max() ? ledger::ControlDebt::every_node : static_cast<uint32_t>(sought);
        debt.writer.assign(bytes.begin(), bytes.end());
        debts.push_back(std::move(debt));
      }
      note_control_owed(debts);
    }
  }
  if (const auto total = std::chrono::duration_cast<std::chrono::milliseconds>(_time.now() - started).count(); total >= 250)
    _logger.debug("CONTROL retention claim objects=" + std::to_string(ids.size()) + " sought=" + std::to_string(sought) + " tried=" + std::to_string(tried) +
                  " retained=" + std::to_string(retained) + " total_ms=" + std::to_string(total));
  out.held_here = local_retained;
  out.held_by = retained;
  return out;
}

void DistributedStore::retain(contract::RetentionClass type, std::vector<ObjectId> ids, contract::RetentionDot dot, WriteScope writer, ClaimScope scope,
                              boost::asio::any_io_executor executor, RetainDone done) {
  retain(type, std::move(ids), dot, std::move(writer), scope, claim_bound(), std::move(executor), std::move(done));
}

void DistributedStore::retain(contract::RetentionClass type, std::vector<ObjectId> ids, contract::RetentionDot dot, WriteScope writer, ClaimScope scope,
                              std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, RetainDone done) {
  auto job = [this, type, ids, dot, writer = std::move(writer), scope, deadline, executor, done]() {
    RetainOutcome outcome;
    try {
      if (type == contract::RetentionClass::data) {
        auto claim = retain_data(ids, dot, writer, deadline);
        outcome.unheld = std::move(claim.unheld);
        outcome.given_up = std::move(claim.given_up);
      } else {
        auto claim = retain_control(ids, dot, scope, writer, deadline);
        // The barrier lets a commit pass with every object dropped; a caller is told that
        // nothing was claimed, and which objects were not.
        std::vector<ObjectId> asked = ids;
        std::sort(asked.begin(), asked.end());
        asked.erase(std::unique(asked.begin(), asked.end()), asked.end());
        outcome.held_here = claim.held_here && (asked.empty() || claim.not_local.size() < asked.size());
        outcome.unheld = std::move(claim.not_local);
        outcome.given_up = std::move(claim.given_up);
        outcome.owed = claim.owed;
      }
      outcome.ran = true;
    } catch (const std::exception& error) {
      outcome.why = error.what();
    }
    boost::asio::post(executor, [done, outcome = std::move(outcome)] { done(outcome); });
  };
  if (!submit(std::move(job))) {
    RetainOutcome refused;
    refused.why = "the store is stopping";
    boost::asio::post(executor, [done = std::move(done), refused = std::move(refused)] { done(refused); });
  }
}

// ---- The instant delete ----------------------------------------------------

RemoveEvidence DistributedStore::remove(const std::vector<ObjectId>& input, const contract::RetentionClock& given, const WriteScope& scope,
                                        std::chrono::milliseconds deadline) {
  RemoveEvidence evidence;
  auto ids = input;
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  evidence.sought = ids;
  if (ids.empty()) {
    evidence.finished = true;
    return evidence;
  }
  // An entry with no node or no sequence observes nothing.
  contract::RetentionClock observed;
  for (const auto& [node, sequence] : given)
    if (node != NodeId{} && sequence) observed[node] = sequence;
  const auto writer = writer_of(scope.principal, scope.prefix);
  const auto call_deadline = deadline.count() > 0 ? std::min(deadline, _options.control_call) : _options.control_call;
  const auto every = [&](NodeRemoval& node, RemoveState state) {
    node.objects.clear();
    for (const auto& id : ids) node.objects.push_back({id, state, {}});
  };

  // This node first, checked as a peer checks: its scope, then its half.
  NodeRemoval local;
  local.node = _self;
  const auto decision = _context.identity().verify(writer.principal, writer.prefix);
  if (!decision.allowed) {
    local.why = decision.why;
    local.scope_generation = decision.generation;
    every(local, RemoveState::refused);
  } else if (const auto admitted =
                 admit_data(FrameType::loader, _options.extent_size, deadline.count() > 0 ? std::optional(call_deadline) : no_caller_deadline);
             !admitted) {
    local.why = "storage_busy: DATA admission busy or stopping";
    every(local, RemoveState::unreachable);
  } else {
    local.objects = remove_here({_data, _claims, _ledger, &_cache, _currency, _deletes}, ids, observed, &local.why);
  }
  evidence.nodes.push_back(std::move(local));

  // Every other node present: any may hold a copy or a claim (a fallback
  // that took a spilled write, a node that stopped hosting), and one that
  // holds neither answers absent.
  auto peers = _context.nodes().active();
  std::erase_if(peers, [&](const NodeRecord& node) { return node.id == _self; });
  std::sort(peers.begin(), peers.end(), [](const NodeRecord& a, const NodeRecord& b) { return a.id < b.id; });
  std::vector<Request> requests;
  struct Part {
    size_t peer = 0;
    size_t begin = 0;
    size_t end = 0;
  };
  std::vector<Part> parts;
  for (size_t p = 0; p < peers.size(); ++p)
    for (size_t begin = 0; begin < ids.size(); begin += message::max_remove_batch) {
      const auto end = std::min(ids.size(), begin + message::max_remove_batch);
      std::vector<ObjectId> part(ids.begin() + static_cast<std::ptrdiff_t>(begin), ids.begin() + static_cast<std::ptrdiff_t>(end));
      requests.push_back({peers[p], message::remove_objects, message::encode_remove({observed, std::move(part), writer, call_deadline}), FrameType::loader});
      parts.push_back({p, begin, end});
    }
  const auto outcomes = call_all(_context.routes(), _executor, std::move(requests), 16, call_deadline, {}, &_calls);
  std::vector<NodeRemoval> answers(peers.size());
  for (size_t p = 0; p < peers.size(); ++p) answers[p].node = peers[p].id;
  for (size_t i = 0; i < outcomes.size(); ++i) {
    auto& answer = answers[parts[i].peer];
    const auto unanswered = [&](RemoveState state, const std::string& why) {
      answer.why = why;
      for (size_t k = parts[i].begin; k < parts[i].end; ++k) answer.objects.push_back({ids[k], state, {}});
    };
    const auto& outcome = outcomes[i];
    if (!outcome.reply || outcome.reply->type != message::remove_objects_reply) {
      unanswered(RemoveState::unreachable, outcome_text(outcome));
      continue;
    }
    try {
      auto removal = message::decode_removal(outcome.reply->payload);
      if (removal.refused) {
        answer.scope_generation = removal.scope_generation;
        unanswered(RemoveState::refused, removal.why);
      } else {
        for (auto& object : removal.objects) answer.objects.push_back(std::move(object));
      }
    } catch (const std::exception& error) {
      unanswered(RemoveState::unreachable, std::string("undecodable answer: ") + error.what());
    }
  }
  for (auto& answer : answers) evidence.nodes.push_back(std::move(answer));

  // A member of an object's replication set that is not present: nothing is
  // known of its copy or its claims.
  std::map<NodeId, NodeRemoval> away;
  for (const auto& id : ids)
    for (const auto& member : replication_set(id)) {
      if (member.id == _self || std::any_of(peers.begin(), peers.end(), [&](const NodeRecord& peer) { return peer.id == member.id; })) continue;
      auto& node = away[member.id];
      node.node = member.id;
      node.why = "not present";
      node.objects.push_back({id, RemoveState::unreachable, {}, {}});
    }
  for (auto& [node, removal] : away) evidence.nodes.push_back(std::move(removal));
  evidence.finished = true;
  return evidence;
}

void DistributedStore::remove(std::vector<ObjectId> ids, contract::RetentionClock observed, WriteScope writer, std::chrono::milliseconds deadline,
                              boost::asio::any_io_executor executor, RemoveDone done) {
  auto job = [this, ids, observed, writer = std::move(writer), deadline, executor, done]() {
    RemoveEvidence evidence;
    try {
      evidence = remove(ids, observed, writer, deadline);
    } catch (const std::exception& error) {
      evidence.sought = ids;
      evidence.why = error.what();
    }
    boost::asio::post(executor, [done, evidence = std::move(evidence)] { done(evidence); });
  };
  if (!submit(std::move(job))) {
    RemoveEvidence refused;
    refused.sought = std::move(ids);
    refused.why = "the store is stopping";
    boost::asio::post(executor, [done = std::move(done), refused = std::move(refused)] { done(refused); });
  }
}

// ---- What nothing names ----------------------------------------------------

void DistributedStore::unreferenced(UnreferencedQuery query, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, UnreferencedDone done) {
  const auto older_than = query.older_than.value_or(std::chrono::milliseconds(0));
  auto job = [this, query = std::move(query), until = _time.now() + deadline, executor, done]() {
    UnreferencedEvidence evidence;
    try {
      evidence = unreferenced_here({_data, _claims, _ledger, &_cache, _currency}, query, [&]() -> std::optional<std::string> {
        if (_stopping.load(std::memory_order_acquire)) return "the store is stopping";
        if (_time.now() >= until) return "the deadline passed with the listing still running";
        return std::nullopt;
      });
    } catch (const std::exception& error) {
      evidence = {};
      evidence.older_than = query.older_than.value_or(std::chrono::milliseconds(0));
      evidence.why = error.what();
    }
    boost::asio::post(executor, [done, evidence = std::move(evidence)] { done(evidence); });
  };
  if (!submit(std::move(job))) {
    UnreferencedEvidence refused;
    refused.older_than = older_than;
    refused.why = "the store is stopping";
    boost::asio::post(executor, [done = std::move(done), refused = std::move(refused)] { done(refused); });
  }
}

// ---- Admission -------------------------------------------------------------

std::optional<DataAdmission> DistributedStore::admit_data(FrameType frame, uint64_t bytes, std::optional<std::chrono::milliseconds> wait,
                                                          std::atomic_bool* cancelled) const {
  return store::admit_data(_credit, _io, frame, bytes, wait, cancelled);
}

std::optional<IoReserve::Slot> DistributedStore::admit_control() const { return store::admit_control(_io, _options.admission_wait); }

dannan::net::CallWatch DistributedStore::peer_call_watch() const {
  dannan::net::CallWatch watch;
  watch.no_progress = _options.call_no_progress;
  return watch;
}

dannan::net::CallWatch DistributedStore::control_call_watch() const {
  dannan::net::CallWatch watch;
  watch.no_progress = _options.control_no_progress;
  return watch;
}

void DistributedStore::note_network(uint64_t bytes, std::chrono::steady_clock::duration elapsed) {
  // Background credit is spent an extent at a time, so the estimate must
  // reflect an extent's cost: a transfer under half an extent is round trip
  // and the far end's write, not bandwidth.
  const auto seconds = std::chrono::duration<double>(elapsed).count();
  if (!bytes || seconds <= 0.0 || bytes < _options.extent_size / 2) return;
  // However a sample was taken, it cannot carry the estimate past a link this node could
  // have, nor raise it more than fourfold at once: one bad sample is a slow rise, never a
  // thousandfold jump (live-a, 2026-11-21: 10 MiB/s to 20 GiB/s in one step).
  constexpr double ceiling = 10e9 / 8;  // 10 Gbit/s, in bytes a second
  const double old = _network_bps.load(std::memory_order_relaxed);
  double sample = std::min(static_cast<double>(bytes) / seconds, ceiling);
  if (old > 0.0) sample = std::min(sample, old * 4.0);
  _network_bps.store(old > 0.0 ? old * 0.80 + sample * 0.20 : sample, std::memory_order_relaxed);
}

// ---- Validated presence, every node, deletes ---------------------------------

std::map<ObjectId, bool> DistributedStore::valid_on(const NodeRecord& target, const std::vector<ObjectId>& ids) { return valid_by(target, ids, std::nullopt); }

std::map<ObjectId, bool> DistributedStore::valid_on(const NodeRecord& target, const std::vector<ObjectId>& ids, std::chrono::milliseconds deadline) {
  return valid_by(target, ids, _time.now() + deadline);
}

std::map<ObjectId, bool> DistributedStore::valid_by(const NodeRecord& target, const std::vector<ObjectId>& ids,
                                                    std::optional<dannan::contract::TimePoint> until) {
  std::map<ObjectId, bool> out;
  if (target.id == _self) {
    for (const auto& id : ids) {
      if (until && _time.now() >= *until) break;
      const auto admitted = admit_data(FrameType::speculative, _options.extent_size, left_of(until));
      if (admitted) out[id] = _data.valid(id);
    }
    return out;
  }
  std::vector<Request> requests;
  std::vector<std::vector<ObjectId>> chunks;
  for (size_t offset = 0; offset < ids.size(); offset += message::max_valid_batch) {
    chunks.emplace_back(ids.begin() + static_cast<std::ptrdiff_t>(offset),
                        ids.begin() + static_cast<std::ptrdiff_t>(std::min(ids.size(), offset + message::max_valid_batch)));
    requests.push_back({target, message::have_valid_objects, message::encode_ids(chunks.back()), FrameType::speculative});
  }
  std::function<std::chrono::milliseconds()> remaining;
  if (until) remaining = [&] { return *left_of(until); };
  const auto outcomes = call_all(_context.routes(), _executor, std::move(requests), chunks.size(), _options.presence_call, {}, &_calls, remaining);
  for (size_t i = 0; i < chunks.size(); ++i) {
    const auto& outcome = outcomes[i];
    if (!outcome.reply) _logger.debug("repair presence batch peer=" + target.host + " error=" + outcome_text(outcome));
    if (!outcome.reply || outcome.reply->type != message::have_valid_objects_reply) continue;
    try {
      const auto answers = message::decode_validity(outcome.reply->payload, chunks[i].size());
      for (size_t j = 0; j < answers.size(); ++j)
        if (answers[j] != message::Validity::cannot_say) out[chunks[i][j]] = answers[j] == message::Validity::intact;
    } catch (const std::exception& error) {
      _logger.debug("repair presence batch peer=" + target.host + " error=" + error.what());
    }
  }
  return out;
}

size_t DistributedStore::replicate_all(const ObjectId& id, std::span<const uint8_t> data, bool foreground) {
  size_t success = 0;
  const auto frame = foreground ? FrameType::foreground : FrameType::speculative;
  for (const auto& target : hosting(_context.nodes().active())) {
    try {
      if (put_on(target, id, data, ledger::PutClasses::written(""), frame)) ++success;
    } catch (const std::exception& error) {
      _logger.debug("universal object write " + target.host + ": " + error.what());
    }
  }
  return success;
}

SpreadEvidence DistributedStore::replicate_all(const ObjectId& id, std::span<const uint8_t> data, std::chrono::milliseconds deadline, bool foreground) {
  const std::optional<dannan::contract::TimePoint> until = _time.now() + deadline;
  const auto frame = foreground ? FrameType::foreground : FrameType::speculative;
  SpreadEvidence evidence;
  std::optional<NodeRecord> here;
  std::vector<NodeRecord> asked;
  std::vector<Request> requests;
  for (const auto& target : hosting(_context.nodes().active())) {
    if (target.id == _self) {
      here = target;
      continue;
    }
    asked.push_back(target);
    requests.push_back(
        {target, message::put_object, message::encode_object(id, data, std::nullopt, _context.buffers()->take(data.size() + message::object_overhead)), frame});
  }
  std::vector<uint64_t> claims;
  for (const auto& target : asked) claims.push_back(owe_placed(target.id, contract::RetentionClass::data, id));
  const auto take_here = [&] {
    if (!here) return;
    try {
      if (put_on(*here, id, data, ledger::PutClasses::written(""), frame, left_of(until)))
        evidence.done.push_back(_self);
      else
        evidence.refused.emplace(_self, "this node did not take it: no admission in time, no room, or out of scope");
    } catch (const std::exception& error) {
      evidence.refused.emplace(_self, error.what());
    }
  };
  const auto outcomes = call_all(
      _context.routes(), _executor, std::move(requests), asked.size(), _options.object_transfer_call, peer_call_watch(), &_calls,
      [&] { return *left_of(until); }, take_here);
  for (size_t i = 0; i < asked.size(); ++i) note_placed(asked[i].id, contract::RetentionClass::data, id, claims[i], outcomes[i]);
  note_spread(evidence, asked, outcomes);
  if (foreground) {
    // As put_on notes a foreground copy's bytes.
    for (const auto& outcome : outcomes)
      if (outcome.reply) _activity.note(frame, data.size());
  }
  return evidence;
}

SpreadEvidence DistributedStore::erase_all(const ObjectId& id, std::chrono::milliseconds deadline) {
  const std::optional<dannan::contract::TimePoint> until = _time.now() + deadline;
  SpreadEvidence evidence;
  bool here = false;
  std::vector<NodeRecord> asked;
  std::vector<Request> requests;
  for (const auto& target : _context.nodes().active()) {
    if (target.id == _self) {
      here = true;
      continue;
    }
    asked.push_back(target);
    requests.push_back({target, message::delete_object, message::encode_id(id), FrameType::speculative});
  }
  const auto erase_here = [&] {
    if (!here) return;
    try {
      (void)_cache.remove(id);
      const auto admitted = admit_data(FrameType::speculative, _options.extent_size, left_of(until));
      if (!admitted) {
        evidence.refused.emplace(_self, "this node's devices admitted no delete by the deadline");
        return;
      }
      // The claim check marks the object for the delete.
      const auto deletion = _data.claim_locks().deletion(id, [&] { return _claims.retained(contract::RetentionClass::data, id); });
      if (deletion.claimed()) {
        evidence.refused.emplace(_self, "object has an active retention claim");
        return;
      }
      (void)_data.remove(id);
      evidence.done.push_back(_self);
    } catch (const std::exception& error) {
      evidence.refused.emplace(_self, error.what());
    }
  };
  const auto outcomes = call_all(
      _context.routes(), _executor, std::move(requests), asked.size(), _options.delete_call, control_call_watch(), &_calls, [&] { return *left_of(until); },
      erase_here);
  note_spread(evidence, asked, outcomes);
  return evidence;
}

void DistributedStore::erase_all(const ObjectId& id) {
  for (const auto& target : _context.nodes().active()) {
    try {
      if (target.id == _self) {
        const auto admitted = admit_data(FrameType::speculative, _options.extent_size, no_caller_deadline);
        if (admitted) {
          // The claim check marks the object for the delete.
          const auto deletion = _data.claim_locks().deletion(id, [&] { return _claims.retained(contract::RetentionClass::data, id); });
          if (!deletion.claimed()) (void)_data.remove(id);
        }
        (void)_cache.remove(id);
      } else {
        (void)call_and_wait(target, message::delete_object, message::encode_id(id), FrameType::speculative, _options.delete_call, control_call_watch());
      }
    } catch (const std::exception& error) {
      _logger.debug("object delete " + target.host + ": " + error.what());
    }
  }
}

std::optional<std::chrono::milliseconds> DistributedStore::left_of(const std::optional<dannan::contract::TimePoint>& until) const {
  if (!until) return no_caller_deadline;
  return std::max(std::chrono::milliseconds(0), std::chrono::ceil<std::chrono::milliseconds>(*until - _time.now()));
}

bool DistributedStore::ensure_local(const ObjectId& id, bool foreground) {
  ReadOptions options;
  options.frame = foreground ? FrameType::foreground : FrameType::speculative;
  return make_local(id, options, std::nullopt).held;
}

DataLocal DistributedStore::ensure_local(const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline) {
  options.deadline = deadline;
  return make_local(id, options, _time.now() + deadline);
}

void DistributedStore::ensure_local(const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                                    std::function<void(DataLocal)> done) {
  auto shared = std::make_shared<std::function<void(DataLocal)>>(std::move(done));
  const auto until = _time.now() + deadline;
  options.deadline = deadline;
  const bool queued = submit([this, id, options = std::move(options), until, executor, shared] {
    auto local = make_local(id, options, until);
    boost::asio::post(executor, [shared, local = std::move(local)]() mutable { (*shared)(std::move(local)); });
  });
  if (!queued) {
    DataLocal stopping;
    stopping.why = "the store is stopping";
    boost::asio::post(executor, [shared, stopping = std::move(stopping)]() mutable { (*shared)(std::move(stopping)); });
  }
}

DataLocal DistributedStore::make_local(const ObjectId& id, const ReadOptions& options, std::optional<dannan::contract::TimePoint> until) {
  DataLocal out;
  const auto late = [&] { return until && _time.now() >= *until; };
  const auto held = [&] {
    out.held = true;
    out.given_up.clear();
    out.absent.clear();
    out.claimed = false;
    return out;
  };
  const auto failed = [&](std::string_view why) {
    out.why = options.cancelled && options.cancelled->load(std::memory_order_relaxed) ? "cancelled" : late() ? "the deadline passed" : std::string(why);
    return out;
  };
  const auto keep = [&](std::span<const uint8_t> bytes, const ledger::PutClasses& classes, const std::optional<NodeId>& source) {
    const auto left = left_of(until);
    if (!adopt_claims(id, source, left ? std::min(*left, claim_bound()) : claim_bound())) return false;
    const auto admitted = admit_data(options.frame, bytes.size(), left_of(until), options.cancelled.get());
    if (!admitted || !_data.put(id, bytes, said_or_known(id, classes))) return false;
    _context.events().notify(_storage_event);
    note_acknowledged(id, _self);
    return true;
  };
  AbsenceRounds rounds;
  while (true) {
    if (late()) return failed({});
    bool missed = false;
    {
      const auto admitted = admit_data(options.frame, _options.extent_size, left_of(until), options.cancelled.get());
      if (!admitted) return failed("this node's storage is busy");
      const bool every_backend = _data.every_backend_online();
      if (_data.valid(id)) return held();
      missed = every_backend && _data.every_backend_online();
    }
    if (const auto cached = _cache.get(id); cached && keep(*cached, {}, std::nullopt)) return held();
    if (late()) return failed({});
    auto read = get_remote(id, options, false, until);
    out.given_up = read.given_up;
    if (read.object) {
      if (keep(read.object->bytes, read.object->classes, read.served_by)) return held();
      out.absent.clear();
      out.claimed = false;
      return failed("this node could not store it, or could not learn its claims");
    }
    bool again = false;
    if (options.settle_absence) {
      add_own_absence(id, missed, read);
      again =
          rounds.take(read.absent, read.claimed) && !late() && !_stopping.load() && !(options.cancelled && options.cancelled->load(std::memory_order_relaxed));
      rounds.tell(out);
    }
    if (!again) return failed(read.answer == FetchAnswer::not_found ? "no node present holds it" : "no node that answered could supply it");
  }
}

// ---- Repair ----------------------------------------------------------------

void DistributedStore::trace_repair(const std::string& detail) const {
  if (_options.repair_trace) _options.repair_trace("repair", detail);
}

void DistributedStore::time_repair(const std::string& event) const {
  if (_options.repair_timing) _options.repair_timing(event);
}

void DistributedStore::note_unsourceable(const ObjectId& id) {
  const auto total = _repair->pull_unsourceable.fetch_add(1, std::memory_order_relaxed) + 1;
  bool warn = false;
  {
    Lock lock(_repair->sample_mutex);
    auto& sample = _repair->unsourceable_sample;
    if (std::find(sample.begin(), sample.end(), id) == sample.end()) {
      sample.push_back(id);
      while (sample.size() > RepairState::sample_size) sample.pop_front();
    }
    // At most one warning a minute: a lost node can leave many objects
    // missing at once. The counter is the measure.
    const auto now = _time.now();
    if (!_repair->unsourceable_logged || now - *_repair->unsourceable_logged >= std::chrono::minutes(1)) {
      _repair->unsourceable_logged = now;
      warn = true;
    }
  }
  if (warn)
    _logger.warn("repair cannot source an object this node should own object=" + to_string(id) + " unsourceable_total=" + std::to_string(total) +
                 "; the live namespace references it and no peer would supply it");
}

void DistributedStore::note_local_unreadable(const ObjectId& id) {
  const auto total = _repair->local_unreadable.fetch_add(1, std::memory_order_relaxed) + 1;
  bool warn = false;
  {
    Lock lock(_repair->sample_mutex);
    // At most one warning a minute, as for an object no peer would supply.
    const auto now = _time.now();
    if (!_repair->unreadable_logged || now - *_repair->unreadable_logged >= std::chrono::minutes(1)) {
      _repair->unreadable_logged = now;
      warn = true;
    }
  }
  if (warn)
    _logger.warn("repair found a local object it cannot read back object=" + to_string(id) + " local_unreadable_total=" + std::to_string(total) +
                 "; the store listed it but the read failed");
}

RepairDiagnostics DistributedStore::repair_diagnostics() const {
  RepairDiagnostics out;
  const auto& state = *_repair;
  out.pull_unsourceable = state.pull_unsourceable.load(std::memory_order_relaxed);
  out.local_unreadable = state.local_unreadable.load(std::memory_order_relaxed);
  out.push_examined = state.push_examined.load(std::memory_order_relaxed);
  out.pull_examined = state.pull_examined.load(std::memory_order_relaxed);
  out.pulls_listed = state.pulls_listed.load(std::memory_order_relaxed);
  out.pulls_due = state.pulls_due.load(std::memory_order_relaxed);
  out.bytes_transferred = state.bytes.load(std::memory_order_relaxed);
  out.passes_completed = state.passes.load(std::memory_order_relaxed);
  out.push_phase_complete = state.push_phase_complete.load(std::memory_order_relaxed);
  out.copies_pushed = state.pushed_copies.load(std::memory_order_relaxed);
  out.copies_pulled = state.pulled_copies.load(std::memory_order_relaxed);
  out.local_drops = state.local_drops.load(std::memory_order_relaxed);
  out.offer_bytes = state.offer_bytes.load(std::memory_order_relaxed);
  out.in_flight = state.flying();
  Lock lock(state.sample_mutex);
  out.unsourceable_sample.assign(state.unsourceable_sample.begin(), state.unsourceable_sample.end());
  return out;
}

RepairResult DistributedStore::repair_drain(std::chrono::milliseconds deadline) {
  RepairResult result;
  result.complete = false;
  auto& state = *_repair;
  {
    Lock lock(state.window_mutex);
    // On the node's time, looked at each second at least, as the ticket waits are.
    const auto until = _time.now() + deadline;
    while (state.in_flight != 0 && _time.now() < until) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - _time.now());
      (void)state.window_changed.wait_for(lock.native(), std::clamp(left, std::chrono::milliseconds(1), std::chrono::milliseconds(1000)),
                                          [&]() DANNAN_REQUIRES(state.window_mutex) { return state.in_flight == 0; });
    }
  }
  settle_repair(result);
  finish_repair_pass(result);
  report_repair(result);
  return result;
}

void DistributedStore::settle_repair(RepairResult& result) {
  auto& state = *_repair;
  std::vector<RepairLanded> landed;
  {
    Lock lock(state.window_mutex);
    landed.swap(state.landed);
  }
  std::stable_sort(landed.begin(), landed.end(), [](const RepairLanded& a, const RepairLanded& b) { return a.seq < b.seq; });
  const auto now = _time.now();
  for (auto& item : landed) {
    if (item.pull) {
      state.moving.erase(item.id);
      state.fetching.erase(item.id);
      if (item.again) {
        state.pull_again.push_back(item.id);
      } else if (item.ok) {
        // Paid for as it lands: its size is known only then.
        result.bytes_transferred += item.bytes;
        result.credit_spent += item.bytes;
        state.pull_retries.erase(item.id);
        trace_repair("pull " + to_string(item.id) + " fetched");
      } else if (item.answer == FetchAnswer::not_found) {
        // Should own it, not here, not cached, and every peer present that
        // might hold it says it does not.
        note_unsourceable(item.id);
        ++result.pull_unsourceable;
        state.pull_retries.erase(item.id);
        trace_repair("pull " + to_string(item.id) + " unsourceable");
      } else {
        state.retry_later(state.pull_retries, item.id, now);
        trace_repair("pull " + to_string(item.id) + " try-later");
      }
      continue;
    }
    auto& plan = *item.plan;
    trace_repair("push " + to_string(plan.id) + " to " + dannan::identity::to_string(item.peer) + (item.ok ? " delivered" : item.over ? " over" : " failed"));
    if (item.ok) {
      result.bytes_transferred += item.bytes;
      state.pushed.insert({item.peer, plan.id});
      plan.keepers.insert(item.peer);
    } else if (item.over) {
      state.let_go.insert({item.peer, plan.id});
      ++plan.let_go;
    } else {
      plan.failed = true;
    }
    if (plan.outstanding) --plan.outstanding;
    if (!plan.outstanding) {
      state.moving.erase(plan.id);
      finish_push(plan, result);
    }
  }
}

void DistributedStore::finish_push(RepairPlan& plan, RepairResult& result) {
  auto& state = *_repair;
  if (plan.failed) {
    // Sent again first, from the next step.
    if (std::find(state.redo.begin(), state.redo.end(), plan.id) == state.redo.end()) state.redo.push_back(plan.id);
    return;
  }
  if ((plan.undecided || plan.deferred) && plan.keepers.size() + plan.let_go < plan.target)
    state.retry_later(state.push_retries, plan.id, _time.now());
  else
    state.push_retries.erase(plan.id);
  // No owner known means nowhere it is kept, not every owner keeping
  // it: the copy stays until a host is known.
  if (plan.named && !plan.unreadable && plan.target > 0 && plan.keepers.size() >= plan.target && !plan.keepers.contains(_self) &&
      !_claims.retained(contract::RetentionClass::data, plan.id)) {
    const uint64_t extent = std::max<uint64_t>(1, _options.extent_size);
    const auto admitted = admit_data(FrameType::speculative, extent, no_caller_deadline);
    if (admitted) {
      // A claim may have come in the wait: asked again here, where it also marks the object for the delete.
      const auto deletion = _data.claim_locks().deletion(plan.id, [&] { return _claims.retained(contract::RetentionClass::data, plan.id); });
      if (!deletion.claimed() && _data.remove(plan.id)) {
        state.local_drops.fetch_add(1, std::memory_order_relaxed);
        trace_repair("drop-local " + to_string(plan.id));
      }
    }
  }
  if (!plan.retrying) ++result.push_examined;
}

void DistributedStore::finish_repair_pass(RepairResult& result) {
  auto& state = *_repair;
  state.push_phase_complete.store(state.walk_complete, std::memory_order_relaxed);
  // A pass ends once its walk has, and everything it started has landed and been
  // applied, and every copy that did not arrive has been sent again.
  if (!state.walk_complete || !state.redo.empty() || !state.pull_again.empty() || !state.quiet()) return;
  const auto now = _time.now();
  const bool can_store = _data.online_backends() > 0;
  if (state.settled) {
    // What was due has been done, and the lists are as the last pass left them.
    result.complete = true;
    result.retry_in = state.retry_in(now, can_store);
    return;
  }
  // A pass a list changed under may have passed objects before they were
  // listed: another runs rather than report settled. So does one the members changed under.
  result.complete = !state.spans_change && !state.place_moved;
  state.passes.fetch_add(1, std::memory_order_relaxed);
  // The next pass is over everything listed again, what this one passed before a
  // list changed included.
  if (!state.passed.empty()) state.requeue = true;
  state.passed.clear();
  state.queue_at = 0;
  if (result.complete)
    state.settle(now);
  else
    state.unsettle();
  state.spans_change = false;
  state.place_moved = false;
  state.adverts_moved = false;
  state.overflowed = false;
  result.retry_in = state.retry_in(now, can_store);
}

void DistributedStore::repair_landed(const RepairLanding& landing) {
  if (landing.drained) _context.events().notify(_storage_event);
}

void DistributedStore::fetch_many_from(NodeRecord peer, std::vector<ObjectId> ids, uint64_t seq, uint64_t extent, uint64_t allowance) {
  time_repair("fetch " + std::to_string(seq) + " asked " + std::to_string(ids.size()));
  auto payload = message::encode_ids(ids);
  _context.routes().call(
      peer, message::get_objects, std::move(payload), FrameType::speculative, _options.object_transfer_call, _executor,
      [weak = std::weak_ptr<Shared>(_shared), peer, ids = std::move(ids), seq, extent, allowance](CallOutcome outcome) {
        const auto shared = weak.lock();
        if (!shared) return;
        ReadLock alive(shared->alive);
        auto* store = shared->store;
        if (!store) return;
        store->time_repair("fetch " + std::to_string(seq) + " answered " + std::to_string(outcome.reply ? outcome.reply->payload.size() : 0));
        // The objects are stored from the reply itself, each sealed where it arrived:
        // the reply, with its retained memory, is the only buffer of the extent, and it
        // goes back to the node's pool once the last object in it is stored.
        std::shared_ptr<dannan::net::Message> reply;
        std::vector<message::FetchedView> objects;
        if (outcome.reply && outcome.reply->type == message::get_objects_reply) {
          reply = std::shared_ptr<dannan::net::Message>(new dannan::net::Message(std::move(*outcome.reply)),
                                                        [pool = store->_context.buffers()](dannan::net::Message* done) {
                                                          pool->give(std::move(done->payload));
                                                          delete done;
                                                        });
          try {
            objects = message::decode_fetched_view(reply->payload, ids.size());
          } catch (const std::exception& error) {
            store->_logger.debug("repair fetch peer=" + peer.host + " error=" + error.what());
          }
        } else {
          store->_logger.debug("repair fetch peer=" + peer.host + " error=" + outcome_text(outcome));
        }
        uint64_t brought = 0;
        for (const auto& object : objects) brought += object.data.size();
        auto job = [store, peer, ids, reply = std::move(reply), objects = std::move(objects), seq, extent, allowance, brought]() mutable {
          std::vector<RepairLanded> landed;
          std::vector<ObjectId> left;
          bool stored = false;
          // What it left is asked for again now, on this fetch's extent, while the
          // credit set aside covers another extent and the store is not stopping.
          const bool again_now = allowance >= extent && !store->_stopping.load(std::memory_order_relaxed);
          std::vector<ObjectId> whole;
          std::vector<bool> storable(ids.size(), false);
          for (size_t i = 0; i < ids.size() && i < objects.size(); ++i) {
            storable[i] = objects[i].as == message::Fetched::sent && object_id(objects[i].data) == ids[i];
            if (storable[i]) whole.push_back(ids[i]);
          }
          const auto claimed = whole.empty() ? 0 : store->adopt_claims(peer, whole, store->claim_bound());
          size_t nth = 0;
          for (size_t i = 0; i < ids.size(); ++i) {
            RepairLanded item;
            item.seq = seq;
            item.id = ids[i];
            item.pull = true;
            if (i < objects.size() && objects[i].as == message::Fetched::left) {
              if (again_now) {
                left.push_back(ids[i]);
                continue;
              }
              item.again = true;
            } else if (storable[i] && nth++ < claimed) {
              if (const auto admitted = store->admit_data(FrameType::speculative, objects[i].data.size(), store->_options.data_wait)) {
                const auto at = static_cast<size_t>(objects[i].data.data() - reply->payload.data());
                if (store->_data.put_in_place(ids[i], std::span<uint8_t>(reply->payload).subspan(at, objects[i].data.size()),
                                              objects[i].classes.value_or(of_stored_kind()))) {
                  item.ok = true;
                  item.answer = FetchAnswer::ok;
                  item.bytes = objects[i].data.size();
                  store->_repair->pulled_copies.fetch_add(1, std::memory_order_relaxed);
                  store->note_acknowledged(ids[i], store->_self);
                  stored = true;
                }
              }
            }
            // Anything else (absent here, unavailable, damaged, no answer, its claims
            // not learnt) is tried again alone, which asks every owner.
            landed.push_back(std::move(item));
          }
          if (stored) store->_context.events().notify(store->_storage_event);
          store->time_repair("fetch " + std::to_string(seq) + " stored");
          // The reply goes back to the pool before its extent leaves the window, so a
          // drained window holds no buffer of it.
          objects.clear();
          reply.reset();
          if (left.empty()) {
            store->repair_landed(store->_repair->land_all(extent, brought, extent, std::move(landed)));
            return;
          }
          // The extent stays in the window for the fetch that follows; what landed is
          // applied by the owner's next step as before, and what is still moving stays
          // marked moving.
          store->repair_landed(store->_repair->land_all(0, brought, extent, std::move(landed)));
          if (left.size() == ids.size()) {
            // Nothing came: asking again at once would only repeat it.
            std::vector<RepairLanded> again;
            for (const auto& id : left) {
              RepairLanded item;
              item.seq = seq;
              item.id = id;
              item.pull = true;
              item.again = true;
              again.push_back(std::move(item));
            }
            store->repair_landed(store->_repair->land_all(extent, 0, extent, std::move(again)));
            return;
          }
          store->fetch_many_from(peer, std::move(left), seq, extent, allowance - extent);
        };
        (void)store->submit(std::move(job));
      },
      peer_call_watch());
}

void DistributedStore::report_repair(RepairResult& result) {
  auto& state = *_repair;
  state.push_examined.fetch_add(result.push_examined, std::memory_order_relaxed);
  state.pull_examined.fetch_add(result.pull_examined, std::memory_order_relaxed);
  state.bytes.fetch_add(result.bytes_transferred, std::memory_order_relaxed);
  state.offer_bytes.fetch_add(result.offer_bytes, std::memory_order_relaxed);
  result.in_flight = state.flying();
  state.publish_pulls(_time.now());
}

RepairResult DistributedStore::repair_step(const RepairLists& lists, uint64_t byte_budget, RepairWindow window, const std::function<bool()>& should_yield) {
  RepairResult result;
  result.complete = false;
  auto& state = *_repair;
  // What landed since the last step first; the pulls among it are paid for now.
  settle_repair(result);
  // What this step has spent of `byte_budget`, a pull counted at an extent until it
  // lands.
  uint64_t spent = result.credit_spent;
  const uint64_t limit = std::max<uint64_t>(1, window.bytes);
  {
    Lock lock(state.window_mutex);
    state.window = limit;
  }
  const auto now = _time.now();
  // A peer arriving or leaving, or a disk coming or going, can settle what
  // was waiting: every retry is due at once.
  if (const auto epoch = (_context.events().count(dannan::status::NodeEvents::topology) << 8) + _data.online_backends(); epoch != state.retry_epoch) {
    state.retry_epoch = epoch;
    for (auto* retries : {&state.pull_retries, &state.push_retries})
      for (auto& [id, retry] : *retries) retry = {now, RepairState::retry_first};
    if (state.queue_at) state.adverts_moved = true;
    if (state.settled) state.rest_until = std::min(state.rest_until, now + RepairState::advert_rest);
  }
  const auto place = (_context.events().count(dannan::status::NodeEvents::membership) << 8) + _data.online_backends();
  const bool place_moved = place != state.place_epoch;
  state.place_epoch = place;
  // Nothing referenced is known, and an owner is to say: there is nothing to repair towards.
  const bool everything = static_cast<bool>(lists.unnamed);
  if (!lists.inventory && !everything) {
    result.complete = state.quiet();
    report_repair(result);
    return result;
  }
  const auto named = lists.inventory ? lists.inventory->lookup(contract::RetentionClass::data) : contract::IdLookup();
  // What counts, asked of each object as it is planned: with no owner, all but what the claims let go.
  const auto live = everything ? contract::IdLookup([&](const ObjectId& id) { return named.contains(id) || lists.unnamed(id); }) : named;

  // One queue of transfers, the object with fewest copies first, whichever way its
  // bytes travel (the repair redesign, stage 2: TODO/2026-11-16-repair-redesign.md).
  // A push is an object this node holds that a peer which answered lacks (the maintainer,
  // 2026-11-14: "push to the peers that answered"; a peer the survey did not settle is
  // neither a keeper nor sent a copy); a pull is one this node should own and lacks.
  // Diff only: the lists are the survey's, nothing walks the store or probes a peer.
  const auto* lacks = lists.lacks.get();
  const auto generation = lists.inventory ? lists.inventory->generation() : 0;
  static const std::vector<ObjectId> nothing;
  const auto& pull_list = lists.pull ? *lists.pull : nothing;
  const bool relisted = lists.lacks != state.push_source || generation != state.push_generation || everything != state.push_everything ||
                        lists.pull != state.pull_source || lists.holds != state.holds_source;
  if (relisted || state.requeue) {
    if (relisted && (state.queue_at || !state.passed.empty())) {
      // A list changed under a pass: what it passed may have changed, so another pass
      // follows; and what it passed is not passed again in this one (each object
      // passed again would be sent again), while what is new to it is met in order.
      state.spans_change = true;
      for (size_t i = 0; i < state.queue_at; ++i) state.passed.push_back(state.queue[i].id);
      std::sort(state.passed.begin(), state.passed.end());
    }
    state.requeue = false;
    // Lists of everything held stand whatever the inventory's generation: what was sent since is still known held.
    if (lists.lacks != state.push_source || everything != state.push_everything || (!everything && generation != state.push_generation)) {
      state.pushed.clear();
      state.let_go.clear();
    }
    state.push_source = lists.lacks;
    state.push_generation = generation;
    state.push_everything = everything;
    state.pull_source = lists.pull;
    state.holds_source = lists.holds;
    state.listed = lacks && lacks->everything == everything && (everything || lacks->generation == generation);
    // Every id of every peer's list, with how many peers list it.
    const auto counted = [](const std::map<NodeId, std::shared_ptr<const std::vector<ObjectId>>>& by_peer) {
      std::vector<ObjectId> all;
      for (const auto& [peer, ids] : by_peer) all.insert(all.end(), ids->begin(), ids->end());
      std::sort(all.begin(), all.end());
      std::vector<std::pair<ObjectId, uint32_t>> out;
      for (const auto& id : all) {
        if (!out.empty() && out.back().first == id)
          ++out.back().second;
        else
          out.emplace_back(id, 1);
      }
      return out;
    };
    state.queue.clear();
    if (state.listed) {
      // This node's copy and every answering peer's that does not lack it.
      const auto answered = static_cast<uint32_t>(lacks->lacks.size());
      for (const auto& [id, lackers] : counted(lacks->lacks)) state.queue.push_back({id, 1 + answered - std::min(answered, lackers), false});
    }
    // The peers known to hold it; none known (nobody reachable holds it, or a peer
    // could not say) sorts first: it may have no copy in reach at all.
    std::vector<std::pair<ObjectId, uint32_t>> holders;
    if (lists.holds && lists.holds->generation == generation) holders = counted(lists.holds->holds);
    auto holder = holders.begin();
    for (const auto& id : pull_list) {
      while (holder != holders.end() && holder->first < id) ++holder;
      state.queue.push_back({id, holder != holders.end() && holder->first == id ? holder->second : 0, true});
    }
    if (!state.passed.empty())
      std::erase_if(state.queue, [&](const RepairState::Item& item) { return std::binary_search(state.passed.begin(), state.passed.end(), item.id); });
    std::sort(state.queue.begin(), state.queue.end(),
              [](const RepairState::Item& a, const RepairState::Item& b) { return a.copies != b.copies ? a.copies < b.copies : a.id < b.id; });
    state.queue_pulls = static_cast<size_t>(std::count_if(state.queue.begin(), state.queue.end(), [](const RepairState::Item& item) { return item.pull; }));
    state.counted_at = state.counted_pulls = 0;
    state.unsettle();
    state.overflow_rest = std::chrono::milliseconds(0);
  } else if (state.settled) {
    const auto to_be_had = [&](const ObjectId& id) { return !lists.unavailable || !lists.unavailable(id); };
    if (place_moved || now >= state.rest_until || std::any_of(state.unavailable.begin(), state.unavailable.end(), to_be_had)) state.unsettle();
  } else if (place_moved && state.queue_at) {
    state.place_moved = true;
  }
  if (state.queue.empty()) state.walk_complete = true;

  const auto yielded = [&] {
    if (should_yield && should_yield()) {
      result.yielded = true;
      return true;
    }
    return false;
  };
  // Whether `bytes` more fit the window beside `planned` already counted this batch:
  // one transfer always starts into an empty window.
  const auto fits = [&](uint64_t planned, uint64_t bytes) {
    const auto flying = state.flying();
    return (!flying && !planned) || flying + planned + bytes <= limit;
  };
  const uint64_t extent = std::max<uint64_t>(1, _options.extent_size);
  // A peer whose advertised room cannot take an extent is not sent one, so a
  // full peer cannot spend the step; the copy stays short, which placement
  // reports.
  const auto has_room = [&](const NodeRecord& peer) {
    if (peer.id == _self) return true;
    const auto capacity = peer.advert_u64(capacity_advert).value_or(0);
    return !capacity || used_of(peer) + extent <= capacity;
  };
  // Whether the credit covers `bytes` more beside `planned`. The bank holds no more than the
  // window, so a full one with nothing spent starts one object whatever its copies cost, and
  // owes the rest: waiting for more credit would be waiting for ever.
  const auto affords = [&](uint64_t planned, uint64_t bytes) { return spent + planned + bytes <= byte_budget || (!spent && !planned && byte_budget >= limit); };
  // What the diff says a peer holds, or nothing for a peer it did not ask.
  const auto known_present = [&](const NodeId& peer, const ObjectId& id) -> std::optional<bool> {
    if (!state.listed) return std::nullopt;
    const auto found = lacks->lacks.find(peer);
    if (found == lacks->lacks.end()) return std::nullopt;
    if (state.pushed.contains({peer, id})) return true;
    return !std::binary_search(found->second->begin(), found->second->end(), id);
  };
  // An object whose first owners all hold it, this node among them, needs
  // nothing and is passed without spending the scan budget.
  const auto settled_by_holdings = [&](const ObjectId& id) {
    const auto nodes = ranked(id);
    const size_t target = std::min(_options.replication, nodes.size());
    size_t keepers = 0;
    bool kept_here = false;
    for (const auto& peer : nodes) {
      if (keepers >= target) break;
      if (!has_room(peer)) continue;
      bool present = false;
      if (peer.id == _self) {
        present = _data.has(id);
        kept_here = present;
      } else if (const auto known = known_present(peer.id, id)) {
        present = *known;
      } else {
        return false;
      }
      if (!present) return false;
      ++keepers;
    }
    return keepers >= target && kept_here;
  };

  // Whether the step stopped short of the queue's end for want of credit, room in the
  // window, admission or a backend.
  bool stopped = false;

  // ---- Pushing: copies to the owners that lack them.
  using Plan = RepairPlan;
  // An owner that lacks a planned object, and what it said of the offer: none
  // when it could not answer.
  struct Offer {
    std::shared_ptr<Plan> plan;
    NodeRecord peer;
    std::optional<message::OfferAnswer> answer;
  };
  // Plans the leading objects of `ids` while the credit and the window cover them,
  // offers each owner that lacks one what it is about to be sent (the repair redesign,
  // stage 3: each copy moves once), then reads and starts the sends that are wanted,
  // together, without waiting for them (stage 4). `done` of them were planned; the
  // return says the step must stop (credit, the window or admission ran out at the
  // object after those). A retried object moves no position and counts for nothing
  // examined.
  const auto push_some = [&](std::span<const ObjectId> ids, bool retrying, size_t& done) {
    // What is known decides each object's keepers and the owners that lack it; no
    // byte is read yet. Each object's size is the index's.
    std::vector<std::shared_ptr<Plan>> plans;
    std::vector<Offer> offers;
    bool stop_all = false;
    uint64_t estimated = 0;
    for (size_t i = 0; i < ids.size() && offers.size() < message::max_offer_batch; ++i) {
      auto planning = std::make_shared<Plan>();
      auto& plan = *planning;
      plan.id = ids[i];
      plan.named = named.contains(plan.id);
      plan.retrying = retrying;
      const auto nodes = ranked(plan.id);
      plan.target = std::min(_options.replication, nodes.size());
      std::vector<NodeRecord> lacking;
      for (const auto& peer : nodes) {
        if (plan.keepers.size() + plan.let_go + lacking.size() >= plan.target) break;
        if (!has_room(peer)) continue;
        if (state.let_go.contains({peer.id, plan.id})) {
          // Its place is not another's: past the owners, no node is to have a copy the claims are over for.
          ++plan.let_go;
          continue;
        }
        bool present = false;
        if (peer.id == _self) {
          // Index presence: a corrupt local copy is found and removed by
          // scrub and reads, after which repair sees it absent.
          present = _data.has(plan.id);
        } else if (const auto known = known_present(peer.id, plan.id)) {
          present = *known;
        } else {
          // Neither a keeper nor sent a copy until a survey says.
          plan.undecided = true;
          continue;
        }
        if (present) {
          plan.keepers.insert(peer.id);
          continue;
        }
        if (peer.id == _self) continue;
        lacking.push_back(peer);
      }
      // Only what this step will send is offered, so a promise covers a copy about to
      // move, never one a paced holder will send steps later (stage 3's regression
      // under a viewer), nor one the window has no room for.
      if (!lacking.empty()) {
        const uint64_t bytes = _data.payload_size(plan.id) * lacking.size();
        if (!affords(estimated, bytes)) {
          result.credit_limited = true;
          stop_all = true;
          break;
        }
        if (!fits(estimated, bytes)) {
          stop_all = true;
          break;
        }
        estimated += bytes;
        for (auto& peer : lacking) offers.push_back({planning, std::move(peer), std::nullopt});
      }
      plans.push_back(std::move(planning));
    }

    // One offer a peer for the batch, all at once. Their bytes come out of the
    // credit; a peer that could not answer is a copy that did not arrive.
    {
      std::map<NodeId, std::vector<size_t>> by_peer;
      for (size_t k = 0; k < offers.size(); ++k) by_peer[offers[k].peer.id].push_back(k);
      std::vector<Request> requests;
      std::vector<const std::vector<size_t>*> asked;
      for (const auto& [peer, which] : by_peer) {
        std::vector<ObjectId> offered;
        offered.reserve(which.size());
        for (const auto k : which) offered.push_back(offers[k].plan->id);
        auto payload = message::encode_ids(offered);
        // Paid for, but never the reason an object waits: what is offered was planned
        // against the objects' bytes alone.
        result.offer_bytes += payload.size();
        result.credit_spent += payload.size();
        requests.push_back({offers[which.front()].peer, message::offer_objects, std::move(payload), FrameType::speculative});
        asked.push_back(&which);
      }
      const auto outcomes = call_all(_context.routes(), _executor, std::move(requests), asked.size(), _options.presence_call, control_call_watch(), &_calls);
      for (size_t r = 0; r < asked.size(); ++r) {
        const auto& which = *asked[r];
        const auto& host = offers[which.front()].peer.host;
        std::vector<message::OfferAnswer> answers;
        if (outcomes[r].reply && outcomes[r].reply->type == message::offer_objects_reply) {
          try {
            answers = message::decode_offer_answers(outcomes[r].reply->payload, which.size());
          } catch (const std::exception& error) {
            _logger.debug("repair offer peer=" + host + " error=" + error.what());
          }
        } else {
          _logger.debug("repair offer peer=" + host + " error=" + outcome_text(outcomes[r]));
        }
        for (size_t j = 0; j < answers.size(); ++j) offers[which[j]].answer = answers[j];
      }
    }
    for (const auto& offer : offers) {
      auto& plan = *offer.plan;
      const auto said = offer.answer ? offer_answer_name(*offer.answer) : "unanswered";
      trace_repair("offer " + to_string(plan.id) + " to " + dannan::identity::to_string(offer.peer.id) + " " + said);
      if (!offer.answer) {
        plan.failed = true;
      } else if (*offer.answer == message::OfferAnswer::held) {
        // A keeper, remembered as a pushed copy is.
        plan.keepers.insert(offer.peer.id);
        state.pushed.insert({offer.peer.id, plan.id});
      } else if (*offer.answer == message::OfferAnswer::fetching) {
        plan.deferred = true;
      }
      // No room: passed, and the copy stays short, as for a peer advertising none.
    }

    // A wanted copy goes out the moment its object is read, and none is waited for: each
    // lands on the store's executor and is kept whatever repair's turn does meanwhile, and
    // the next step applies it. The link is sampled from the window, not from each send.
    const auto send_now = [&](const std::shared_ptr<Plan>& sending, const NodeRecord& to, const ObjectBuffer& copy) {
      const auto& data = copy.bytes;
      const auto seq = state.started++;
      const uint64_t bytes = data.size();
      state.enter(bytes);
      ++sending->outstanding;
      ++result.remote_operations;
      time_repair("push " + to_string(sending->id).substr(0, 8) + " asked " + std::to_string(bytes));
      auto message =
          copy_message(to.id, contract::RetentionClass::data, sending->id, data, _options.object_transfer_call, said_or_known(sending->id, copy.classes));
      _context.routes().call(
          to, message.type, std::move(message.payload), FrameType::speculative, _options.object_transfer_call, _executor,
          [weak = std::weak_ptr<Shared>(_shared), plan = sending, id = sending->id, peer = to.id, host = to.host, bytes, seq, extent,
           sent = std::move(message.sent)](CallOutcome outcome) {
            const auto shared = weak.lock();
            if (!shared) return;
            ReadLock alive(shared->alive);
            auto* store = shared->store;
            if (!store) return;
            const auto copied = store->note_placed(sent, outcome);
            const bool ok = copied == Copied::held;
            store->time_repair("push " + to_string(id).substr(0, 8) + " answered " + (ok ? "1" : "0"));
            if (ok) {
              // The copy reaches every ticket that names the peer pending, and the
              // figures, as it lands.
              store->_repair->pushed_copies.fetch_add(1, std::memory_order_relaxed);
              store->note_acknowledged(id, peer);
            } else if (copied != Copied::over) {
              store->_logger.debug("repair push peer=" + host + " error=" + outcome_text(outcome));
            }
            RepairLanded landed;
            landed.seq = seq;
            landed.id = id;
            landed.ok = ok;
            landed.over = copied == Copied::over;
            landed.bytes = bytes;
            landed.peer = peer;
            landed.plan = plan;
            store->repair_landed(store->_repair->land(bytes, ok ? bytes : 0, extent, std::move(landed)));
          },
          peer_call_watch());
    };

    // Only what is wanted is read, an object at a time in order, and sent as it is read,
    // until the credit or admission runs out. Read as it is sent: an object's bytes are
    // let go once its sends hold their messages, so a step never holds every object it
    // read at once (live-a's OOM, 2026-11-21: a step read its whole credit before sending).
    size_t planned = plans.size();
    for (size_t p = 0; p < plans.size(); ++p) {
      auto& plan = *plans[p];
      std::vector<const NodeRecord*> wanted;
      for (const auto& offer : offers)
        if (offer.plan == plans[p] && offer.answer == message::OfferAnswer::wanted) wanted.push_back(&offer.peer);
      if (wanted.empty()) continue;
      ObjectData read;
      {
        const auto admitted = admit_data(FrameType::speculative, extent, no_caller_deadline);
        if (!admitted) {
          stop_all = true;
          planned = p;
          break;
        }
        read = read_local(_data, _context.buffers(), plan.id);
      }
      if (!read) {
        note_local_unreadable(plan.id);
        plan.unreadable = true;
        continue;
      }
      // Credit pays for bytes put on the wire, never for finding out which are
      // needed.
      const uint64_t object_bytes = read->bytes.size() * wanted.size();
      if (!affords(0, object_bytes)) {
        result.credit_limited = true;
        stop_all = true;
        planned = p;
        break;
      }
      for (const auto* peer : wanted) send_now(plans[p], *peer, *read);
      spent += object_bytes;
      result.credit_spent += object_bytes;
      result.overdrawn = spent > byte_budget ? spent - byte_budget : 0;
    }
    // What was offered past here is offered again from here, and the peer's
    // promise renewed.
    plans.resize(planned);

    for (const auto& plan : plans) {
      if (plan->outstanding)
        state.moving.insert(plan->id);
      else
        finish_push(*plan, result);
    }
    done = plans.size();
    return stop_all;
  };
  // Every one of `ids`, a batch at a time; how many leading ones were planned.
  const auto push_all = [&](const std::vector<ObjectId>& ids, bool retrying) {
    size_t offset = 0;
    while (offset < ids.size() && !stopped) {
      if (yielded()) {
        stopped = true;
        break;
      }
      size_t done = 0;
      const bool stop = push_some(std::span(ids).subspan(offset), retrying, done);
      offset += done;
      if (stop || !done) stopped = true;
    }
    return offset;
  };

  // ---- Pulling: starts fetching one object, holding an extent of the window until it
  // lands, and does not wait. The fetch runs to completion and is kept whatever
  // repair's turn does meanwhile, so a node that is never quiet still pulls: the
  // store's workers store it as it lands (nothing stored when this node's device will
  // not admit it, which the owner then tries again), and the next step applies it.
  // false when neither the credit nor the window covers an extent.
  // An extent of the credit and the window for a fetch; false when either is spent.
  const auto hold_extent = [&] {
    if (spent + extent > byte_budget) {
      result.credit_limited = true;
      return false;
    }
    if (!fits(0, extent)) return false;
    spent += extent;
    state.enter(extent);
    return true;
  };
  // `id` is in flight: the book's mark that this node is fetching it ends once its
  // pull is applied.
  const auto mark_moving = [&](const ObjectId& id, OfferBook::Fetch& marked) {
    state.moving.insert(id);
    state.fetching.erase(id);
    state.fetching.emplace(id, std::move(marked));
  };
  // Starts fetching `id` alone, from whichever owner answers, its extent held.
  const auto fetch_one = [&](const ObjectId& id) {
    const auto seq = state.started++;
    ++result.remote_operations;
    ReadOptions options;
    options.frame = FrameType::speculative;
    time_repair("pull " + to_string(id).substr(0, 8) + " asked");
    // The link is sampled from the window, not from this fetch alone.
    (void)start_fetch(
        id, options, false,
        [weak = std::weak_ptr<Shared>(_shared), id, seq, extent](ObjectData data, FetchAnswer answer, std::optional<NodeId> served_by) {
          const auto shared = weak.lock();
          if (!shared) return;
          ReadLock alive(shared->alive);
          auto* store = shared->store;
          if (!store) return;
          store->time_repair("pull " + to_string(id).substr(0, 8) + " answered " + std::to_string(data ? data->bytes.size() : 0));
          auto job = [store, id, seq, extent, data = std::move(data), answer, served_by]() mutable {
            RepairLanded landed;
            landed.seq = seq;
            landed.id = id;
            landed.pull = true;
            landed.answer = answer;
            if (data) {
              landed.answer = FetchAnswer::try_later;
              const bool claimed = store->adopt_claims(id, served_by, store->claim_bound());
              if (const auto admitted = claimed ? store->admit_data(FrameType::speculative, data->bytes.size(), no_caller_deadline) : std::nullopt) {
                if (store->_data.put(id, data->bytes, store->said_or_known(id, data->classes))) {
                  landed.ok = true;
                  landed.answer = FetchAnswer::ok;
                  landed.bytes = data->bytes.size();
                  store->_repair->pulled_copies.fetch_add(1, std::memory_order_relaxed);
                }
              }
              if (landed.ok) {
                store->_context.events().notify(store->_storage_event);
                store->note_acknowledged(id, store->_self);
              }
            }
            store->time_repair("pull " + to_string(id).substr(0, 8) + " stored " + (landed.ok ? "1" : "0"));
            // Its buffer goes back to the pool (as its last reader here) before its extent
            // leaves the window, so a drained window holds no buffer of it.
            const uint64_t brought = data ? data->bytes.size() : 0;
            data.reset();
            store->repair_landed(store->_repair->land(extent, brought, extent, std::move(landed)));
          };
          // The store going: what has not been stored is lost, and the next survey lists
          // it again.
          (void)store->submit(std::move(job));
        },
        false);
  };
  const auto pull = [&](const ObjectId& id, OfferBook::Fetch& marked) {
    if (!hold_extent()) return false;
    mark_moving(id, marked);
    fetch_one(id);
    return true;
  };
  // Stores the cache's copy of `id`, its extent held, in a job: its claims are asked of the
  // members first, which a silent one would hold this step for.
  const auto promote_cached = [&](const ObjectId& id) {
    (void)submit([this, id, seq = state.started++, extent] {
      RepairLanded landed;
      landed.seq = seq;
      landed.id = id;
      landed.pull = true;
      landed.answer = FetchAnswer::try_later;
      if (adopt_claims(id, std::nullopt, claim_bound())) {
        if (const auto admitted = admit_data(FrameType::speculative, extent, no_caller_deadline)) {
          const auto cached = _cache.get(id);
          landed.ok = cached && _data.put(id, *cached, said_or_known(id, {}));
        }
      }
      if (landed.ok) {
        landed.answer = FetchAnswer::ok;
        _context.events().notify(_storage_event);
        note_acknowledged(id, _self);
      }
      // Nothing of it crossed the link.
      repair_landed(_repair->land(extent, 0, extent, std::move(landed)));
    });
  };
  // Nothing is pulled while no local backend could store it.
  const bool can_store = _data.online_backends() > 0;
  // The nodes present, read once a step and only when a pull asks: a promise from a
  // peer gone is not waited on, nor a holder gone asked.
  std::optional<std::map<NodeId, NodeRecord>> present_nodes;
  const auto present_node = [&](const NodeId& peer) -> const NodeRecord* {
    if (!present_nodes) {
      present_nodes.emplace();
      for (const auto& node : _context.nodes().active()) present_nodes->emplace(node.id, node);
    }
    const auto found = present_nodes->find(peer);
    return found == present_nodes->end() ? nullptr : &found->second;
  };
  const auto present = [&](const NodeId& peer) { return present_node(peer) != nullptr; };

  // ---- Pulling many (stage 4): what the survey says a present peer holds is fetched
  // from it many to a message (get_objects), each message an extent of the credit and
  // the window, an owner asked first. What no holder is known for is fetched alone; so
  // is what a fetch of many could not bring, on the retry's backoff. A fetch of one id
  // is get_object's.
  const auto holder_of = [&](const ObjectId& id) -> const NodeRecord* {
    if (!lists.holds || lists.holds->generation != generation) return nullptr;
    const auto holds = [&](const NodeId& peer) {
      const auto found = lists.holds->holds.find(peer);
      return found != lists.holds->holds.end() && std::binary_search(found->second->begin(), found->second->end(), id);
    };
    for (const auto& owner : ranked(id))
      if (owner.id != _self && holds(owner.id))
        if (const auto* node = present_node(owner.id)) return node;
    for (const auto& [peer, ids] : lists.holds->holds)
      if (holds(peer))
        if (const auto* node = present_node(peer)) return node;
    return nullptr;
  };
  struct Many {
    NodeRecord peer;
    std::vector<ObjectId> ids;
  };
  std::map<NodeId, Many> fetching_many;
  const auto send_many = [&](Many& many, uint64_t allowance) {
    if (many.ids.size() == 1) {
      fetch_one(many.ids.front());
      return;
    }
    const auto seq = state.started++;
    ++result.remote_operations;
    fetch_many_from(many.peer, std::move(many.ids), seq, extent, allowance);
  };
  const auto pull_many = [&](const ObjectId& id, OfferBook::Fetch& marked) {
    const auto* holder = holder_of(id);
    if (!holder) return pull(id, marked);
    auto open = fetching_many.find(holder->id);
    if (open != fetching_many.end() && open->second.ids.size() >= message::max_fetch_batch) {
      send_many(open->second, 0);
      fetching_many.erase(open);
      open = fetching_many.end();
    }
    if (open == fetching_many.end()) {
      if (!hold_extent()) return false;
      open = fetching_many.emplace(holder->id, Many{*holder, {}}).first;
    }
    open->second.ids.push_back(id);
    mark_moving(id, marked);
    return true;
  };

  // ---- What a fetch of many left goes first.
  if (can_store && !state.pull_again.empty()) {
    std::vector<ObjectId> again;
    again.swap(state.pull_again);
    size_t at = 0;
    for (; at < again.size(); ++at) {
      const auto& id = again[at];
      if (!should_own(id) || _data.has(id) || state.moving.contains(id)) continue;
      auto fetch = _offers.begin_fetch(id, present);
      if (!fetch) {
        trace_repair("pull " + to_string(id) + " promised");
        state.retry_soon(state.pull_retries, id, now);
        continue;
      }
      if (!pull_many(id, *fetch)) {
        stopped = true;
        break;
      }
    }
    state.pull_again.insert(state.pull_again.end(), again.begin() + static_cast<std::ptrdiff_t>(at), again.end());
  }

  // ---- A copy that did not arrive is sent again first, then the retries whose time
  // has come. An object in flight is left to land.
  {
    std::vector<ObjectId> again;
    for (const auto& id : state.redo)
      if (_data.has(id) && live.contains(id) && !state.moving.contains(id)) again.push_back(id);
    const auto sent = push_all(again, false);
    state.redo.assign(again.begin() + static_cast<std::ptrdiff_t>(sent), again.end());
  }
  if (!stopped) {
    std::vector<ObjectId> due;
    for (auto retry = state.push_retries.begin(); retry != state.push_retries.end();) {
      const auto id = retry->first;
      if (!_data.has(id) || !live.contains(id)) {
        retry = state.push_retries.erase(retry);
        continue;
      }
      if (retry->second.due <= now && !state.moving.contains(id)) due.push_back(id);
      ++retry;
    }
    (void)push_all(due, true);
  }
  if (can_store && !stopped && !result.credit_limited) {
    for (auto retry = state.pull_retries.begin(); retry != state.pull_retries.end();) {
      const auto id = retry->first;
      if (retry->second.due > now || state.moving.contains(id)) {
        ++retry;
        continue;
      }
      if (!should_own(id) || _data.has(id) || (lists.unavailable && lists.unavailable(id))) {
        retry = state.pull_retries.erase(retry);
        continue;
      }
      auto fetch = _offers.begin_fetch(id, present);
      if (!fetch) {
        trace_repair("pull " + to_string(id) + " promised");
        state.retry_soon(state.pull_retries, id, now);
        ++retry;
        continue;
      }
      // Its entry stays until it lands, and is then dropped or tried again later.
      if (!pull(id, *fetch)) {
        stopped = true;
        break;
      }
      ++retry;
    }
  }

  // ---- The walk, from where the pass stands. Consecutive pushes go out together; a
  // pull, or an object that needs nothing, sends what is waiting first, so the
  // position never passes a copy not yet made.
  if (!state.walk_complete && !stopped) {
    size_t at = state.queue_at;
    // An object that needs nothing is an index lookup: it counts against its own,
    // far larger budget, so a settled stretch passes in one step.
    size_t skipped = 0;
    std::vector<ObjectId> run;
    size_t run_first = at;
    // Sends the run and moves the position over what was planned; false when the step
    // stops there. A copy that did not arrive is sent again from the next step, and the
    // pass is not complete while there is one.
    const auto flush = [&] {
      if (run.empty()) return true;
      state.queue_at = run_first + push_all(run, false);
      run.clear();
      return !stopped;
    };
    while (at < state.queue.size() && skipped < RepairState::skip_budget) {
      if (run.empty() && skipped % 1024 == 0 && yielded()) {
        stopped = true;
        break;
      }
      const auto& item = state.queue[at];
      const auto& id = item.id;
      if (!item.pull) {
        // Listed, and no longer held here or referenced, or waiting on its retry, or
        // in flight already, or needing nothing: passed.
        const bool idle = !_data.has(id) || !live.contains(id) || state.push_retries.contains(id) || state.moving.contains(id);
        if (idle || (run.empty() && settled_by_holdings(id))) {
          if (!flush()) break;
          state.queue_at = ++at;
          ++skipped;
          ++result.push_examined;
          continue;
        }
        if (run.empty()) run_first = at;
        run.push_back(id);
        ++at;
        if (run.size() >= message::max_offer_batch && !flush()) break;
        continue;
      }
      if (!flush()) break;
      const auto pass = [&] {
        state.queue_at = ++at;
        ++result.pull_examined;
      };
      if (!should_own(id) || _data.has(id) || state.pull_retries.contains(id) || state.moving.contains(id)) {
        pass();
        ++skipped;
        continue;
      }
      if (!can_store) {
        stopped = true;
        break;
      }
      // A copy playback already cached is promoted before any network
      // work, so convergence never downloads twice.
      const bool cached = _cache.has(id);
      // No work that cannot complete: the survey asks again when the
      // membership or storage could change the answer.
      if (!cached && lists.unavailable && lists.unavailable(id)) {
        trace_repair("pull " + to_string(id) + " unavailable");
        state.unavailable.push_back(id);
        pass();
        ++skipped;
        continue;
      }
      // A holder has said it is sending it: met again on the retry's backoff.
      auto fetch = _offers.begin_fetch(id, present);
      if (!fetch) {
        trace_repair("pull " + to_string(id) + " promised");
        state.retry_soon(state.pull_retries, id, _time.now());
        pass();
        ++skipped;
        continue;
      }
      if (cached) {
        if (!fits(0, extent)) {
          stopped = true;
          break;
        }
        state.enter(extent);
        mark_moving(id, *fetch);
        promote_cached(id);
        trace_repair("pull " + to_string(id) + " from-cache");
        pass();
        continue;
      }
      if (!pull_many(id, *fetch)) {
        stopped = true;
        break;
      }
      pass();
    }
    (void)flush();
    if (state.queue_at >= state.queue.size() && !stopped && !result.yielded && !result.credit_limited) state.walk_complete = true;
  }
  // The fetches of many gathered go out together. Each holder's ids go in as many
  // fetches as the credit and the window still cover, an extent each beside the one
  // already held, so a step brings a window's worth of large objects and not one
  // extent's; a part of one id is a fetch of one.
  struct Part {
    Many many;
    uint64_t allowance = 0;
  };
  std::vector<Part> parts_out;
  for (auto& [peer, many] : fetching_many) {
    size_t parts = 1;
    while (parts < many.ids.size() && spent + extent <= byte_budget && fits(0, extent)) {
      spent += extent;
      state.enter(extent);
      ++parts;
    }
    for (size_t part = 0; part < parts; ++part) {
      Part out{Many{many.peer, {}}, 0};
      const size_t first = many.ids.size() * part / parts;
      const size_t end = many.ids.size() * (part + 1) / parts;
      out.many.ids.assign(many.ids.begin() + static_cast<std::ptrdiff_t>(first), many.ids.begin() + static_cast<std::ptrdiff_t>(end));
      parts_out.push_back(std::move(out));
    }
  }
  // The credit the window left unspent goes to what the answers leave, an extent at a
  // time, so a fetch of many asks again as it lands instead of a step later: the window
  // stays full between steps (the redesign document, "The holder's side, traced").
  for (auto& part : parts_out) {
    // Every id past the first extent's worth may be left.
    const size_t extents = std::min<uint64_t>(part.many.ids.size() - 1, (byte_budget - std::min(spent, byte_budget)) / extent);
    part.allowance = extents * extent;
    spent += part.allowance;
  }
  for (auto& part : parts_out) send_many(part.many, part.allowance);

  finish_repair_pass(result);
  report_repair(result);
  return result;
}

}  // namespace dagda::store
