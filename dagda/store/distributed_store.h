//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <atomic>
#include <boost/asio/any_io_executor.hpp>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "dagda/contract/claim_store.h"
#include "dagda/contract/horizon.h"
#include "dagda/contract/in_flight.h"
#include "dagda/contract/object_ledger.h"
#include "dagda/domain/domain.h"
#include "dagda/export.h"
#include "dagda/ledger/availability.h"
#include "dagda/ledger/claim_debts.h"
#include "dagda/ledger/owed_copies.h"
#include "dagda/store/control_objects.h"
#include "dagda/store/data_work.h"
#include "dagda/store/durability_ticket.h"
#include "dagda/store/local_store.h"
#include "dagda/store/messages.h"
#include "dagda/store/object_id.h"
#include "dagda/store/offer_book.h"
#include "dagda/store/persistent_cache.h"
#include "dagda/store/remove.h"
#include "dagda/store/repeated_claim.h"
#include "dagda/store/replica_selector.h"
#include "dagda/store/storage_pool.h"
#include "dagda/store/unreferenced.h"
#include "dannan/context.h"
#include "dannan/contract/scope.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_source.h"
#include "dannan/net/message.h"

namespace dagda::store {

/// No node present can take a write now: no backend online, none with room,
/// or none answering in time. It passes, so a caller waits and tries again
/// (Macha 0.91.5, requirement S23).
class DAGDA_EXPORT StorageUnavailable final : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

/// What a write waits for (the maintainer, 2026-11-04; requirements section 8, head).
/// "On disk" is synced to stable storage: the durability domain's generation
/// made durable. A write is never undone.
enum class Durability : uint8_t {
  /// Received in memory and queued; the call returns at once. Best effort: it
  /// may be lost.
  ephemeral,
  /// On the disk that took it: this node's when it can hold the copy, else the next
  /// in placement order (the stack's acknowledgement standard, the maintainer, 2026-11-15).
  persisted,
  /// On disk on a majority of the replication set, a member Dannan sees as dead
  /// counted, so it cannot be met without the majority.
  replicated,
  /// On disk on every available node of the replication set. A node Dannan
  /// already sees as dead is not waited on and is named pending; a live one
  /// that does not answer is waited on to the deadline, never longer.
  durable,
};
DAGDA_EXPORT const char* durability_name(Durability) noexcept;

enum class ReplicaState : uint8_t { acknowledged, pending, refused };
DAGDA_EXPORT const char* replica_state_name(ReplicaState) noexcept;

/// Why a deferred copy's barrier refused it for good: each one says put the object
/// again (Macha's re-put set, distributed_store.cpp:734-737 at f0597a4). Typed, so a
/// caller never matches the English in `why`.
enum class BarrierLoss : uint8_t {
  none,
  /// The peer restarted and, asked from its disk, does not hold it.
  absent_on_peer,
  /// This node's barrier failed or its ticket died, and the copy could not be
  /// re-derived from disk (StoragePool::reassert_durable).
  absent_here,
  /// The node the copy went to is no longer on the roster.
  unknown_node,
};

/// One node of a write, by Dannan node id.
struct DAGDA_EXPORT ReplicaEvidence {
  dannan::identity::NodeId node;               ///< The node.
  ReplicaState state = ReplicaState::pending;  ///< Where its copy stands.
  /// A member of the object's replication set; otherwise another node the
  /// write reached (the local first copy, a fallback a refused or stalled
  /// owner spilled to).
  bool in_set = false;
  /// Why pending or refused: "dead", "queued", "no answer yet", "awaiting
  /// barrier", "owed to repair", a refusal's code and text.
  std::string why;
  /// A deferred write's place on that node, for its barrier.
  std::optional<DurabilityTicket> durability;
  /// Refused by its barrier for good, and why; none otherwise.
  BarrierLoss loss = BarrierLoss::none;
  /// Acknowledged after the write returned, by repair, prompt replication or
  /// a returning member's catch-up: what the ticket reported again.
  bool repaired = false;
};

/// A write's handle, outliving the call: status() and wait() read it.
struct DAGDA_EXPORT Ticket {
  uint64_t serial = 0;  ///< The write's number on this node; zero names none.
  /// Whether it names a write.
  bool valid() const noexcept { return serial != 0; }
  /// Ordered by serial.
  auto operator<=>(const Ticket&) const = default;
};

/// What a write did, on every node it concerns: the replication set's
/// members first, in placement order, then the other nodes it reached.
struct DAGDA_EXPORT WriteEvidence {
  ObjectId id{};  ///< The object written.
  /// The acknowledgement level the write was asked for (the stack's ack_level).
  Durability ack_level = Durability::replicated;
  /// A deferred write: copies are on disk once a wait() makes them so.
  bool deferred = false;
  /// Acknowledgements the level asks for (for durable, the members waited
  /// on).
  size_t sought = 0;
  /// The level holds: queued (ephemeral), or `sought` acknowledged, which for
  /// replicated is a majority of the replication set. Never lowered to what landed.
  bool met = false;
  /// Every copy the write landed is acknowledged. The same as met, except for a deferred
  /// write that ended short of its floor (no further copy could be had promptly): that
  /// is made durable at what landed, as Macha's batch required, and the rest is owed to
  /// prompt replication and repair, but it is not met (the maintainer, 2026-12-20).
  bool landed_durable = false;
  /// No node is pending: nothing more will be reported.
  bool settled = false;
  /// Nothing acknowledged and nothing pending: the write landed nowhere.
  bool lost = false;
  /// No node is pending at all, those owed to repair included: every copy
  /// the set is owed has landed (or was refused). A settled ticket may still
  /// be incomplete; it reports again when the last pending member's copy
  /// lands, for as long as it is kept.
  bool complete = false;
  /// The caller's cancel was seen while the write still waited on a copy: the write
  /// failed whatever landed (Macha's put), and what landed is reported as it stands.
  bool cancelled = false;
  std::vector<ReplicaEvidence> replicas;  ///< Each node's part: the set's members first, in placement order.
  Ticket ticket;                          ///< The write's handle, for status() and wait().

  /// Nodes that acknowledged their copy.
  size_t acknowledged() const noexcept;
  /// Nodes that took the bytes, on disk or awaiting a barrier.
  size_t holders() const noexcept;
  /// The evidence of `node`; null when the write does not concern it.
  const ReplicaEvidence* on(const dannan::identity::NodeId& node) const noexcept;
};

/// Who a write or a claim is for, and under what prefix: what every storing
/// replica, this node included, checks through Identity::verify before it
/// stores (the maintainer, 2026-11-04 evening; stack document, "Scope"). Nothing: this
/// node, as a node principal, under the domain's name.
struct DAGDA_EXPORT WriteScope {
  std::optional<dannan::contract::Principal> principal;  ///< Who the write is for; none, this node.
  std::string prefix;                                    ///< The prefix it is checked under; empty, the domain's name.
};

/// How a write is made: its acknowledgement level, deadline, class, cancellation, progress budget
/// and scope.
struct DAGDA_EXPORT WriteOptions {
  /// When the write answers: the stack's acknowledgement standard (the maintainer, 2026-11-15),
  /// the setting named ack_level in every project.
  Durability ack_level = Durability::replicated;
  /// At `replicated`, the copies the write waits for, this node's among them: nought, a
  /// majority of the copies kept; a count, that many, never above the copies kept, so a write
  /// may answer at fewer than a majority (cluster design 3.4: a class's spread). Read at no
  /// other level.
  size_t spread = 0;
  /// Written now, made durable by a later wait() (Macha's put_deferred).
  bool deferred = false;
  /// The call returns by then, whatever is still pending. Zero: none of its own, as
  /// Macha's: each peer's put runs under call_no_progress, so it returns when what
  /// can land has landed.
  std::chrono::milliseconds deadline{0};
  dannan::sched::FrameType frame = dannan::sched::FrameType::loader;  ///< The class its frames go in.
  /// Set to cancel. Co-owned: the store keeps it for as long as any work for the
  /// write runs, so a caller may go away first (read and write requirement 5).
  std::shared_ptr<std::atomic_bool> cancelled{};
  /// A window over the whole write, not a call (Macha's publication budget,
  /// fuse.publication_no_progress_deadline, 30 s): re-armed by a copy landing, a
  /// fallback starting, any pending call that moved within it, or `progress`
  /// moving; when nothing does for the whole budget, the pending calls are
  /// cancelled and the write ends with what landed, the rest owed to prompt
  /// replication. Zero: none, as every Macha write but publication.
  std::chrono::milliseconds no_progress_budget{0};
  /// Progress elsewhere in the caller's pipeline, shared by its workers; read only
  /// with a budget. Co-owned as `cancelled` is.
  std::shared_ptr<const std::atomic_uint64_t> progress{};
  /// The scope the write is checked under (WriteScope): a replica that
  /// refuses it stores nothing and says why in the evidence.
  std::optional<dannan::contract::Principal> principal;
  std::string prefix;  ///< The prefix the scope is checked under; empty, the domain's name.
  /// The object class it is written under, which every copy records; empty, its stored kind's.
  std::string object_class{};
  /// The claim every holder makes before it stores the bytes, so they stay there until the number is
  /// closed; a holder that finds it closed stores nothing and says `put_closed`. None: no claim.
  std::optional<contract::PutClaim> claim{};
};

/// Dagda's owner on the node's retained-memory budget for object bytes a read or
/// a queued copy holds (Macha's MemoryOwner::object_payload), by its name, which
/// is what the owner is: Dannan works its number out from it. dagda::Node takes
/// the name into use (Budget::add_owner), so the node's figures give it by name.
inline constexpr std::string_view object_payload_owner_name = "dagda/object_payload";
inline constexpr dannan::sched::MemoryOwner object_payload_owner = dannan::sched::memory_owner(object_payload_owner_name);

/// An object as read, and the memory its bytes hold (a reply's retained
/// frame, or the reader's class of the node's budget) until the last reader
/// lets it go. A read leases an extent before it knows the size, and the buffer
/// keeps a lease of its own capacity, so a buffer kept holds what its bytes take.
struct DAGDA_EXPORT ObjectBuffer {
  Bytes bytes;                                       ///< The object's plaintext.
  dannan::net::MemoryHold memory;                    ///< The reply frame's hold on the node's memory, when it came from a peer.
  dannan::sched::RetainedMemoryLedger::Lease lease;  ///< The reader's share of the node's retained-memory budget.
  /// The node's transfer pool the bytes go back to when the last reader lets
  /// go (Context::buffers); none, and they are freed.
  std::shared_ptr<dannan::sched::BufferPool> pool;
  /// What a peer's reply says of the copy's classes; nothing for one read here, whose classes the
  /// store is asked for when the copy is passed on.
  ledger::PutClasses classes{};
  ~ObjectBuffer() {
    if (pool) pool->give(std::move(bytes));
  }
};
using ObjectData = std::shared_ptr<const ObjectBuffer>;

/// What asking for an object came to: found; not_found, every online peer
/// that might hold it said it does not and asking again will not change
/// that, or this node is the whole cluster (DistributedStoreOptions::founder);
/// or try_later, nothing that settles it now.
enum class FetchAnswer : uint8_t { ok, not_found, try_later };
enum class ReadSource : uint8_t { none, local, cache, remote };
/// How a read ended (read requirement 2): served; not_found, as FetchAnswer's; or,
/// bringing nothing, cancelled by the caller, past the caller's deadline, or
/// unavailable (nothing that answered could settle it now, or the store is stopping), or
/// no_memory (its class of the node's memory can never hold an extent: asking again is no use).
enum class ReadEnd : uint8_t { served, not_found, cancelled, timed_out, unavailable, no_memory };

/// The most `work` may ever hold of a node's retained memory at once, by its budget's reserves: what is
/// asked for past it is refused for good, however much is free.
DAGDA_EXPORT uint64_t memory_room(const dannan::sched::RetainedMemoryStats& budget, dannan::sched::WorkClass work);
/// The classes that can never hold an extent of `extent_bytes`, each as "<class> extent_bytes=<n>
/// room_bytes=<m>", separated by ", "; empty when every class can.
DAGDA_EXPORT std::string memory_never_fits(const dannan::sched::RetainedMemoryStats& budget, uint64_t extent_bytes);

/// Reads the node's retained memory ended, since start.
struct DAGDA_EXPORT ReadMemoryDiagnostics {
  uint64_t never_fits = 0;  ///< Reads refused because their class can never hold an extent.
  uint64_t timed_out = 0;   ///< Reads that waited for memory until their deadline, or the bound of a read with none.
};

/// How a read is made: its class, deadline, stripe and cancellation.
struct DAGDA_EXPORT ReadOptions {
  dannan::sched::FrameType frame = dannan::sched::FrameType::foreground;  ///< The class its frames go in.
  /// One time across the local, cache and remote stages. Zero: none of its own, as
  /// Macha's: admission waits under the arbiter's window, and each peer's answer
  /// under call_no_progress. With one, a holder that has sent nothing for half of the time
  /// left when it was asked has the next asked beside it, and the first good copy is taken.
  std::chrono::milliseconds deadline{0};
  /// Rotates equal-scored replicas, so a file's stripes spread over them.
  size_t stripe = 0;
  /// Set to cancel; co-owned, as WriteOptions::cancelled.
  std::shared_ptr<std::atomic_bool> cancelled{};
  /// Found nowhere, ask every node a second time within the same deadline, and tell who said
  /// both times that it holds no copy (`absent`, `claimed`, `settled`). One round does not prove
  /// an absence: a copy moving from a node not yet asked to one already asked is missed by both
  /// (contract version 10).
  bool settle_absence = false;
};

/// What a read came to: the object, where it came from, and how the read ended.
struct DAGDA_EXPORT ReadResult {
  ObjectData object;                     ///< The object; none unless served.
  ReadSource source = ReadSource::none;  ///< Where it came from.
  /// Which node's copy it is: this node's for local and cache.
  std::optional<dannan::identity::NodeId> served_by;
  FetchAnswer answer = FetchAnswer::try_later;  ///< What asking for it came to.
  ReadEnd end = ReadEnd::unavailable;           ///< How the read ended.
  /// Bringing nothing: the peers asked that had not answered, sorted (contract version 9).
  std::vector<dannan::identity::NodeId> given_up{};
  /// With ReadOptions::settle_absence, bringing nothing: the nodes, sorted and this one included,
  /// that said they hold no copy, in every round asked. A node with a disk offline cannot say so.
  std::vector<dannan::identity::NodeId> absent{};
  bool claimed = false;  ///< One of the nodes asked, this one included, holds no copy and holds a claim on the object.
  bool settled = false;  ///< Two rounds were asked, each begun after the call was: `absent` is proof for the nodes in it.
};

/// What asking every node to take or drop an object came to, each node in one of the three.
struct DAGDA_EXPORT SpreadEvidence {
  std::vector<dannan::identity::NodeId> done;               ///< It did as asked, sorted.
  std::map<dannan::identity::NodeId, std::string> refused;  ///< It did not, and why.
  std::vector<dannan::identity::NodeId> given_up;           ///< It did not answer by the deadline, or could not be reached, sorted: what it did is not known.
  /// Every node asked did as asked.
  bool complete() const noexcept { return refused.empty() && given_up.empty(); }
};

/// What making a DATA object local came to: `held`, it is in this node's pool. Otherwise
/// `why` says what stopped it or that the deadline passed, and `given_up` names, sorted, the
/// peers asked that had not answered (contract version 9).
struct DAGDA_EXPORT DataLocal {
  bool held = false;                               ///< In this node's pool.
  std::vector<dannan::identity::NodeId> given_up;  ///< Not held: the peers asked that had not answered, sorted.
  std::string why;                                 ///< Not held: what stopped it.
  /// With ReadOptions::settle_absence, not held: the nodes, sorted and this one included,
  /// that said they hold no copy, in every round asked. A node with a disk offline cannot say so.
  std::vector<dannan::identity::NodeId> absent{};
  bool claimed = false;  ///< One of the nodes asked, this one included, holds no copy and holds a claim on the object.
  bool settled = false;  ///< Two rounds were asked, each begun after the call was: `absent` is proof for the nodes in it.
};

/// What an asynchronous claim came to. `ran`: it ran to its end, and then
/// `unheld` names, sorted, the objects left unclaimed: for DATA those no node
/// claimed, for CONTROL those this node lacked and could not fetch in time
/// (ControlClaim::not_local). For CONTROL `held_here` says whether the rest are
/// claimed here, false when there is no rest. Otherwise `why` says what stopped
/// it, and nothing is known to be claimed.
struct DAGDA_EXPORT RetainOutcome {
  bool ran = false;              ///< It ran to its end.
  std::vector<ObjectId> unheld;  ///< The objects, sorted, that were not claimed.
  bool held_here = false;        ///< CONTROL: the rest are claimed here.
  std::string why;               ///< What stopped it.
  /// CONTROL: present nodes asked that had not taken the claim by the deadline; DATA: present
  /// nodes that did not answer in time. Sorted (contract version 9).
  std::vector<dannan::identity::NodeId> given_up;
  /// CONTROL: the claim fell short of its scope, and the rest is owed under the same dot
  /// (contract version 9).
  bool owed = false;
};

/// What a CONTROL claim came to: `held_here`, this node's own claim held; `held_by`, the
/// nodes it holds on, this one included. `given_up` names, sorted, the present nodes asked
/// that had not taken it by the deadline; `not_local` the objects, sorted, that could not
/// be made local in time and so were not claimed (their holder's head protects them);
/// `owed`, the claim fell short of its scope and the rest is owed under the same dot
/// (contract version 9).
struct DAGDA_EXPORT ControlClaim {
  bool held_here = false;                            ///< This node's own claim held.
  size_t held_by = 0;                                ///< Nodes holding the claim, this one included.
  std::vector<dannan::identity::NodeId> claimed_on;  ///< Those nodes, sorted.
  std::vector<dannan::identity::NodeId> given_up;    ///< Present nodes asked that had not taken it by the deadline, sorted.
  std::vector<ObjectId> not_local;                   ///< Objects not made local in time, so not claimed, sorted.
  bool owed = false;                                 ///< Short of its scope: the rest is owed.
};

/// What a DATA claim came to. `unheld` names, sorted, the objects no node claimed: none
/// present holds them, or those that may did not answer in time, and are then in `given_up`,
/// sorted (contract version 9).
struct DAGDA_EXPORT DataClaim {
  std::vector<ObjectId> unheld;                    ///< Objects no node claimed, sorted.
  std::vector<dannan::identity::NodeId> given_up;  ///< Present nodes that did not answer in time, sorted.
};

/// What a CONTROL offer did: `held_by` counts the nodes that hold every object
/// afterwards, the offering node included. Every node known that does not is named,
/// in `given_up` or `absent`, and is still owed (contract version 8).
struct DAGDA_EXPORT ControlOffer {
  size_t held_by = 0;       ///< Nodes holding every object afterwards, the offering node included.
  size_t objects_sent = 0;  ///< Objects sent to peers.
  uint64_t bytes_sent = 0;  ///< Bytes sent to peers.
  /// A node asked, this one or a peer, had closed the put's number: put again under a new one.
  bool put_closed = false;
  /// Present nodes asked that had not taken every object by the deadline, sorted
  /// (contract version 9).
  std::vector<dannan::identity::NodeId> given_up;
  /// Nodes known but not present, so not asked, sorted (contract version 9).
  std::vector<dannan::identity::NodeId> absent;
  /// Why nothing was offered, for an offer under a writer's hold (contract version 10); empty for any other.
  std::string why{};
};

/// What push_control_to() did with one batch for one peer.
struct DAGDA_EXPORT ControlPush {
  /// The peer said which of the objects it lacks. When it did not, nothing was sent.
  bool answered = false;
  /// Objects the peer took.
  size_t objects_sent = 0;
  /// Bytes sent, those of objects it did not take among them.
  uint64_t bytes = 0;
  /// Objects sent that it did not take, or did not say it took.
  std::vector<ObjectId> refused;
  /// Objects it lacks that were not sent: past the byte budget, or the time ran out.
  std::vector<ObjectId> left;
};

/// Macha's figures (config.hpp:602-640), with its defaults, and Dagda's.
struct DAGDA_EXPORT DistributedStoreOptions {
  /// The domain the store's objects belong to: its name is the prefix a
  /// write is checked under when the caller names none. Domain v1, Macha's,
  /// until the catalogue (step 4) hands a store its domain.
  domain::Domain domain = domain::domain_v1_descriptor();
  /// The host's word that this node is configured with no peers to join (NodeConfig::bootstrap is
  /// empty). While it has never met one it is then the whole cluster, and a read of what it does not
  /// hold is not found. Without it that read is unavailable, since a joiner that has not met its
  /// peers yet looks the same from here. A peer met once counts until it is retired and no longer
  /// known, down or not. heads::ExchangeOptions::joiner overrides it.
  bool founder = false;
  /// Copies each object is placed on (Macha's dht.replicas).
  size_t replication = 3;
  /// k of the replicated level: the maintainer's default of 2 (2026-11-04). Macha's own
  /// write_copies of 1 is the persisted level, which is what Macha asks for.
  size_t write_copies = 2;
  /// Nodes a CONTROL claim is sought on.
  size_t metadata_write_copies = 2;
  /// The node's one extent figure, the largest object in bytes: repair and the server take it
  /// from here. At most message::max_object_bytes, the largest object the wire carries.
  size_t extent_size = 16 * 1024 * 1024;
  /// The ids one retain_objects carries; a larger claim goes in batches. At most
  /// message::max_retain_batch, which every peer refuses past; lowered only by a test.
  size_t retain_batch = message::max_retain_batch;
  /// A peer whose put has moved no byte for this long is spilled past.
  std::chrono::milliseconds write_stall{2500};
  /// The bound on a peer's put or fetch (Dannan's CallWatch): one that has sent no
  /// byte of its request and received none of its answer for this long (Dannan 0.5.1
  /// counts both, as Macha's touch does) is cancelled (the peer told, its reply slot
  /// freed, a late reply dropped), and the copy is owed to prompt replication. One
  /// still moving goes on, however long, as Macha's does, past the write or read that
  /// started it if that had a deadline, so a slow peer's acknowledgement still reaches
  /// the write's ticket. Longer than the wait for credit a peer's server may make
  /// before it answers (Macha's 120 s window), so that answer comes first. Macha has
  /// no such bound on a data call (data_no_progress_deadline 0): a peer that keeps its
  /// session and never answers holds a call there for ever.
  std::chrono::milliseconds call_no_progress{300000};
  /// A claim, a single presence probe and a CONTROL presence batch to one peer: Macha's
  /// bounded control call, which gives up after max(dead_after, connect_timeout).
  std::chrono::milliseconds control_call{30000};
  /// The latest each other call to a peer may end, moving or not, named by its purpose
  /// as Macha's port names them (its call_deadline.hpp, the maintainer 2026-11-11). A put, a get
  /// or a repair push, still under call_no_progress:
  std::chrono::milliseconds object_transfer_call{std::chrono::minutes(30)};
  /// A presence batch (have_objects, have_valid_objects):
  std::chrono::milliseconds presence_call{std::chrono::minutes(2)};
  /// A delete asked of a peer:
  std::chrono::milliseconds delete_call{std::chrono::minutes(2)};
  /// A CONTROL object put to or fetched from a peer:
  std::chrono::milliseconds metadata_call{std::chrono::minutes(5)};
  /// A call other than a transfer that Macha's port waits on synchronously (a CONTROL
  /// fetch, a delete) ends sooner when it moves no byte for this long: Macha's
  /// control_no_progress_deadline.
  std::chrono::milliseconds control_no_progress{30000};
  size_t retention_check_batch_size = 2000;  ///< Objects in one claim check asked of a peer.
  size_t retention_check_concurrency = 8;    ///< Claim checks in flight at once.
  /// Threads that run writes and reads for the asynchronous calls and the
  /// ephemeral queue.
  size_t workers = 4;
  /// Bytes the ephemeral queue holds before it refuses.
  size_t ephemeral_queue_bytes = 64 * 1024 * 1024;
  /// Settled tickets kept for a later status(), the oldest forgotten first past this
  /// bound. A ticket still waiting is kept, and so is a deferred one no caller has yet
  /// asked after (a wait or a status), settled or not, as Macha's batch, the caller's,
  /// kept every extent a publication handed it until consumed, up to
  /// `max_waiting_tickets` (4 TiB of publication at Macha's 4 MiB extents): past that
  /// the oldest kept is forgotten, with a warning, so a deferred write nobody waits on
  /// cannot hold memory for ever. A batch the caller owns, through the Context, is the
  /// proper end of that (the store map).
  size_t max_tickets = 4096;                 ///< Settled tickets kept for status().
  size_t max_waiting_tickets = 1024 * 1024;  ///< Tickets kept that no caller has asked after.
  /// Prompt replication's first retry, doubling (Macha's 30 s).
  std::chrono::milliseconds prompt_retry{30000};
  /// How often the owed copies are tried again with no node coming back to wake them.
  std::chrono::milliseconds owed_retry{30000};
  /// Copies placed on peers whose claims are still to be made there that are kept, in memory. A member that
  /// is sent one past it is walked for every claim it lacks instead.
  size_t placed_claims = size_t{1} << 16;
  /// Whether a short write records the copies it owes (the node opens no owed-copies record
  /// when false): off leaves the object to prompt replication and repair alone, as a node
  /// without its node-local key is. On for any node in service; off for a case of repair's.
  bool owed_copies = true;
  /// Whether a prompt copy's read of the local object is admitted as speculative
  /// device work: it yields to a waiting foreground request and to device pressure,
  /// counts against the background ceiling and holds a device slot. Macha's takes
  /// none (distributed_store.cpp:1306): its facade turns this off.
  bool prompt_read_admission = true;
  /// Opportunistic local copies queued (cache fill, promotion).
  size_t local_copy_bytes = 256 * 1024 * 1024;
  /// How long work here waits for a control slot. DATA work whose caller named
  /// no deadline (background work, repair, opportunistic copies, a read or a
  /// write with none) waits under the arbiter's no-progress window instead.
  std::chrono::milliseconds admission_wait{30000};
  /// How long repair's store of an object a fetch brought waits for credit and a device
  /// slot before it is left for repair's next try (StorageServerOptions::data_wait, the
  /// serving side's bound, and its figures). Present since 0.1.x as an unbounded wait;
  /// bounded from 0.8.6.
  std::chrono::milliseconds data_wait{120000};
  /// Repair's decision trace (each copy pushed, pull and local drop, in
  /// decision order), for tests: kind "repair" and the decision.
  std::function<void(std::string_view kind, std::string_view detail)> repair_trace;
  /// Told as a read's local and cache stages end, for tests.
  std::function<void(std::string_view stage)> read_trace;
  /// Told before each CONTROL object a commit's repeated claim writes on `target`, and here before each is
  /// made young, and before `target` is asked for each DATA object, for tests: it may block, so that something else
  /// lands between. Called on the claiming thread, for DATA on one thread for each member at once.
  std::function<void(const dannan::identity::NodeId& target, const ObjectId& id)> claim_repeat_trace;
  /// Told, from any thread, as each repair transfer is asked for, answered and stored,
  /// for finding where a transfer's time goes (the harness's trace). Thread-safe.
  std::function<void(std::string_view event)> repair_timing;
};

/// What one repair step works from: the availability survey's lists, never a
/// walk of the store or a probe of a peer (repair is diff only, the maintainer,
/// 2026-11-04).
struct DAGDA_EXPORT RepairLists {
  /// What is referenced, at its generation. With neither one nor `unnamed` repair does nothing.
  std::shared_ptr<const contract::InventoryHorizon> inventory;
  /// What is referenced and this node lacks, sorted: what the pull considers.
  std::shared_ptr<const std::vector<ObjectId>> pull;
  /// Per peer that answered for this inventory, what it lacks of what this node
  /// holds: what the push sends, to those peers, even while another could not
  /// answer (the maintainer, 2026-11-14).
  std::shared_ptr<const ledger::PeerLacks> lacks;
  /// Held by no reachable node: passed without asking anyone.
  std::function<bool(const ObjectId&)> unavailable;
  /// Per peer that answered, what it holds of what this node lacks: with `lacks`,
  /// how many copies each object has, so the one with fewest goes first. None: a
  /// pull's copies are not known, and it goes before every object whose are.
  std::shared_ptr<const ledger::PeerHolds> holds{};
  /// Whether an object the inventory does not name counts all the same, asked of each as it is
  /// sent: for a node with no owner, where `lacks` names everything held. None: only what the
  /// inventory names. Such an object is sent to those that lack it, and this node's copy of it is
  /// never dropped as surplus.
  std::function<bool(const ObjectId&)> unnamed{};
};

/// What a repair step did (Macha's RepairResult). A step starts transfers and does not
/// wait for them (the repair redesign, stage 4): what landed is reported by the step
/// after it, or by a drain.
struct DAGDA_EXPORT RepairResult {
  /// Object bytes that landed since the last step, either way.
  uint64_t bytes_transferred = 0;
  /// The offers' own bytes (offer_objects), which the credit pays for beside the
  /// objects' but which settle nothing (the repair redesign, stage 3).
  uint64_t offer_bytes = 0;
  /// What the credit pays for, from this step: each push's bytes as it is put on the
  /// wire, each pull's as it lands, and the offers'.
  uint64_t credit_spent = 0;
  /// The part of credit_spent that was past the step's budget: the one object a full
  /// bank may start though its copies cost more than the bank can hold. The caller owes
  /// it, and the next bytes wait until it is earned.
  uint64_t overdrawn = 0;
  /// Bytes still in the window as the step ends: transfers started and not landed.
  uint64_t in_flight = 0;
  size_t push_examined = 0;  ///< Objects the push looked at.
  size_t pull_examined = 0;  ///< Objects the pull looked at.
  /// Calls this step started.
  size_t remote_operations = 0;
  /// Objects this step wanted to pull and no peer would supply.
  size_t pull_unsourceable = 0;
  /// A whole pass ended, everything it started landed, and nothing it passed changed
  /// under it.
  bool complete = true;
  bool yielded = false;  ///< The step stopped early to let foreground work go first.
  /// The step stopped at an object needing a transfer the byte budget could
  /// not cover; that object is the first of the next step.
  bool credit_limited = false;
  /// How long from the end of a complete pass until the first object left waiting on a
  /// retry is due; empty when none waits. An owner that rests on a complete pass looks
  /// again then: nothing else says that a retry has come due. A pass that ended whole is
  /// not made again over the same lists while it rests, so a step then does what is due
  /// and is complete again.
  std::optional<std::chrono::milliseconds> retry_in{};
};

/// The bytes repair keeps in flight at once: the credit's burst (the repair redesign,
/// stage 4), so no number of its own. One transfer always starts into an empty window,
/// however large.
struct DAGDA_EXPORT RepairWindow {
  uint64_t bytes = 0;  ///< The window, in bytes.
};

/// Repair's progress and silent failures since start (Macha's
/// RepairDiagnostics, without the pass's gates, which are the driver's).
struct DAGDA_EXPORT RepairDiagnostics {
  /// Pull: an object this node should own that no peer would supply. Push:
  /// a listed local object that would not read back.
  uint64_t pull_unsourceable = 0;
  uint64_t local_unreadable = 0;              ///< Listed local objects that would not read back.
  std::vector<ObjectId> unsourceable_sample;  ///< Some of the objects no peer would supply, for Status.
  uint64_t push_examined = 0;                 ///< Objects the push looked at.
  uint64_t pull_examined = 0;                 ///< Objects the pull looked at.
  uint64_t bytes_transferred = 0;             ///< Object bytes moved, either way.
  uint64_t passes_completed = 0;              ///< Whole passes ended.
  bool push_phase_complete = false;           ///< The current pass's push has finished.
  uint64_t copies_pushed = 0;                 ///< Copies sent to peers.
  uint64_t copies_pulled = 0;                 ///< Copies taken from peers.
  uint64_t local_drops = 0;                   ///< Local copies dropped as surplus.
  /// The offers' bytes since start, and the bytes in repair's window now (the repair
  /// redesign, stage 4; they join Macha's /status repair section at the cutover).
  uint64_t offer_bytes = 0;
  uint64_t in_flight = 0;  ///< The bytes in repair's window now.
  /// What this node should hold and lacks, as the survey listed it for the last step. Most
  /// of it may have nothing to be done for it now: see pulls_due.
  uint64_t pulls_listed = 0;
  /// Of those, what the last step left to be tried: not yet come to in this pass, or on a
  /// retry whose time has come. Zero while a pass that ended whole rests.
  uint64_t pulls_due = 0;
};

/// The distributed store (requirements S22 to S29; Macha's
/// cluster/distributed_store.*), on Dannan.
///
/// Placement: Dannan's capacity placement under the store's scheme
/// (placement.h, Macha's salts) over the nodes advertising extents. An
/// object's replication set is its first `replication` owners over every
/// hosting node the roster knows, dead ones included; a write goes to the
/// active ones, local first.
///
/// Writes (S22, S23, S28): Macha's write path with the four levels in place
/// of its write_copies-only wait. Persisted and replicated seek their count
/// local first, spill past a peer stalled beyond write_stall or one that
/// refuses, and return on what landed when nothing more can be had promptly;
/// the rest is owed to prompt replication (a second copy) and repair. Durable
/// writes to every live member of the set and waits for each. With a caller's
/// deadline a write returns by it; with none it has no clock of its own, and every
/// call it waits on is bounded by call_no_progress. Every write returns evidence
/// naming each node, and a ticket: calls still in flight when the write returns run
/// on and report into it, and a durable write's ticket pushes the object to a member
/// that was dead once it is back.
///
/// Reads (S27): local, then the persistent cache, then remote owners and the
/// other ranked nodes in the replica selector's order; concurrent readers of
/// one object share one fetch and one buffer. has() is the local ground
/// truth.
///
/// CONTROL objects (S29): offered to every node, claimed on
/// metadata_write_copies nodes local first then nearest, fetched from any
/// peer at speculative priority without DATA credit.
///
/// Repair (requirements L9 to L11; Macha's distributed_store.cpp:2421-3087,
/// diff only): one bounded step at a time from the survey's lists. The push
/// sends what each peer is known to lack to the owners that lack it,
/// pipelined, at speculative priority, and drops this node's own copy of an
/// object it does not own once every owner holds it and nothing here claims
/// it: that is how objects move between nodes as placement changes (Macha has
/// no other cluster rebalance). The pull fetches what this node should own
/// and lacks, from the cache first, passing over what no reachable node
/// holds. Credit pays for bytes moved, never for finding out; a step yields
/// at operation boundaries and keeps what is in flight. Every copy repair
/// lands reaches the tickets that name its node pending.
///
/// Admission: work on this node's devices holds DATA credit and a DATA slot
/// of the device reserve across the device operation, never across a peer's
/// answer; CONTROL objects and claims hold a control slot and never DATA
/// credit (law 1).
///
/// Every call that waits on a peer takes a deadline. The blocking forms wait
/// on the network and the devices and must not run on one of the io
/// context's threads; the asynchronous forms post their completion to the
/// caller's executor, never inline. Thread-safe.
class DAGDA_EXPORT DistributedStore final : public ControlObjectSource {
 public:
  using WriteDone = std::function<void(WriteEvidence)>;   ///< A write's completion.
  using ReadDone = std::function<void(ReadResult)>;       ///< A read's completion.
  using RetainDone = std::function<void(RetainOutcome)>;  ///< A claim's completion.
  /// Where a CONTROL claim is made.
  enum class ClaimScope {
    everywhere,  ///< metadata_write_copies nodes, this one counted, nearest first; not every node.
    here,        ///< This node only.
    every_node   ///< Every node present.
  };

  /// What the store keeps objects and claims in; the node fills it.
  struct Stores {
    StoragePool& data;             ///< This node's DATA pool.
    LocalStore& control;           ///< This node's CONTROL store.
    PersistentBlockCache& cache;   ///< This node's cache.
    contract::ClaimStore& claims;  ///< This node's claims.
    /// The node's DATA credit and device reserve; null admits everything.
    DataResourceArbiter* credit = nullptr;
    IoReserve* io = nullptr;  ///< The node's device reserve; null admits everything.
    /// The ledger whose published inventory this node's half of an instant
    /// delete checks. None: no inventory.
    const contract::ObjectLedger* ledger = nullptr;
    /// When work of each class was last present, in Macha's meaning: object bytes
    /// this store moved and what the owner notes (an API request is a viewer), never
    /// every inbound request as Dannan's clocks count. None: the node's.
    dannan::status::ActivityClocks* activity = nullptr;
    /// The record of the copies this node's writes still owe, drained on its own thread as
    /// members come back. None: nothing is recorded, and only prompt replication and repair
    /// follow a short write.
    ledger::OwedCopies* owed = nullptr;
    /// Whether the ledger's inventory is still the owner's state, asked before an instant
    /// delete uses it. None: it is taken as current.
    const InventoryCurrency* currency = nullptr;
    /// The members that may lack claims this node has made, walked on the owed copies' thread.
    /// None: a claim a peer missed is not made again.
    ledger::ClaimDebts* claim_debts = nullptr;
    /// Where this node's half of an instant delete is recorded. None: no record is kept.
    DeleteNotes deletes{};
    /// How far a space's heads here have come, by which this node judges a claim it makes again on itself.
    /// None: every such claim is taken as still needed unless a recorded delete says otherwise.
    ReadSpaceHeads space_heads{};
  };

  /// How many copies of an object the nodes present hold (the copy count, Ilmarinen's ask; the
  /// maintainer's decision, 2026-12-03).
  struct CopyCount {
    ObjectId id{};  ///< The object asked of.
    /// Copies the store keeps of it: its replication set's size, every hosting node known.
    size_t wanted = 0;
    /// Nodes that answered they hold it, this node included: `holders`' size.
    size_t held = 0;
    std::vector<dannan::identity::NodeId> holders;     ///< Who holds it, sorted.
    std::vector<dannan::identity::NodeId> unanswered;  ///< Present hosting nodes that did not answer by the deadline, sorted.
    std::vector<dannan::identity::NodeId> absent;      ///< Members of its set not present, so not asked, sorted.
    /// This node records copies of it still owed (Stores::owed).
    bool owed = false;
  };

  /// What prompt replication has done since start.
  struct PromptReplicationStats {
    uint64_t queued = 0;           ///< Copies queued.
    uint64_t copies = 0;           ///< Copies landed.
    uint64_t failures = 0;         ///< Attempts that failed and were retried.
    uint64_t skipped_no_room = 0;  ///< Copies passed over: the peer had no room.
    uint64_t dropped = 0;          ///< Copies given up on.
  };

  /// The store's own completions run on the node's executor and its retries
  /// and ticket ages on the node's clock, both from `context.time()`.
  DistributedStore(dannan::Context& context, Stores stores, DistributedStoreOptions options = {});
  ~DistributedStore();
  DistributedStore(const DistributedStore&) = delete;
  DistributedStore& operator=(const DistributedStore&) = delete;

  /// The store begins to stop: every call it is waiting on a peer for is cancelled and answered
  /// at once, and none is placed after. A node calls it before it stops what calls through the
  /// store from threads of its own (the head replicator's claims), so its stop never waits out
  /// a call to a peer that does not answer (law 4). Idempotent; thread-safe; waits on nothing.
  void begin_stop() noexcept {
    _stopping.store(true, std::memory_order_release);
    _calls.stop();
    _control_fetch.begin_stop();
    stop_memory_waits();
  }

  /// Writes. The blocking forms throw std::runtime_error for bytes that are
  /// not the id's ("object hash mismatch") or larger than an extent.
  WriteEvidence write(const ObjectId& id, std::span<const uint8_t> data, WriteOptions options = {});
  /// The same, run on the store's workers, its evidence posted to `executor`, never inline.
  /// The executor must outlive stop(): calls in flight at stop are answered on it.
  void write(const ObjectId& id, Bytes data, WriteOptions options, boost::asio::any_io_executor executor, WriteDone done);
  /// Macha's forms: the id-returning ones throw StorageUnavailable when the
  /// write landed nowhere (or std::runtime_error when cancelled); the bool
  /// ones return whether it landed anywhere. Named no level they seek
  /// write_copies before they return, as Macha's do (dht.write_copies, whose
  /// default of 1 is the facade's to pass: this store's default is the maintainer's 2).
  ObjectId put(std::span<const uint8_t> data, WriteOptions options = {});
  /// Macha's put of a named object: whether it landed anywhere.
  bool put(const ObjectId& id, std::span<const uint8_t> data, WriteOptions options = {});
  /// Macha's put_deferred: the id, the write made durable by a later wait().
  ObjectId put_deferred(std::span<const uint8_t> data, WriteOptions options = {});
  /// Durable here and returned at once, the further copies owed to prompt
  /// replication; as put() on a node that hosts no extents.
  /// @deprecated A hosted system uses the form with a deadline. This one has none of its own:
  /// admission's window, and for a put elsewhere each peer's no-progress bound, end it.
  bool put_here(const ObjectId& id, std::span<const uint8_t> data, dannan::sched::FrameType frame = dannan::sched::FrameType::loader);
  /// The same ended by `deadline`: one time across admission here and a put elsewhere. False
  /// when no copy is known to have landed by then.
  bool put_here(const ObjectId& id, std::span<const uint8_t> data, dannan::sched::FrameType frame, std::chrono::milliseconds deadline);
  /// Written here and made durable by a later wait() on the evidence's ticket
  /// (Macha's put_deferred_here, whose batch the ticket replaces), the further
  /// copies owed to prompt replication; on a node that hosts no extents, or
  /// that refuses it, the first copy goes to the next in placement order.
  /// @deprecated As put_here's form without a deadline.
  WriteEvidence put_deferred_here(const ObjectId& id, std::span<const uint8_t> data, dannan::sched::FrameType frame = dannan::sched::FrameType::loader);
  /// The same ended by `deadline`, the evidence naming each copy still awaited.
  WriteEvidence put_deferred_here(const ObjectId& id, std::span<const uint8_t> data, dannan::sched::FrameType frame, std::chrono::milliseconds deadline);

  /// Tickets. status() waits on nothing: nothing for a ticket forgotten.
  /// wait() completes when the ticket settles or at the deadline, whichever
  /// comes first, and may be called again; for a deferred write it first asks
  /// each copy awaiting its barrier for it.
  std::optional<WriteEvidence> status(Ticket ticket) const;
  /// Completes on `executor` when the ticket settles or at the deadline.
  /// The executor must outlive stop(): calls in flight at stop are answered on it.
  void wait(Ticket ticket, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, WriteDone done);
  /// The same, waited for on this thread; nothing for a ticket forgotten.
  std::optional<WriteEvidence> wait(Ticket ticket, std::chrono::milliseconds deadline);
  /// A wait over many tickets (Macha's DurabilityBatch and its one
  /// durability_barrier): one evidence for each ticket, in the order given, a
  /// forgotten one's holding no ticket. Generations are cumulative within one
  /// node, process epoch, domain and backend instance, so each such place is
  /// asked for one barrier, at the highest generation any of the tickets names,
  /// and a place whose process has changed is probed once with every id that
  /// named it. Each ticket keeps its own level and evidence.
  using ManyDone = std::function<void(std::vector<WriteEvidence>)>;
  /// The wait over many, completing on `executor`.
  /// The executor must outlive stop(): calls in flight at stop are answered on it.
  void wait(std::vector<Ticket> tickets, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, ManyDone done);
  /// The same, waited for on this thread.
  std::vector<WriteEvidence> wait(const std::vector<Ticket>& tickets, std::chrono::milliseconds deadline);
  /// As wait(), but until no member is pending at all (WriteEvidence::
  /// complete): the report a ticket makes again once repair or prompt
  /// replication has landed the last copy it was owed.
  /// The executor must outlive stop(): calls in flight at stop are answered on it.
  void wait_complete(Ticket ticket, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, WriteDone done);
  /// The same, waited for on this thread.
  std::optional<WriteEvidence> wait_complete(Ticket ticket, std::chrono::milliseconds deadline);

  /// Reads.
  ReadResult read(const ObjectId& id, ReadOptions options = {});
  /// The same, run on the store's workers, its result posted to `executor`, never inline.
  /// The executor must outlive stop(): calls in flight at stop are answered on it.
  void read(const ObjectId& id, ReadOptions options, boost::asio::any_io_executor executor, ReadDone done);
  /// Macha's get: the bytes, or nothing when the read did not serve them.
  std::optional<Bytes> get(const ObjectId& id, ReadOptions options = {});
  /// The local ground truth: this node's pool holds it. Asks no peer.
  bool has(const ObjectId& id) const;
  /// In the pool or the cache.
  bool locally_available(const ObjectId& id) const;
  /// Macha's activity forms over the clocks above.
  void foreground_activity(uint64_t bytes) { _activity.note(dannan::sched::FrameType::foreground, bytes); }
  /// Notes read-ahead work of `bytes`.
  void interactive_activity(uint64_t bytes) { _activity.note(dannan::sched::FrameType::read_ahead, bytes); }
  /// Notes loader work of `bytes`.
  void loader_activity(uint64_t bytes) { _activity.note(dannan::sched::FrameType::loader, bytes); }
  /// Foreground bytes noted since the last take.
  uint64_t take_foreground_bytes() { return _activity.take_bytes(dannan::sched::FrameType::foreground); }
  /// Read-ahead bytes noted since the last take.
  uint64_t take_interactive_bytes() { return _activity.take_bytes(dannan::sched::FrameType::read_ahead); }
  /// Loader bytes noted since the last take.
  uint64_t take_loader_bytes() { return _activity.take_bytes(dannan::sched::FrameType::loader); }
  /// How long work of class `work` has been absent.
  std::chrono::milliseconds idle_for(dannan::sched::WorkClass work) const { return _activity.idle_for(work); }
  /// Macha's forms the filesystem and the catalogue call. held_here: as has().
  /// cache_local: a write through to this node's cache, if it has one; a failure
  /// is only that the cache did not take it. hydration_available: the node has a
  /// cache to fill. hydrate: true once the object is here, fetching it into the
  /// cache if not.
  bool held_here(const ObjectId& id) const { return has(id); }
  /// Writes through to this node's cache; false when the cache did not take it.
  bool cache_local(const ObjectId& id, std::span<const uint8_t> data);
  /// Whether the node has a cache to fill.
  bool hydration_available() const;
  /// True once the object is here, fetched into the cache if it was not. options.deadline,
  /// when positive, bounds the fetch and the cache's write together.
  bool hydrate(const ObjectId& id, ReadOptions options = {});
  /// Claims here whichever of `ids` this node holds, and returns the rest, sorted
  /// and unique (Macha's retain_data_here).
  std::vector<ObjectId> retain_data_here(const std::vector<ObjectId>& ids, const contract::RetentionDot& dot);
  /// Makes each of these DATA objects held here young, as LocalStore::renew does, and returns, sorted and unique, those this
  /// node does not hold: absent, marked by a delete, or on a disk that could not mark it, which goes
  /// offline. Asks no peer. Waits on the device, under each object's claim stripe.
  std::vector<ObjectId> renew_data_here(const std::vector<ObjectId>& ids);
  /// The same for CONTROL objects. Throws std::runtime_error when one held here cannot be made young.
  std::vector<ObjectId> renew_control_here(const std::vector<ObjectId>& ids);
  /// Changes when what this node can reach may have: the membership, or how many of
  /// its disks are online. A write parked as unreachable retries when it moves.
  uint64_t reachability_epoch() const noexcept;
  /// Waits until every opportunistic local copy queued so far is written or
  /// dropped.
  void wait_local_copies_settled();

  /// Placement.
  bool holds_extents() const;
  /// Whether this node is among the object's replication set.
  bool should_own(const ObjectId& id) const;
  /// Active hosting nodes in placement order: the first `replication` the
  /// owners, the rest fallbacks.
  std::vector<dannan::membership::NodeRecord> ranked(const ObjectId& id) const;
  /// Macha's statfs (FileSystem::logical_capacity, filesystem.cpp:2412 at f0597a4):
  /// over the active nodes that host extents, the water level at min(replication,
  /// nodes) replicas across failure domains (Dannan's placement::logical_capacity),
  /// and their advertised used over that many replicas, at most the total. With no
  /// hosting node known, or none with a capacity yet, this node's own pool, its used
  /// at most its limit. Waits on nothing.
  struct LogicalCapacity {
    uint64_t total = 0;  ///< Bytes the cluster can hold at the replication level.
    uint64_t used = 0;   ///< Bytes it holds now, at most the total.
  };
  /// The cluster's logical capacity, as above.
  LogicalCapacity logical_capacity() const;
  /// A write's two placements from one reading of the roster: the replication set
  /// (every hosting node known and not retired) and the order (the active ones), as replication_set
  /// and ranked give them, with no node in one and missing from the other's roster.
  struct WritePlacement {
    std::vector<dannan::membership::NodeRecord> set;    ///< The replication set.
    std::vector<dannan::membership::NodeRecord> order;  ///< The active hosting nodes, in placement order.
  };
  /// The object's two placements, as above.
  WritePlacement write_placement(const ObjectId& id) const;
  /// The replication set over every hosting node known, dead ones included and retired ones
  /// (Dannan's Nodes::retire) not.
  std::vector<dannan::membership::NodeRecord> replication_set(const ObjectId& id) const;
  /// The copy count: every hosting node present asked at once whether it holds `id`, the whole
  /// wait bounded by `deadline`. Waits on the network and the data device.
  CopyCount copies(const ObjectId& id, std::chrono::milliseconds deadline);
  /// The same on one of the store's workers, completing on `executor`; a store stopping answers
  /// with nobody asked.
  /// The executor must outlive stop(): calls in flight at stop are answered on it.
  void copies(const ObjectId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, std::function<void(CopyCount)> done);
  /// Objects whose copies this node still owes (Stores::owed); 0 without a record. Waits on nothing.
  size_t owed_count() const;
  /// The CONTROL copy count (contract 8; the maintainer's decision, 2026-12-06): every node
  /// present asked at once whether it holds the CONTROL object `id`, the whole wait bounded by
  /// `deadline`. `wanted` is every node known or still a member, the retired aside, since an
  /// offer reaches each; `absent` those not present; `owed` that this node records a CONTROL debt for it. Waits on the network and
  /// the state device.
  CopyCount control_copies(const ObjectId& id, std::chrono::milliseconds deadline);
  /// The same on one of the store's workers, completing on `executor`; a store stopping answers
  /// with nobody asked.
  /// The executor must outlive stop(): calls in flight at stop are answered on it.
  void control_copies(const ObjectId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, std::function<void(CopyCount)> done);
  /// CONTROL debts this node still records (an offer or a claim short of its scope); 0 without
  /// a record. Waits on nothing.
  size_t control_owed_count() const;
  /// The members that may lack claims this node has made (Stores::claim_debts), each list in id order.
  struct ClaimsOwed {
    std::vector<dannan::identity::NodeId> behind;    ///< Those walked now, or when they are back.
    std::vector<dannan::identity::NodeId> no_store;  ///< Those that run no store: walked should they run one.
    std::vector<dannan::identity::NodeId> unknown;   ///< Those marked that no roster names, until heard of again.
    size_t elsewhere = 0;                            ///< Claims kept by object, on objects not held here.
    size_t elsewhere_bound = 0;                      ///< How many may be, past which a commit is refused.
  };
  /// What is owed now; empty without a record. Waits on nothing.
  ClaimsOwed claims_owed() const;
  /// Whether `target` holds the object (has_object). Asks the peer.
  /// @deprecated It cannot tell a peer that does not hold the object from one that did not
  /// answer; the form with a deadline does.
  bool has_on(const dannan::membership::NodeRecord& target, const ObjectId& id);
  /// The same ended by `deadline`: nothing when the peer did not say by then.
  /// `silent` is set when it did not answer at all, and left when it refused.
  std::optional<bool> has_on(const dannan::membership::NodeRecord& target, const ObjectId& id, std::chrono::milliseconds deadline, bool* silent = nullptr);
  /// Whether `target` holds each object in a copy that reads back intact
  /// (have_valid_objects, at most 16 ids a request); an id it could not say
  /// for now is left out.
  /// @deprecated The form with a deadline; this one waits presence_call on a silent peer, and
  /// admission's window for each object here.
  std::map<ObjectId, bool> valid_on(const dannan::membership::NodeRecord& target, const std::vector<ObjectId>& ids);
  /// The same ended by `deadline`: an id not answered for by then is left out too.
  std::map<ObjectId, bool> valid_on(const dannan::membership::NodeRecord& target, const std::vector<ObjectId>& ids, std::chrono::milliseconds deadline);
  /// Puts the object on every hosting node present; how many took it.
  /// @deprecated The form with a deadline; this one asks one node after another, each with the
  /// whole bound of a transfer.
  size_t replicate_all(const ObjectId& id, std::span<const uint8_t> data, bool foreground = false);
  /// The same ended by `deadline`, every node asked at once, so a silent one costs the others
  /// nothing; a copy of the bytes is held for each until it answers. Waits on the network and
  /// the data device.
  SpreadEvidence replicate_all(const ObjectId& id, std::span<const uint8_t> data, std::chrono::milliseconds deadline, bool foreground = false);
  /// Removes the object from every node present that does not claim it
  /// (delete_object), and from this node's cache.
  /// @deprecated The form with a deadline; this one asks one node after another and says
  /// nothing of what it left.
  void erase_all(const ObjectId& id);
  /// The same ended by `deadline`, every node asked at once. A node that claims the object
  /// refuses. Waits on the network and the data device.
  SpreadEvidence erase_all(const ObjectId& id, std::chrono::milliseconds deadline);
  /// Makes a DATA object local: held and valid, else from the cache, else
  /// fetched. The claim walk's restorer.
  /// @deprecated A hosted system uses the form with a deadline, which names the peers given
  /// up on. This one has none of its own: admission's window and each peer's no-progress
  /// bound end it.
  bool ensure_local(const ObjectId& id, bool foreground = false);
  /// The same ended by `deadline`, which replaces options.deadline: one time across
  /// admission, the cache, the fetch and the write here.
  DataLocal ensure_local(const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline);
  /// The same, on the store's workers, its result posted to `executor`, never inline.
  void ensure_local(const ObjectId& id, ReadOptions options, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                    std::function<void(DataLocal)> done);
  /// The bytes of a DATA object held here, from the index, never a read; 0 when not held.
  uint64_t data_size(const ObjectId& id) const { return _data.payload_size(id); }

  /// One repair step: reports what landed since the last step, then tops up the window
  /// of transfers, the most urgent first, until `byte_budget` is spent, `window` is
  /// full, `should_yield` says so or nothing is left, and returns without waiting for
  /// what it started. A budget of the whole window, with nothing spent, starts one object
  /// whatever its copies cost (RepairResult::overdrawn): no later budget would be larger. Each transfer completes on the store's executor and is kept
  /// whatever the caller does meanwhile; a pull is stored by the store's workers as it
  /// lands. Single owner.
  RepairResult repair_step(const RepairLists& lists, uint64_t byte_budget, RepairWindow window, const std::function<bool()>& should_yield = {});
  /// Waits up to `deadline` for what repair has in flight, then reports what landed
  /// since the last step as a step would, starting nothing. For an owner's orderly stop
  /// and for tests. Single owner, as repair_step.
  RepairResult repair_drain(std::chrono::milliseconds deadline);
  /// Reads the node's retained memory ended, since start.
  ReadMemoryDiagnostics read_memory_diagnostics() const {
    return {_memory_never_fits.load(std::memory_order_relaxed), _memory_timed_out.load(std::memory_order_relaxed)};
  }
  /// Repair's progress and silent failures since start.
  RepairDiagnostics repair_diagnostics() const;
  /// What this node's repair is about to receive: the server answers a peer's
  /// offer from it (offer_book.h). Outlives the server that holds it.
  OfferBook& offers() noexcept { return _offers; }
  /// The link's estimated rate, from transfers of half an extent or more.
  double estimated_network_bps() const { return _network_bps.load(std::memory_order_relaxed); }

  /// Claims. retain_data claims each object on up to write_copies nodes that
  /// hold it, the presence asked in batches; it returns, sorted, the objects
  /// no node present holds. retain_control makes the objects local, offers
  /// them and claims them on the nodes `scope` names, local first then
  /// nearest; false only when the local claim did not hold. Each claiming
  /// node checks `writer` as it checks a write (WriteScope); a node that
  /// refuses it claims nothing.
  /// @deprecated Use the form with a deadline, which names what it gave up on. This one is
  /// bounded by claim_bound().
  std::vector<ObjectId> retain_data(const std::vector<ObjectId>& ids, const contract::RetentionDot& dot, const WriteScope& writer = {});
  /// The DATA claim, as above, ending by `deadline`: every call is placed within what is
  /// left. A round that asks who holds what takes at most half of it and the claims leave a
  /// quarter, so a silent node leaves time for the others; it is asked nothing more, and is
  /// named (DataClaim).
  DataClaim retain_data(const std::vector<ObjectId>& ids, const contract::RetentionDot& dot, const WriteScope& writer, std::chrono::milliseconds deadline);
  /// The CONTROL claim, as above, ending by `deadline`: the peers it needs are asked side
  /// by side, every call placed within what is left, and when the deadline passes no
  /// further call is placed. What it fell short of is named and owed (ControlClaim).
  ControlClaim retain_control(const std::vector<ObjectId>& ids, const contract::RetentionDot& dot, ClaimScope scope, const WriteScope& writer,
                              std::chrono::milliseconds deadline);
  /// The CONTROL claim, bounded by claim_bound().
  /// @deprecated Use the form with a deadline, which names what it gave up on.
  bool retain_control(const std::vector<ObjectId>& ids, const contract::RetentionDot& dot, ClaimScope scope = ClaimScope::everywhere,
                      const WriteScope& writer = {});
  /// Records, durably before it returns, that every other member is owed the claims just made here
  /// under `dot`; `elsewhere` are the DATA objects among them not held here. Names the attempt on
  /// the peers, which ends in claim_on_members() or leave_claims_to_walk(); zero when nobody is
  /// owed or no record is kept. Throws ledger::ClaimDebtsFull, having kept nothing, past the
  /// record's bound. Waits on the state device.
  uint64_t owe_claims(const contract::RetentionDot& dot, const std::vector<ObjectId>& elsewhere);
  /// The peers' share of a commit's claims, made in `space`, under the ticket owe_claims() gave. Each
  /// present member judges each claim itself: it makes it, or says that it is over, or that it lacks the
  /// object. A CONTROL object lacking is sent to it. A DATA object is placed again, on members that lack
  /// it, only while fewer than write_copies hold it. A member that gave no answer for a claim, or could not
  /// tell, is walked. Bounded by claim_bound(). Waits on the network.
  void claim_on_members(const contract::SpaceId& space, const contract::RetentionDot& dot, const std::vector<ObjectId>& data,
                        const std::vector<ObjectId>& control, uint64_t ticket);
  /// The attempt `ticket` names will not be made: each member owed is walked. Waits on nothing.
  void leave_claims_to_walk(uint64_t ticket) noexcept;
  /// The bound a claim given no deadline runs within: what one peer's claim could take
  /// before contract version 9 (two control calls and a metadata call).
  std::chrono::milliseconds claim_bound() const { return 2 * _options.control_call + _options.metadata_call; }
  /// The bound a CONTROL fetch given no deadline runs within: one peer's metadata call, for
  /// every peer at once.
  std::chrono::milliseconds fetch_bound() const { return _options.metadata_call; }
  /// Either claim, run on the store's workers and its outcome posted to
  /// `executor`, never inline. `scope` is read for CONTROL only. Either claim's
  /// work ends by `deadline`, as the forms above with one.
  /// The executor must outlive stop(): calls in flight at stop are answered on it.
  void retain(contract::RetentionClass type, std::vector<ObjectId> ids, contract::RetentionDot dot, WriteScope writer, ClaimScope scope,
              std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, RetainDone done);
  /// The same, bounded by claim_bound().
  /// @deprecated Use the form with a deadline.
  /// The executor must outlive stop(): calls in flight at stop are answered on it.
  void retain(contract::RetentionClass type, std::vector<ObjectId> ids, contract::RetentionDot dot, WriteScope writer, ClaimScope scope,
              boost::asio::any_io_executor executor, RetainDone done);

  /// The instant delete of DATA objects (remove.h): every node present is
  /// asked (remove_objects; this node through remove_here), each checks
  /// `writer` as it checks a write, releases the claims `observed` dominates
  /// and drops its copy where no claim remains and its inventory does not
  /// refer to it; a member of an object's replication set that is not present
  /// is named unreachable. Each peer is asked within min(deadline,
  /// control_call). The blocking form runs on the caller's thread; the
  /// asynchronous form on the store's workers, its evidence posted to
  /// `executor`, never inline.
  using RemoveDone = std::function<void(RemoveEvidence)>;
  /// What remove() waits on.
  static constexpr dannan::sched::Waits remove_waits = remove_here_waits | dannan::sched::Waits::network | dannan::sched::Waits::locks;
  /// The instant delete, on the caller's thread.
  RemoveEvidence remove(const std::vector<ObjectId>& ids, const contract::RetentionClock& observed, const WriteScope& writer,
                        std::chrono::milliseconds deadline);
  /// The instant delete, on the store's workers, its evidence posted to `executor`.
  /// The executor must outlive stop(): calls in flight at stop are answered on it.
  void remove(std::vector<ObjectId> ids, contract::RetentionClock observed, WriteScope writer, std::chrono::milliseconds deadline,
              boost::asio::any_io_executor executor, RemoveDone done);

  /// A listing's completion, with its evidence.
  using UnreferencedDone = std::function<void(UnreferencedEvidence)>;
  /// What unreferenced() waits on.
  static constexpr dannan::sched::Waits unreferenced_waits = unreferenced_here_waits | dannan::sched::Waits::locks;
  /// One page of the DATA objects this node holds that nothing names and no claim holds
  /// (unreferenced.h), on the store's workers, its evidence posted to `executor`, never inline. The
  /// walk ends unfinished at `deadline`, and when the store stops.
  void unreferenced(UnreferencedQuery query, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, UnreferencedDone done);
  /// Offers CONTROL objects this node holds to every other node present: each
  /// is asked what it lacks and sent only that, at speculative priority. Every
  /// peer is asked at once and the whole offer ends by `deadline`; a peer that
  /// had not taken every object by then is named in ControlOffer::given_up and
  /// owed. On the caller's thread.
  /// With a claim, every node counted in ControlOffer::held_by has first claimed every object for the
  /// put, those it held already included.
  ControlOffer offer_control(const std::vector<ObjectId>& ids, std::chrono::milliseconds deadline,
                             const std::optional<contract::PutClaim>& claim = std::nullopt);
  /// The same, on the store's workers, its result posted to `executor`, never inline.
  /// The executor must outlive stop(): calls in flight at stop are answered on it.
  void offer_control(std::vector<ObjectId> ids, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                     std::function<void(ControlOffer)> done, std::optional<contract::PutClaim> claim = std::nullopt);
  /// The same, bounded by control_call and metadata_call together: what one peer
  /// could take before contract version 9, now for every peer at once.
  /// @deprecated Use offer_control(ids, deadline) or its asynchronous form.
  ControlOffer offer_control(const std::vector<ObjectId>& ids);
  /// Makes a CONTROL object local, fetching it from a peer that holds it.
  bool ensure_control_local(const ObjectId& id) override;
  /// The same, every peer asked at once at `frame` and the whole wait `bound` at most, for a caller
  /// that must not wait on the network longer (a peer's history push applied in its handler).
  bool ensure_control_local_within(const ObjectId& id, std::chrono::milliseconds bound, dannan::sched::FrameType frame);
  /// The same for repair: the present peers asked in turn, the whole of it ended by `deadline`, so one
  /// copy crosses the link. The result says the bytes that came. On the caller's thread, which waits.
  ControlLocal ensure_control_local_in_turn(const ObjectId& id, std::chrono::milliseconds deadline);
  /// For repair: asks `target` which of `ids` it lacks and sends it those held here, up to `budget`
  /// bytes but one at least. A peer that does not answer the question is sent nothing. A copy it takes
  /// is owed its claims there. The whole of it ends by `deadline`. On the caller's thread, which waits.
  ControlPush push_control_to(const dannan::membership::NodeRecord& target, std::span<const ObjectId> ids, uint64_t budget, std::chrono::milliseconds deadline);
  /// Made local by `deadline` (contract version 9): every present peer asked at once, the
  /// first copy that checks kept, the work ended by the deadline. The result names the peers
  /// asked and those given up on.
  ControlLocal ensure_control_local(const ObjectId& id, std::chrono::milliseconds deadline);
  /// The same, on the store's workers, its result posted to `executor`, never inline.
  /// The executor must outlive stop(): calls in flight at stop are answered on it.
  void ensure_control_local(const ObjectId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                            std::function<void(ControlLocal)> done);

  /// What prompt replication has done since start.
  PromptReplicationStats prompt_replication_stats() const;
  /// The measured transfers to and from `node`.
  ReplicaTransferStats replica_stats(const dannan::identity::NodeId& node) const { return _selector.stats(node); }
  /// The clocks moved other than with the steady clock (a test's stepped
  /// time): retries due by them are looked at now.
  void time_advanced();

 private:
  struct Shared;
  struct TicketRecord;
  struct WriteRun;
  struct SharedFetch;
  struct Job;
  struct RepairState;
  struct RepairPlan;
  struct RepairLanded;
  struct RepairLanding;

  WriteEvidence run_write(const ObjectId& id, std::span<const uint8_t> data, const WriteOptions& options, std::shared_ptr<TicketRecord> into = {});
  std::shared_ptr<TicketRecord> new_ticket(const ObjectId& id, Durability level, bool deferred);
  void check_write(const ObjectId& id, std::span<const uint8_t> data) const;
  std::vector<dannan::membership::NodeRecord> hosting(const std::vector<dannan::membership::NodeRecord>& nodes) const;
  /// The principal and prefix as the replicas are told them: this node under
  /// the domain's name where the caller named none.
  message::WritePrincipal writer_of(const std::optional<dannan::contract::Principal>& principal, const std::string& prefix) const;
  /// This node's check of a writer before it stores; the refusal's text, or
  /// nothing when allowed.
  std::optional<std::string> scope_refusal(const message::WritePrincipal& writer) const;

  /// Queues a job for the workers; false when `ephemeral_bytes` would take the
  /// ephemeral queue past its bound.
  bool submit(std::function<void()> job, size_t ephemeral_bytes = 0);
  void worker_loop(std::stop_token stop);
  /// A copy acknowledged by `node` outside a write's own calls (prompt
  /// replication, a ticket's catch-up): every ticket for `id` hears of it, but one written under a
  /// claim only of a copy put under that claim: nothing else keeps the object there for it.
  void note_acknowledged(const ObjectId& id, const dannan::identity::NodeId& node, const std::optional<contract::PutClaim>& claim = std::nullopt);
  void on_roster(const dannan::RosterChange& change);
  /// The put's number is closed, there or here, so no copy on `node` can count for it any more: that
  /// copy is refused, saying `why`, in every ticket for `id` under the claim. One that answered
  /// already, or whose barrier is still to be asked for, is left as it is.
  void note_put_closed(const ObjectId& id, const dannan::identity::NodeId& node, const contract::PutClaim& claim, const std::string& why);
  /// Whether a release here had seen the put's number: no holder is to make its claim after that.
  bool released_here(contract::RetentionClass object_class, const ObjectId& id, const contract::PutClaim& claim) const;
  void catch_up(const ObjectId& id, const dannan::membership::NodeRecord& node, const std::optional<contract::PutClaim>& claim);
  /// Asks for what the tickets' copies awaiting a barrier owe, one barrier a
  /// place (wait(), over many tickets).
  /// Every call ends by `until`, the probe after a refusal included.
  void run_barriers(const std::vector<std::shared_ptr<TicketRecord>>& records, dannan::contract::TimePoint until);
  void wait_until(Ticket ticket, bool complete, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, WriteDone done);
  /// Sets the wait going; the ticket when its barriers are still to be asked for.
  std::shared_ptr<TicketRecord> arm_wait(Ticket ticket, bool complete, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor,
                                         WriteDone done);
  /// The synchronous waits, on the caller's thread: its barriers asked there, its
  /// answers filled under a condition, nothing posted to the executor. Waits up to
  /// `deadline`. A forgotten ticket's evidence holds no ticket.
  std::vector<WriteEvidence> wait_here(const std::vector<Ticket>& tickets, bool complete, std::chrono::milliseconds deadline);

  /// Admission for this node's devices: DATA credit and a DATA slot, as
  /// store::admit_data takes `wait`; a control slot.
  std::optional<DataAdmission> admit_data(dannan::sched::FrameType frame, uint64_t bytes, std::optional<std::chrono::milliseconds> wait,
                                          std::atomic_bool* cancelled = nullptr) const;
  std::optional<IoReserve::Slot> admit_control() const;
  /// How a peer's put or fetch is watched: it has no other limit past a caller's own.
  dannan::net::CallWatch peer_call_watch() const;
  /// A synchronous call other than a transfer: control_no_progress.
  dannan::net::CallWatch control_call_watch() const;
  // Routes::call_and_wait that a stop cancels (begin_stop): answered by the deadline, or at once
  // with a failure once the store is stopping.
  dannan::net::CallOutcome call_and_wait(const dannan::membership::NodeRecord& target, dannan::net::MessageType type, dannan::net::Bytes payload,
                                         dannan::sched::FrameType frame, std::chrono::milliseconds deadline, dannan::net::CallWatch watch = {});
  void note_network(uint64_t bytes, std::chrono::steady_clock::duration elapsed);
  void trace_repair(const std::string& detail) const;
  void time_repair(const std::string& event) const;
  void note_unsourceable(const ObjectId& id);
  void note_local_unreadable(const ObjectId& id);

  /// `classes`: what the copy says of itself (said_or_known()). `claim`: the claim the peer makes before
  /// it stores the copy; this node itself takes none here and answers false. `put_closed`, when given, is
  /// set when the peer refused the claim because its number is closed there.
  bool put_on(const dannan::membership::NodeRecord& target, const ObjectId& id, std::span<const uint8_t> data, const ledger::PutClasses& classes,
              dannan::sched::FrameType frame, std::optional<std::chrono::milliseconds> within = std::nullopt,
              const std::optional<contract::PutClaim>& claim = std::nullopt, bool* put_closed = nullptr);
  /// What is recorded of a copy, or sent with it: what its source said, if it said anything; else what
  /// the ledgers here record; else of unknown class if this node ever cached or named one, or its
  /// stored kind's. Asked after the bytes are in hand. Waits as StoragePool::classes does.
  ledger::PutClasses said_or_known(const ObjectId& id, const ledger::PutClasses& said) const;
  /// What a claim ending by a deadline has left, and the nodes that did not answer it.
  struct ClaimBound {
    std::function<std::chrono::milliseconds()> remaining;
    std::set<dannan::identity::NodeId> silent;
  };
  /// Whether `target` holds the object; nothing when it did not answer within `bound`.
  std::optional<bool> probe_on(const dannan::membership::NodeRecord& target, const ObjectId& id, std::chrono::milliseconds bound);
  /// What asking for a read's memory came to: the lease, or none and whether none ever could be.
  struct ReadMemory {
    std::optional<dannan::sched::RetainedMemoryLedger::Lease> lease;
    bool never_fits = false;
  };
  /// An extent of the reader's class of the node's memory, in one wait that the release, the
  /// read's deadline, its cancel or the store's stop ends. With no deadline of its own a
  /// foreground read waits call_no_progress and background work control_call, after which its
  /// owner tries again later. One its class could never hold is refused at once.
  ReadMemory read_memory(const ReadOptions& options, bool own_deadline, dannan::contract::TimePoint until);
  /// Ends every wait for memory, and refuses those that come after. Waits on nothing.
  void stop_memory_waits() noexcept;
  /// The stages, then how the read ended.
  ReadResult read_impl(const ObjectId& id, const ReadOptions& options);
  ReadResult read_stages(const ObjectId& id, const ReadOptions& options);
  /// Adds this node to a read's absences when it `missed` the object with every disk online,
  /// and its claim on it. Waits on local I/O only.
  void add_own_absence(const ObjectId& id, bool missed, ReadResult& result) const;
  /// One wait on the object's fetch, joined or led; `joined` says which.
  ReadResult await_fetch(const ObjectId& id, const ReadOptions& options, bool opportunistic_persist, dannan::contract::TimePoint deadline, bool& joined);
  /// `until`: the deadline a read's earlier stages already ran on.
  ReadResult get_remote(const ObjectId& id, const ReadOptions& options, bool opportunistic_persist,
                        std::optional<dannan::contract::TimePoint> until = std::nullopt);
  bool put_here_by(const ObjectId& id, std::span<const uint8_t> data, dannan::sched::FrameType frame, std::optional<dannan::contract::TimePoint> until);
  std::map<ObjectId, bool> valid_by(const dannan::membership::NodeRecord& target, const std::vector<ObjectId>& ids,
                                    std::optional<dannan::contract::TimePoint> until);
  /// What is left until `until`, never less than zero; no_caller_deadline with none.
  std::optional<std::chrono::milliseconds> left_of(const std::optional<dannan::contract::TimePoint>& until) const;
  DataLocal make_local(const ObjectId& id, const ReadOptions& options, std::optional<dannan::contract::TimePoint> until);
  /// Joins the fetch of `id` in flight, or leads a new one, as one more waiter; `on_done`
  /// is told once it is done, outside its lock.
  /// `sample_link`: a fetch it leads teaches the link's estimate as it lands; repair's do
  /// not, as its window samples the link from everything it moved.
  /// `served_by`: the node whose copy it is, with a result.
  /// `joined`: set to whether the fetch was in flight already.
  using FetchDone = std::function<void(ObjectData result, FetchAnswer answer, std::optional<dannan::identity::NodeId> served_by)>;
  std::shared_ptr<SharedFetch> start_fetch(const ObjectId& id, const ReadOptions& options, bool opportunistic_persist, FetchDone on_done = {},
                                           bool sample_link = true, bool* joined = nullptr);
  /// What landed in repair's window leaves to do: the storage event once a drain, and a
  /// sample for the link's estimate.
  void repair_landed(const RepairLanding& landing);
  /// A pull of many from `peer`, holding an extent of repair's window until it ends. What
  /// its answer leaves is asked for again at once, on the same extent, while `allowance`
  /// (bytes of the step's credit set aside for it) covers another extent; past that it
  /// is left for the next step. Waits on nothing.
  void fetch_many_from(dannan::membership::NodeRecord peer, std::vector<ObjectId> ids, uint64_t seq, uint64_t extent, uint64_t allowance);
  /// Repair's window: what landed since the last step applied to repair's state and
  /// `result`, then the pass ended if everything it started has landed; and a step's
  /// figures added to the counters.
  void settle_repair(RepairResult& result);
  /// A push whose copies have all landed, or none was sent: its retries and the local
  /// drop, or sent again when a copy did not arrive.
  void finish_push(RepairPlan& plan, RepairResult& result);
  void finish_repair_pass(RepairResult& result);
  void report_repair(RepairResult& result);
  void fetch_next(const std::shared_ptr<SharedFetch>& fetch);
  // Whether no other node has ever been a member, so this one's word is everyone's.
  bool whole_cluster() const;
  void fetched(const std::shared_ptr<SharedFetch>& fetch, const dannan::membership::NodeRecord& target, ReplicaWorkClass work,
               std::chrono::steady_clock::time_point started, dannan::net::CallOutcome outcome);
  void finish_fetch(const std::shared_ptr<SharedFetch>& fetch, ObjectData result, FetchAnswer answer, std::optional<dannan::identity::NodeId> served_by);
  /// `source`: the node that served the bytes; none for bytes from the cache. `classes`: what it
  /// said of them.
  void enqueue_local_copy(const ObjectId& id, std::span<const uint8_t> data, const ledger::PutClasses& classes, bool promote,
                          std::optional<dannan::identity::NodeId> source);
  void local_writer_loop(std::stop_token stop);
  void queue_prompt_replication(const ObjectId& id);
  void prompt_replication_loop(std::stop_token stop);
  // Records that `id` owes copies, under the claim it was put with; a failed record is logged.
  void note_owed(const ObjectId& id, const std::optional<contract::PutClaim>& claim);
  // Every node known that has not been retired. One that is known, away and no agreed member was
  // retired: a node joins the agreed roster when it is first heard of, and only a retirement or
  // an identity reset takes it out.
  std::vector<dannan::membership::NodeRecord> cluster() const;
  // Who a CONTROL object is for: this node, every node of cluster(), and every agreed member, one
  // forgotten at Dannan's horizon included.
  std::set<dannan::identity::NodeId> everyone() const;
  // Takes the retired out of `roster.all`, as cluster().
  void drop_retired(dannan::RosterSnapshot& roster) const;
  // replication_set() over `nodes`, one reading of cluster().
  std::vector<dannan::membership::NodeRecord> replication_set(const ObjectId& id, const std::vector<dannan::membership::NodeRecord>& nodes) const;
  // The agreed members that may belong in an object's set and are in none, by `known`, a reading of
  // cluster() made before this: those not in it, forgotten after Dannan's horizon away
  // (NodeConfig::forget_after), and those last heard of before their store had opened
  // (hosting_advert without extents_advert). A member stood down or drained is still one; a retired
  // one is not, nor one that holds no DATA.
  std::set<dannan::identity::NodeId> unheard_members(const std::vector<dannan::membership::NodeRecord>& known) const;
  void wake_owed() DANNAN_EXCLUDES(_owed_mutex);

  // The owed pass. The owed thread reads what is owed (build_owed_pass) and gives it to one lane for each
  // peer, a thread of its own, so that a peer that does not answer holds back nothing owed to another.
  // A debt is paid by votes: each lane adds its peer's yes, and the one that completes the membership as
  // it then is pays it.
  struct OwedPass;
  class OwedLanes;
  // Reads the debts, which peer each is owed to and who is to be walked. Those of a number released here
  // are owed plainly first; the CONTROL objects owed and no longer here go to `lost`. Null when stopped.
  std::shared_ptr<OwedPass> build_owed_pass(std::set<ObjectId>& lost, const std::stop_token& stop);
  // Marks every member known, drops the marks of the retired, and leaves in the pass who is to be walked.
  void mark_walks(OwedPass& pass);
  // One peer's lane, over this pass, the copies that landed on it, and what it is given meanwhile. Either
  // may be empty.
  struct PlacedCopy;
  void owed_lane(const std::stop_token& stop, const dannan::identity::NodeId& peer, std::shared_ptr<OwedPass> pass, std::vector<PlacedCopy> placed);
  // Pays the peer what the pass owes it. The incarnation that left a question unanswered, if one did.
  std::optional<dannan::identity::NodeId> pay_pass(const std::stop_token& stop, const dannan::identity::NodeId& peer, OwedPass& pass);
  // Each false when the peer did not answer, the rest of the section left to a later pass that begins past
  // the debt it did not answer for.
  bool pay_control(const std::stop_token& stop, const dannan::membership::NodeRecord& target, OwedPass& pass);
  bool pay_data(const std::stop_token& stop, const dannan::membership::NodeRecord& target, OwedPass& pass);
  // Makes a CONTROL claim of `writer`'s on `target`, which may be this node, and sends a peer the objects it
  // says it lacks, each with the claim. True when each claim stands there or is over there. `silent` is set
  // when the peer did not answer the claims, and it is then sent no object.
  bool pay_control_claim(const dannan::membership::NodeRecord& target, const std::vector<ObjectId>& ids, const contract::RetentionDot& dot,
                         const message::WritePrincipal& writer, bool& silent);
  // True when `target` holds the object, sent now if it said it lacks it. Under a claim it makes that
  // before it says what it holds, and one that does not answer is sent nothing. A number closed there, or
  // released here, is owed to nobody: the copies are then owed plainly.
  bool pay_copy(const std::stop_token& stop, const dannan::membership::NodeRecord& target, OwedPass& pass, size_t debt, bool& silent);
  // Pays a DATA debt once every member of its set has said yes, and never while the set is short of the
  // copies kept and a member is unheard of (unheard_members); a CONTROL offer once every node known has;
  // a CONTROL claim once as many as were sought have.
  void settle_data(OwedPass& pass, size_t debt, const std::set<dannan::identity::NodeId>& yes);
  void settle_control(OwedPass& pass, size_t slice, const std::set<dannan::identity::NodeId>& yes);
  // Turns the debts of a closed number into plain ones.
  void owe_plainly(const ledger::DataDebt& debt);
  void owe_plainly(const std::vector<ledger::ControlDebt>& debts);
  bool stopping(const std::stop_token& stop) const;
  // What a member says of a put's claim and the object: that the claim stands there and it holds the
  // object, durably; that it is not known to hold it so; that the number is closed, which only this node
  // says here, a peer saying it to the put; or nothing.
  enum class ClaimedOn : uint8_t { silent, holds, lacks, closed };
  ClaimedOn claimed_on(const dannan::membership::NodeRecord& target, const ObjectId& id, const contract::PutClaim& claim, bool* silent = nullptr);
  // Records CONTROL debts; a failed record is logged, and the write it follows stands.
  void note_control_owed(const std::vector<ledger::ControlDebt>& debts);
  // Asks every peer at once for each of `lost`, objects owed and no longer held here: one that
  // comes back is paid by the next pass; one every other node on the roster answers it does not
  // hold is gone, and its debts forgotten. Silence, a refusal or a node away is no such answer,
  // and keeps them. Takes about owed_retry at most, the next pass going on where this one ended.
  void recover_lost_control(const std::set<ObjectId>& lost, const std::stop_token& stop);
  void owed_loop(std::stop_token stop) DANNAN_EXCLUDES(_owed_mutex);
  void send_copies(const ObjectId& id, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, std::function<void(CopyCount)> done,
                   bool control);

  // Walks one member behind, a bounded step at a time, until it is done, a step fails or owed_retry has
  // passed. `apart`: the members that hold no claim by object back.
  void walk_claims(const std::stop_token& stop, const dannan::membership::NodeRecord& member, const std::set<dannan::identity::NodeId>& apart);
  // The claims of one step, and how many dots it may have: each is a message and a journal frame on the peer.
  using ClaimsByDot = std::map<contract::RetentionDot, std::vector<ObjectId>>;
  static constexpr size_t most_dots_a_step = 64;
  // Makes again on `target` the claims of `by_dot`, on what it holds. False when any is still owed: the member
  // did not answer, or could not yet tell whether the claim is over.
  bool claim_step(const dannan::membership::NodeRecord& target, contract::RetentionClass object_class, const ClaimsByDot& by_dot);
  // What a member answered for one commit's claims: whether every one is settled there, and which DATA objects
  // stand there or are lacking.
  struct MemberClaims;
  // Makes the claims of `claim.ids` again on `target`, and sends it the CONTROL objects it lacks. An object
  // whose claim is over there is in neither list.
  MemberClaims claim_on_member(const dannan::membership::NodeRecord& target, const contract::SpaceId& space, const contract::RetentionDot& dot,
                               const std::vector<ObjectId>& data, const std::vector<ObjectId>& control,
                               const std::function<std::chrono::milliseconds()>& remaining);
  // Sends `target` CONTROL objects it lacks, each with its claim. False when any is left without an answer
  // that settles it, or is not here to send.
  bool send_control_claimed(const dannan::membership::NodeRecord& target, const std::optional<contract::SpaceId>& space, const contract::RetentionDot& dot,
                            const std::vector<ObjectId>& lacking, const std::function<std::chrono::milliseconds()>& remaining,
                            const message::WritePrincipal& writer);
  // The same as repeat_on() for one DATA object on this node itself.
  std::optional<message::Repeated> repeat_here(const message::RepeatedClaim& claim, const std::function<std::chrono::milliseconds()>& remaining,
                                               const ObjectData& object);
  // One message of claims made again on `target`, at most max_repeat_batch ids, with the bytes of the one object
  // they name when `object` is given. The member's answer for each id of each claim in order, or nothing when it
  // gave none within `remaining`. For this node itself when no `writer` is given. `silent` is set when the
  // message had no reply at all.
  std::optional<std::vector<message::Repeated>> repeat_on(const dannan::membership::NodeRecord& target, contract::RetentionClass object_class,
                                                          std::vector<message::RepeatedClaim> claims,
                                                          const std::function<std::chrono::milliseconds()>& remaining, const ObjectData* object = nullptr,
                                                          const message::WritePrincipal* writer = nullptr, bool* silent = nullptr);

  // A copy pushed to a peer carries this node's claims on the object, made there once it lands: a node
  // that never claimed an object never frees its copy. Marks `peer` behind, durably, before the bytes go,
  // when the object is claimed here; the ticket, or zero, goes to note_placed() with the answer.
  uint64_t owe_placed(const dannan::identity::NodeId& peer, contract::RetentionClass object_class, const ObjectId& id);
  // What went to a peer with a copy, for note_placed().
  struct CopySent {
    dannan::identity::NodeId peer;
    contract::RetentionClass object_class = contract::RetentionClass::data;
    ObjectId id;
    // owe_placed()'s.
    uint64_t ticket = 0;
    // The claims it carries, in the message's order; none when there were none here.
    std::vector<contract::RetentionDot> claims;
  };
  struct CopyMessage {
    dannan::net::MessageType type{};
    Bytes payload;
    CopySent sent;
  };
  static constexpr size_t most_claims_with_a_copy = 1024;
  // A copy this node sends of its own accord, in repair or for an owed or prompt copy, and not for a caller's
  // write. It carries this node's claims on the object, and the peer judges each before it takes the copy, so
  // one a delete removed there does not come back. A plain put when nothing here claims it. Marks as
  // owe_placed() does.
  CopyMessage copy_message(const dannan::identity::NodeId& peer, contract::RetentionClass object_class, const ObjectId& id, std::span<const uint8_t> data,
                           std::chrono::milliseconds within, const ledger::PutClasses& classes);
  // What came of one: over when each claim it carried had ended there, so the peer took no copy and wants none.
  enum class Copied : uint8_t { held, over, not_taken };
  // Sends such a copy of a DATA object and waits.
  Copied copy_on(const dannan::membership::NodeRecord& target, const ObjectId& id, std::span<const uint8_t> data, const ledger::PutClasses& classes,
                 dannan::sched::FrameType frame, std::optional<std::chrono::milliseconds> within = std::nullopt);
  // The answer to a copy_message(). Called on the executor.
  Copied note_placed(const CopySent& sent, const dannan::net::CallOutcome& outcome) DANNAN_EXCLUDES(_owed_mutex);
  // Leaves one to the owed thread, or to the walk past placed_claims of them.
  void settle_placed(PlacedCopy copy) DANNAN_EXCLUDES(_owed_mutex);
  // The answer to a plain put. Leaves it to the owed thread, which gives it to the peer's lane. Called on the
  // executor.
  void note_placed(const dannan::identity::NodeId& peer, contract::RetentionClass object_class, const ObjectId& id, uint64_t ticket,
                   const dannan::net::CallOutcome& outcome) DANNAN_EXCLUDES(_owed_mutex);
  // Gives the copies that landed since the last call to their peers' lanes, which make the claims: a peer
  // that does not answer holds back no other. The owed thread's.
  void claim_placed() DANNAN_EXCLUDES(_owed_mutex);
  // Makes the claims of the copies that landed on `peer`, and settles their marks. The lane's.
  void claim_placed_on(const std::stop_token& stop, const dannan::identity::NodeId& peer, std::vector<PlacedCopy>& placed);
  // A copy fetched from a peer carries that peer's claims on the object, made here before the copy is
  // stored: one stored first could be left by a crash with none, and never be freed. Both wait on the
  // peer and on the state device, so they are for a store job or a caller's thread, holding no DATA
  // credit. How many of the leading `ids` `source` answered for, their claims recorded.
  size_t adopt_claims(const dannan::membership::NodeRecord& source, std::span<const ObjectId> ids, std::chrono::milliseconds within);
  // The same for one object: from `source`, or with none (bytes from the cache) from every member present
  // that runs a store and answers. False when none asked answered; true with nobody to ask.
  bool adopt_claims(const ObjectId& id, const std::optional<dannan::identity::NodeId>& source, std::chrono::milliseconds within);
  bool record_claims(const ClaimsByDot& by_dot);
  // Makes on `target` the claims of one step on from `cursor`, and moves `cursor` past them. False,
  // the cursor left, when any was not made; `done` when the walk has come to its end.
  bool walk_step(const dannan::membership::NodeRecord& target, ledger::WalkCursor& cursor, bool& done);

  // True when every id is claimed on `target`. A peer is sent retain_batch ids a
  // message; `claimed`, when given, gathers the ids of every batch it acknowledged, and
  // `silent` is set when a message had no answer.
  bool retain_on(const dannan::membership::NodeRecord& target, contract::RetentionClass object_class, const std::vector<ObjectId>& ids,
                 const contract::RetentionDot& dot, const message::WritePrincipal& writer, std::vector<ObjectId>* claimed = nullptr,
                 const std::function<std::chrono::milliseconds()>& remaining = {}, bool* silent = nullptr);
  // `remaining`, when given, bounds every call it places, and none is placed once it is zero. Under a
  // `claim` the peer makes it before it answers what it lacks, one that does not answer is sent nothing,
  // and one where the number is closed sets `out.put_closed`. With `silent`, an owed offer: a peer that does
  // not say what it lacks is sent nothing, and `silent` is set when a message had no answer.
  bool offer_control_on(const dannan::membership::NodeRecord& target, const std::vector<ObjectId>& ids, dannan::sched::FrameType frame, ControlOffer& out,
                        const std::function<std::chrono::milliseconds()>& remaining = {}, const std::optional<contract::PutClaim>& claim = std::nullopt,
                        bool* silent = nullptr);
  std::map<ObjectId, std::vector<dannan::membership::NodeRecord>> select_present_batched(
      const std::map<ObjectId, std::vector<dannan::membership::NodeRecord>>& candidates_by_object, size_t floor, ClaimBound& bound);
  std::map<dannan::identity::NodeId, std::map<ObjectId, bool>> batched_have_objects(
      const std::map<dannan::identity::NodeId, dannan::membership::NodeRecord>& node_info,
      const std::map<dannan::identity::NodeId, std::vector<ObjectId>>& ids_by_node, ClaimBound& bound);

  dannan::Context& _context;
  dannan::status::ActivityClocks& _activity;
  const boost::asio::any_io_executor _executor;
  StoragePool& _data;
  LocalStore& _control;
  PersistentBlockCache& _cache;
  contract::ClaimStore& _claims;
  const contract::ObjectLedger* const _ledger;
  const InventoryCurrency* const _currency;
  ledger::OwedCopies* const _owed;
  ledger::ClaimDebts* const _claim_debts;
  const DeleteNotes _deletes;
  const ReadSpaceHeads _space_heads;
  const DistributedStoreOptions _options;
  const dannan::contract::TimeSource& _time;
  const dannan::identity::NodeId _self;
  const dannan::status::ScopedLogger _logger;
  const dannan::status::NodeEvents::Kind _storage_event;
  DataResourceArbiter* const _credit;
  IoReserve* const _io;
  ControlObjectFetch _control_fetch;
  ReplicaSelector _selector;
  std::atomic<double> _network_bps{0.0};
  OfferBook _offers;
  /// Repair's cursors and counters: the step's single owner's, the counters
  /// read by anyone.
  std::unique_ptr<RepairState> _repair;
  /// What completions and timers reach after the store has gone: they hold it
  /// weakly.
  std::shared_ptr<Shared> _shared;
  uint64_t _watch = 0;
  /// Set as the store goes: a write in progress returns on what it has.
  std::atomic<bool> _stopping{false};
  /// The calls to peers the store waits on, which the stop ends.
  contract::InFlightCalls _calls{"the store is stopping; the call to the peer was cancelled"};

  /// The reads waiting for memory, which a cancel or the stop ends.
  class MemoryWaits;
  std::unique_ptr<MemoryWaits> _memory_waits;
  std::atomic<uint64_t> _memory_never_fits{0};
  std::atomic<uint64_t> _memory_timed_out{0};
  /// A class whose first refusal for good has been logged, by WorkClass.
  std::array<std::atomic_bool, 4> _memory_refusal_said{};
  std::jthread _memory_watch;

  /// The workers' queue. Lock order: taken with no other lock held.
  mutable dannan::contract::Mutex _jobs_mutex;
  std::condition_variable_any _jobs_wake;
  std::deque<std::function<void()>> _jobs DANNAN_GUARDED_BY(_jobs_mutex);
  bool _jobs_stopped DANNAN_GUARDED_BY(_jobs_mutex) = false;
  size_t _ephemeral_bytes DANNAN_GUARDED_BY(_jobs_mutex) = 0;
  std::vector<std::jthread> _workers;

  /// Readers of one object share its fetch.
  mutable dannan::contract::Mutex _fetch_mutex;
  std::map<ObjectId, std::weak_ptr<SharedFetch>> _fetches DANNAN_GUARDED_BY(_fetch_mutex);

  /// This process made a write under a class, so bytes a host caches may be of one.
  std::atomic_bool _wrote_classed{false};

  /// Prompt second copy: objects that reached only their floor, pushed to the
  /// next owner by one worker as speculative DATA work.
  mutable dannan::contract::Mutex _prompt_mutex;
  std::condition_variable_any _prompt_wake;
  std::deque<ObjectId> _prompt_queue DANNAN_GUARDED_BY(_prompt_mutex);
  std::set<ObjectId> _prompt_queued DANNAN_GUARDED_BY(_prompt_mutex);
  std::atomic<uint64_t> _prompt_copies{0};
  std::atomic<uint64_t> _prompt_failures{0};
  std::atomic<uint64_t> _prompt_skipped_no_room{0};
  std::atomic<uint64_t> _prompt_dropped{0};
  std::jthread _prompt_thread;

  /// Opportunistic local copies of fetched objects, written by one worker so
  /// a read never waits on them.
  struct LocalCopy {
    ObjectId id;
    Bytes data;
    bool promote = false;
    /// The node that served it, whose claims a promoted copy takes.
    std::optional<dannan::identity::NodeId> source;
    /// What its source said of its classes; nothing for one from the cache.
    ledger::PutClasses classes;
    /// The speculative memory its bytes hold until written or dropped.
    dannan::sched::RetainedMemoryLedger::Lease memory;
  };
  dannan::contract::Mutex _local_copy_mutex;
  std::condition_variable_any _local_copy_wake;
  std::condition_variable_any _local_copy_settled;
  std::deque<LocalCopy> _local_copies DANNAN_GUARDED_BY(_local_copy_mutex);
  size_t _local_copy_bytes DANNAN_GUARDED_BY(_local_copy_mutex) = 0;
  /// A dequeued copy not yet written: with the queue empty and this false,
  /// every queued copy is settled.
  bool _local_copy_writing DANNAN_GUARDED_BY(_local_copy_mutex) = false;
  std::jthread _local_writer;

  /// The owed copies' drain: one thread that reads what is owed, woken by a node's return, a debt owed
  /// again or owed_retry, and a lane for each peer it is owed to.
  dannan::contract::Mutex _owed_mutex;
  std::condition_variable_any _owed_wake;
  bool _owed_due DANNAN_GUARDED_BY(_owed_mutex) = false;
  /// A copy pushed to a peer and answered, or given up on, its claims there not settled yet.
  struct PlacedCopy {
    enum class Answer : uint8_t { landed, refused, none };
    dannan::identity::NodeId peer;
    contract::RetentionClass object_class = contract::RetentionClass::data;
    ObjectId id;
    /// What owe_placed() gave: zero for an object not claimed when it was sent.
    uint64_t ticket = 0;
    Answer answer = Answer::none;
    /// The claims made there with the copy, or over there.
    std::vector<contract::RetentionDot> made;
  };
  /// At most placed_claims of them.
  std::vector<PlacedCopy> _placed DANNAN_GUARDED_BY(_owed_mutex);
  /// The peers a copy sent with no ticket landed on past that bound.
  std::set<dannan::identity::NodeId> _placed_missed DANNAN_GUARDED_BY(_owed_mutex);
  /// The last lost object a pass asked for; the owed thread's alone.
  std::optional<ObjectId> _lost_cursor;
  /// The members a pass has seen in the roster since the start; the owed thread's alone.
  std::set<dannan::identity::NodeId> _members_seen;
  std::atomic<uint64_t> _owed_copies{0};
  std::atomic<uint64_t> _owed_paid{0};
  /// The lanes, stopped after the owed thread that starts them.
  std::unique_ptr<OwedLanes> _owed_lanes;
  std::jthread _owed_thread;
};

}  // namespace dagda::store
