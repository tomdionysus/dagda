//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <vector>

#include "dagda/contract/claim_store.h"
#include "dagda/contract/object_ledger.h"
#include "dagda/domain/domain.h"
#include "dagda/export.h"
#include "dagda/ledger/trie_union.h"
#include "dagda/store/data_work.h"
#include "dagda/store/local_store.h"
#include "dagda/store/messages.h"
#include "dagda/store/offer_book.h"
#include "dagda/store/persistent_cache.h"
#include "dagda/store/remove.h"
#include "dagda/store/repeated_claim.h"
#include "dagda/store/storage_pool.h"
#include "dagda/store/unkept.h"
#include "dannan/context.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/net/scheduler.h"

namespace dagda::store {

// Macha's figures for the serving side, with its defaults, and Dagda's.
struct DAGDA_EXPORT StorageServerOptions {
  // The largest DATA object a peer may put (Macha's extent_size); larger is
  // refused 413.
  size_t extent_size = 16 * 1024 * 1024;
  // Whether this node hosts DATA extents, and so is a placement candidate.
  // Macha's `hosts_extents: auto`: when DATA backends are configured.
  bool hosts_extents = true;
  // How often the pool is refreshed and its figures advertised.
  std::chrono::milliseconds refresh_interval{10000};
  // How long a served request waits for a control slot before it is refused
  // 503 storage_busy. A DATA request waits under data_wait instead.
  std::chrono::milliseconds admission_wait{30000};
  // How long a served read or write of DATA (get_object, get_objects, put_object,
  // remove_objects) waits for credit and a device slot before it is refused 503
  // storage_busy, to be asked again later. A plain one carries no deadline of its
  // own (one that makes or ends a claim does, above), so this is the server's: 120 s, Macha's no-progress
  // window, which is 180 s inside the asker's bound on a call that moves no byte
  // (DistributedStoreOptions::call_no_progress, 300 s), so the refusal reaches the asker
  // before it gives the call up. Without it the wait had only the no-progress window,
  // which each release anywhere restarts; with it, the wait ends in a refusal by this
  // deadline. The arbiter serves a class's waiters in the order they came, so a request
  // waits behind those of its class that came first and is not passed over by later,
  // smaller work. Present since 0.1.x as an unbounded wait; bounded from 0.8.6.
  std::chrono::milliseconds data_wait{120000};
  // The domain served: its name is the prefix a write or a claim is checked
  // under when the request names none (the maintainer, 2026-11-04 evening).
  domain::Domain domain = domain::domain_v1_descriptor();
  // Told, from any thread, as a served read of DATA arrives, is admitted and has
  // read its objects, for finding where a transfer's time goes at the holder (the
  // harness's trace). Thread-safe.
  std::function<void(std::string_view event)> serve_timing;
};

// What a served request is admitted by: the node's DATA credit arbiter and
// its device I/O reserve. Either may be absent (a node or test that admits
// everything); both outlive the server.
struct DAGDA_EXPORT StorageServerAdmission {
  DataResourceArbiter* credit = nullptr;
  IoReserve* io = nullptr;
};

// The serving side of this node's stores (requirement S30; Macha's
// cluster/storage_server.cpp): answers peers' DATA and CONTROL object
// requests (presence, validated presence, reads, writes, deletes, durability
// tickets and claims) and their questions to this node's held trie, as
// Dagda's routes on Dannan (messages.h), with protocol 23's payloads, and
// keeps the store's adverts current: the pool's limit as its capacity, what
// it holds, and whether it hosts extents.
//
// Scope (step 6): a put, a CONTROL put and a claim are checked through
// Identity::verify before anything is stored, under the principal and
// prefix the request carries (messages.h, WritePrincipal) or, for one that
// carries none, the sending node under the domain's name; a refusal is 403
// scope_refused with the source's reason and generation, and stores
// nothing. An instant delete (remove_objects, step 7b) is checked the same
// way under the writer it carries; a refusal is the reply's own evidence
// (remove_objects_reply, refused, with the source's reason and generation),
// and changes nothing.
//
// Admission (step 3b): a request that reads or writes the DATA device holds
// DATA credit for its class and a DATA slot of the device reserve across the
// device operation, as Macha's handlers held their lease; one on the CONTROL
// store or the claims (put_control_object, get_control_object,
// have_control_objects, retain_objects, unkept_objects) holds a control slot and never DATA
// credit (law 1). A trie question reads the state device only and takes
// neither. A read or write of DATA (get_object, get_objects,
// put_object, remove_objects) waits up to data_wait and is then refused 503
// storage_busy, try later (503 stopping when the node stops first); a probe that must not wait (have_object, have_objects,
// have_valid_objects, delete_object) and repair's offer (offer_objects)
// try once and fail 503 storage_busy.
//
// A put of DATA is refused 507 storage_full when no online disk has the room, and 503
// storage_unavailable when no disk is online at all.
//
// A claim made again (repeat_claims, repeat_object) is made only while it may still be needed
// (repeated_claim.h), and answered for each object. One whose sender has given up is refused 408
// too_late; what was made before that stands. So is every message that makes a claim (retain_objects, a put, an offer
// or a barrier under a put's claim) or ends one (remove_objects): each says how long its sender still waits, counted
// from when its handler began, and that end is looked at under the objects' claim guard, just before the claim is made or
// ended. It keeps such work rare; nothing's safety rests on it, for the wait before the handler began is not counted.
//
// The trie questions (requirement L7): a root question pins the node's
// current held union under its hash, at most four, each dropped two minutes
// after it was last asked about; later questions name it. 503
// holdings_seeding while a disk is being seeded, 410 snapshot_gone for a
// snapshot no longer pinned, 413 prefix_too_large for a records question
// past a leaf.
//
// Whether this node keeps nothing of some CONTROL objects (unkept_objects, unkept.h)
// is answered with the members this node counts; 503 inventory_behind when it cannot
// tell.
//
// The types must be registered (message::register_types) before the node
// starts; the server binds its handlers on construction and unbinds them,
// then stops its refresher, on destruction. Thread-safe; handlers run on
// Dannan's server workers and wait on the devices.
class DAGDA_EXPORT StorageServer {
 public:
  struct Stores {
    StoragePool& data;
    LocalStore& control;
    contract::ClaimStore& claims;
    // A delete removes the object here too, when given.
    PersistentBlockCache* cache = nullptr;
    // The ledger whose published inventory an instant delete checks: an
    // object it refers to is kept. None: no inventory.
    const contract::ObjectLedger* ledger = nullptr;
    // As DistributedStore::Stores: object bytes this node served. None: the node's.
    dannan::status::ActivityClocks* activity = nullptr;
    // What this node's repair is about to receive (the store's): an offer is
    // answered from it, and a put that lands ends its promise. None: an offer
    // of an object not held is always wanted.
    OfferBook* offers = nullptr;
    // As DistributedStore::Stores: whether the inventory is still the owner's
    // state. None: it is taken as current.
    const InventoryCurrency* currency = nullptr;
    // What this node answers unkept_objects from. None: it answers none of them
    // (503 unkept_unknown), and the asker's objects wait their whole grace.
    std::optional<UnkeptReplica> unkept{};
    // How far a space's heads here have come, for a claim made again (repeat_claims,
    // repeat_object). None, or no ledger: every such claim is made.
    ReadSpaceHeads space_heads{};
    // Where a delete served here is recorded, and what a claim made again is asked of first. None: no
    // record is kept.
    DeleteNotes deletes{};
  };

  StorageServer(dannan::Context& context, Stores stores, StorageServerOptions options = {}, StorageServerAdmission admission = {});
  ~StorageServer();
  StorageServer(const StorageServer&) = delete;
  StorageServer& operator=(const StorageServer&) = delete;

  // Refreshes the pool and advertises its figures. Waits on the devices.
  void refresh();
  // Advertises the pool's figures as they are. Waits on nothing.
  void advertise();

  // One request, as the route bound for its type answers it: for a wrapper
  // that bound its own handler in front of the server's (a test's fault).
  dannan::net::Handled handle(const dannan::membership::NodeRecord& peer, dannan::sched::FrameType frame, const dannan::net::Message& request);

  // The messages the server answers, for a wrapper that binds in front.
  static const std::vector<dannan::net::MessageType>& served();

  // Whether this node is a placement candidate from now on: Macha's `auto`, which
  // follows the dial-back. Copies it holds stay, and repair drains them. Thread-safe.
  void set_hosts_extents(bool hosts);

  /// What this node says of its copies of `ids`, one of `object_class` each: what check_objects answers, and what
  /// the check asks of its own node. A read that changes nothing, admitted as `frame`; once an admission is
  /// refused, the rest cannot be said. Waits on the devices. Thread-safe.
  std::vector<message::Validity> look_at(contract::RetentionClass object_class, std::span<const ObjectId> ids, dannan::sched::FrameType frame);

 private:
  // put_object and put_object_deferred: sealed in `writable`, the request's own
  // payload, when the request is the handler's to spend; empty, from a copy.
  dannan::net::Handled handle_put(const dannan::membership::NodeRecord& peer, dannan::sched::FrameType frame, const dannan::net::Message& request,
                                  std::span<uint8_t> writable);
  // repeat_claims and repeat_object: judges each claim by this node's heads and last listing, and makes
  // those that may still be needed, the bytes with them, under the objects' claim stripes.
  dannan::net::Handled handle_repeat(const dannan::membership::NodeRecord& peer, dannan::sched::FrameType frame, const dannan::net::Message& request);
  // DATA admission, tried once or waited for up to data_wait.
  std::optional<DataAdmission> admit_data(dannan::sched::FrameType frame, uint64_t bytes, bool wait);
  // A waited admission refused: storage_busy, try later, once data_wait has passed
  // since `asked`; stopping before it.
  dannan::net::Handled refused_after_wait(dannan::contract::TimePoint asked) const;
  std::optional<IoReserve::Slot> admit_control();
  // The refusal of a writer this node will not store for; nothing when it
  // may write.
  std::optional<dannan::net::Handled> scope_refusal(const dannan::membership::NodeRecord& peer, const std::optional<message::WritePrincipal>& writer) const;
  dannan::net::Handled answer_trie(const dannan::net::Message& request);
  void refresh_loop(std::stop_token stop);

  dannan::Context& _context;
  StoragePool& _data;
  LocalStore& _control;
  contract::ClaimStore& _claims;
  PersistentBlockCache* const _cache;
  const contract::ObjectLedger* const _ledger;
  const InventoryCurrency* const _currency;
  const std::optional<UnkeptReplica> _unkept;
  const ReadSpaceHeads _space_heads;
  const DeleteNotes _deletes;
  OfferBook* const _offers;
  const StorageServerOptions _options;
  const StorageServerAdmission _admission;
  const dannan::status::ScopedLogger _logger;
  const dannan::status::NodeEvents::Kind _storage_event;
  dannan::status::ActivityClocks& _activity;
  std::atomic<size_t> _online_backends{0};
  std::atomic_bool _hosts_extents;

  // The held unions pinned for peers' diffs, newest last, aged on the node's
  // time source (Macha reads the real clock here). At most pinned_max of each trie, so questions
  // about one class never push out the snapshot a diff of the other is reading.
  struct Pinned {
    ledger::TrieName name = ledger::TrieName::held_data;
    dannan::identity::Hash256 hash{};
    std::shared_ptr<const ledger::TrieUnion> trie;
    dannan::contract::TimePoint used{};
  };
  static constexpr size_t pinned_max = 4;
  static constexpr std::chrono::minutes pinned_for{2};
  dannan::contract::Mutex _pins_mutex;
  std::vector<Pinned> _pins DANNAN_GUARDED_BY(_pins_mutex);

  // Guards nothing; the refresher waits on it.
  std::mutex _refresh_mutex;
  std::condition_variable_any _refresh_wake;
  std::jthread _refresher;
};

}  // namespace dagda::store
