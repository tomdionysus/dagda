//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <boost/asio/any_io_executor.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "dagda/export.h"
#include "dagda/heads/record.h"
#include "dagda/heads/watch_gate.h"
#include "dannan/context.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_source.h"
#include "dannan/contract/time_wait.h"
#include "dannan/membership/node_record.h"
#include "dannan/net/session.h"
#include "dannan/status/log.h"

namespace dagda::heads {

class Space;

/// How fresh a caught-up answer must be (TODO/2026-12-01-caught-up.md).
enum class Freshness : uint8_t {
  /// From what the peers last reported; only a peer marked stale is asked again.
  table,
  /// Every holder asked at the call: any head a majority of the holders accepted before the call
  /// is covered here, or the answer is false by the deadline.
  fresh,
};

/// A head a peer holds that this node does not cover.
struct DAGDA_EXPORT BehindPeer {
  NodeId peer{};      ///< The peer.
  HeadIdentity head;  ///< Its head this node lacks or whose clock its own does not cover.
  /// Ordered by peer, then head.
  auto operator<=>(const BehindPeer&) const = default;
};

/// Whether this node's committed head covers its peers' heads for one space.
struct DAGDA_EXPORT CaughtUpReport {
  bool caught_up = false;          ///< What a host acts on.
  size_t peers_compared = 0;       ///< Peers whose heads were compared; zero when none reported any.
  std::vector<BehindPeer> behind;  ///< Every head a holder has that this node does not cover.
  std::vector<NodeId> unheard;     ///< Members that did not answer (for a fresh answer, not since the call), the departed included.
  HeadIdentity at;                 ///< This node's committed head, the one compared.
  std::string why;                 ///< Why no answer could be had (the node stopping); empty otherwise.
  /// Equal when every field is.
  bool operator==(const CaughtUpReport&) const = default;
};

/// One space's caught-up signal: a table of the heads each peer holding the space last reported,
/// against this node's committed head.
///
/// Nothing runs and nothing is kept while nobody watches or asks. While somebody does, the table is
/// refreshed only by events that already arrive: a peer's notice or generation advert marks that
/// peer stale, a peer that joins is asked, one that leaves goes unheard (dropped only once it is out
/// of the agreed roster), and this node's committed head moving is compared locally. A stale peer is asked for its heads with one asynchronous call, at
/// most one in flight per peer and at most once per `min_interval`; notices during a call cause one
/// more. No thread blocks and nothing polls. A failed ask is retried on a doubling backoff while the
/// peer stays active.
///
/// The members are those of Dannan's agreed roster (Context::Nodes::members(), which absence never
/// shrinks and only a retirement does). One not active in the roster cannot be asked: it is unheard.
/// A member is covered when each head it reported is this node's committed head, an ancestor of it,
/// or held here with a clock the committed head's clock covers.
///
/// A majority space (SpaceSpec::majority) is caught up when this node and the members it covers are
/// more than half of the members, the set a majority write counts, so that the two majorities meet.
/// A member that stopped in an orderly way, or that answered that the space is not open there, is
/// counted and not covered. A peer active and not a member counts for nothing.
///
/// Any other space counts the holders: the members less this node, those that answered that the
/// space is not open there, and the departed (stopped in an orderly way, drained or stood down). It
/// is caught up when this node heard every active holder, heard more than half of the holders, this
/// node counted, and covers every holder it heard: a node cut off from most of the cluster is never
/// caught up, and a member down past dead_after does not hold the rest back.
///
/// Either way every member not heard is named, the departed included, so a caller that needs all
/// checks that none is; one that answered that the space is not open there was heard. A head only an
/// unheard member has is as lost as that member, unless a majority was asked for the write
/// (RegisterOptions::majority).
///
/// A true answer or notice moves the space's current view to the head it names (`at`) before it
/// is posted, so a read at none right after sees what it covered (the maintainer, 2026-12-02).
///
/// Thread-safe. Every answer and notice is posted to the caller's executor, never called inline.
/// Lock order: the hold its strand's calls run under, then its space watch's gate; and this tracker's
/// mutex, then the replica's.
class DAGDA_EXPORT CaughtUpTracker {
 public:
  /// What the tracker runs on; the exchange fills it.
  struct Services {
    dannan::Context& context;  ///< The node's Dannan context: its roster, identity and executor.
    Space& space;              ///< The space, whose committed head is compared; it outlives the tracker.
    /// The time a refresh's floor, a retry and a query's deadline run on.
    const dannan::contract::TimeSource& time;
    /// Asks `peer` for its heads, posting the outcome to `executor`.
    std::function<std::shared_ptr<dannan::net::CallHandle>(const dannan::membership::NodeRecord& peer, std::chrono::milliseconds deadline,
                                                           boost::asio::any_io_executor executor, std::function<void(dannan::net::CallOutcome)> done)>
        ask;
    /// The heads in an answer; throws for an answer that is not one.
    std::function<std::vector<Acceptance>(const dannan::net::Message& reply)> heads_of;
    /// Whether an answer says the space is not open on the peer.
    std::function<bool(const dannan::net::Message& reply)> not_open;
    /// Whether an answer says the peer handles no such message: it runs without Dagda's head spaces.
    std::function<bool(const dannan::net::Message& reply)> unhandled{};
    /// The advert a peer's generation for this space is under.
    std::string generation_advert;
    /// Told, posted to the tracker's executor with nothing held, of a head a holder has that this node
    /// does not cover: once per head while this node's committed head stays where it is. What this
    /// node learns of a peer's head is fetched, not only reported (the heal's fault 1, 2026-12-14).
    std::function<void(const Acceptance& head)> behind;
    /// Called inside each of the space watch's notices, on the tracker's strand, before the tracker
    /// takes its lock. The exchange leaves it empty; a test latches it.
    std::function<void()> noticed;
    std::chrono::milliseconds call_deadline{2500};  ///< How long one ask of a peer is given.
    std::chrono::milliseconds min_interval{100};    ///< The least time between two asks of one peer on its notices.
    std::chrono::milliseconds retry_first{1000};    ///< The first wait before a failed ask is made again.
    std::chrono::milliseconds retry_most{30000};    ///< The longest; the wait doubles up to it.
  };
  /// An answer or a notice.
  using Answer = std::function<void(CaughtUpReport)>;

  /// A tracker at rest: nothing is asked until a query or a watch.
  explicit CaughtUpTracker(Services services);
  /// Stops it.
  ~CaughtUpTracker();
  /// Not copyable.
  CaughtUpTracker(const CaughtUpTracker&) = delete;
  /// Not copyable.
  CaughtUpTracker& operator=(const CaughtUpTracker&) = delete;

  /// Posts the answer to `executor` by `deadline`. Table: once every stale holder has answered or
  /// the deadline passed, with no network at all when none is stale. Fresh: once the rule holds over
  /// answers every holder gave after the call, or at the deadline with what stands then.
  void query(Freshness freshness, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Answer done) DANNAN_EXCLUDES(_mutex);
  /// Posts the report to `executor` each time `caught_up` changes, either way, from the first answer
  /// once every holder has been asked. Returns the token unwatch() takes.
  uint64_t watch(boost::asio::any_io_executor executor, Answer notice) DANNAN_EXCLUDES(_mutex);
  /// Once it returns, nothing more is delivered for the token: a notice already posted and not yet
  /// run is dropped. Never call unwatch while holding a lock the watch's notice takes. Waits as
  /// locks: for the token's notice running on another thread, never for one it is called from. An
  /// unknown token is nothing to withdraw.
  void unwatch(uint64_t token) DANNAN_EXCLUDES(_mutex);

  /// A peer's head set moved: its notice, or its generation advert changing.
  void peer_moved(const NodeId& peer) DANNAN_EXCLUDES(_mutex);
  /// The active roster changed.
  void roster(const dannan::RosterChange& change) DANNAN_EXCLUDES(_mutex);
  /// The agreed members changed, or which of them have departed, whether or not the active roster
  /// did: a member already away that is retired moves nothing roster() is told of.
  void members_moved() DANNAN_EXCLUDES(_mutex);
  /// Ends it: calls and waits cancelled, a pending query answered as it stands, every watch
  /// withdrawn as unwatch() withdraws it. Waits as unwatch() does. Idempotent.
  void stop() DANNAN_EXCLUDES(_mutex);

  /// The clock every holder is known to have, waiting on nothing: for each author the least
  /// that this node's committed head and every holder's reported heads cover (a holder covers
  /// what any of its heads does). None when it is not known: nobody watches or asks, so no table
  /// is kept; a member that may hold the space is unheard; or a reported head is not held here. A
  /// member may hold it unless it answered that it has not the space, runs no Dagda, or advertises
  /// that it holds no head space. So one away (drained or stood down included) holds it until it is
  /// retired, one that has the space in its state until it opens it, and one on a Dagda older than
  /// the keep-both form, whose answers do not tell the two apart, until it is upgraded. A member that has just fallen silent counts as it last answered until
  /// the roster watch tells of it (the node's next health pass), which is no more than it covers. A keep-both register space sweeps a tombstone only under it.
  /// Lock order: a space's mutation lock, then this.
  std::optional<HeadClock> held_by_all() DANNAN_EXCLUDES(_mutex);
  /// Who holds a keep-both sweep back: the members held_by_all() waits for, in id order, and since
  /// when the earliest of them has held it.
  struct Holding {
    std::vector<NodeId> members;                       ///< The members waited for; empty when none holds it.
    std::optional<dannan::contract::TimePoint> since;  ///< On the tracker's time; none when no member holds it.
    std::chrono::milliseconds held_for{0};             ///< How long since `since`, on the same time; zero when none.
  };
  /// Who holds the sweep now, waiting on nothing. Empty while no table is kept (nobody watches or
  /// asks): then held_by_all() is unknown for that reason, not for any member. For Status.
  Holding holding() DANNAN_EXCLUDES(_mutex);
  /// Asks made since construction, for tests and Status.
  uint64_t asks() const DANNAN_EXCLUDES(_mutex);

 private:
  struct Peer {
    dannan::membership::NodeRecord record;
    std::optional<uint64_t> advertised;            // its generation advert as last seen
    std::optional<std::vector<Acceptance>> heads;  // none: never answered, or its last ask failed
    // Since when it has held the sweep (sweep_of() unheard); none while it does not.
    std::optional<dannan::contract::TimePoint> unheard_since;
    bool holds = true;        // false once it answered that it has not the space
    bool unhandled = false;   // its last answer: it handles no head-space message
    bool active = true;       // in Dannan's active roster: only an active peer is asked
    bool asked_once = false;  // an ask has ended, answered or not
    bool stale = true;
    bool asking = false;
    bool again = false;
    uint64_t asked_round = 0;  // the round the ask in flight began in
    dannan::contract::TimePoint last_asked{};
    std::shared_ptr<dannan::net::CallHandle> call;
    std::shared_ptr<dannan::contract::TimeWait> wait;  // the floor or a retry
    std::chrono::milliseconds backoff{0};
  };
  // What a member is to a keep-both sweep.
  enum class Sweep : uint8_t { holds_nothing, heard, unheard };
  static Sweep sweep_of(const Peer& peer);
  struct Pending {
    Freshness freshness = Freshness::table;
    boost::asio::any_io_executor executor;
    Answer done;
    std::shared_ptr<dannan::contract::TimeWait> deadline;
    // Each peer still owed an ask that ends, with the round that ask must have begun in or after.
    std::map<NodeId, uint64_t> awaiting;
    // Fresh: the holders at the call, and each one's heads as first answered after it.
    std::set<NodeId> holders;
    std::map<NodeId, std::vector<Acceptance>> fresh;
  };
  struct Watcher {
    boost::asio::any_io_executor executor;
    Answer notice;
    std::shared_ptr<WatchGate> gate;
  };
  // Withdraws the space watches retired under _mutex once it is released: declared before an
  // entry point's lock, so it runs after the lock's end: a gate is never closed under _mutex.
  struct Withdrawal {
    CaughtUpTracker& tracker;
    ~Withdrawal() { tracker.withdraw_retired(); }
  };

  void activate_locked() DANNAN_REQUIRES(_mutex);
  // Retires the space watch, to be withdrawn by the entry point's Withdrawal.
  void deactivate_if_idle_locked() DANNAN_REQUIRES(_mutex);
  void withdraw_retired() DANNAN_EXCLUDES(_mutex);
  void forget_locked(Peer& peer) DANNAN_REQUIRES(_mutex);
  // An ask begun before a fresh call is replaced for it, at most once per min_interval.
  void owe_locked(Peer& peer) DANNAN_REQUIRES(_mutex);
  void replace_locked(Peer& peer) DANNAN_REQUIRES(_mutex);
  // Starts or clears its `unheard_since`: after every change to its record, heads or answer.
  void weigh_locked(Peer& peer) DANNAN_REQUIRES(_mutex);
  // Clears its heads.
  void unheard_locked(Peer& peer) DANNAN_REQUIRES(_mutex);
  Peer& add_peer_locked(const dannan::membership::NodeRecord& record) DANNAN_REQUIRES(_mutex);
  // Adds each agreed member not yet here, unheard, and drops each peer neither active nor a member.
  void members_locked() DANNAN_REQUIRES(_mutex);
  std::set<NodeId> departed_locked() const DANNAN_REQUIRES(_mutex);
  // Starts the ask `peer` is owed, now or at its floor; `force` passes the floor.
  void schedule_locked(Peer& peer, bool force) DANNAN_REQUIRES(_mutex);
  void ask_locked(Peer& peer) DANNAN_REQUIRES(_mutex);
  void ended_locked(Peer& peer, uint64_t round, bool answered) DANNAN_REQUIRES(_mutex);
  void answered(const NodeId& id, uint64_t round, dannan::net::CallOutcome outcome) DANNAN_EXCLUDES(_mutex);
  void floor_reached(const NodeId& id) DANNAN_EXCLUDES(_mutex);
  void local_moved() DANNAN_EXCLUDES(_mutex);
  void deadline_reached(uint64_t id) DANNAN_EXCLUDES(_mutex);
  // Answers each pending query that can be answered, `due` at its deadline, and tells the
  // watchers of a change.
  void settle_locked(std::optional<uint64_t> due = std::nullopt) DANNAN_REQUIRES(_mutex);
  bool settled_locked() const DANNAN_REQUIRES(_mutex);
  // Posts `report` to `executor` through this tracker's strand, so answers and notices keep
  // their order; a true first moves the space's view to the head it names, off this lock. A
  // watcher's notice runs through its gate; a query's answer has none.
  void post_locked(const boost::asio::any_io_executor& executor, Answer answer, CaughtUpReport report, std::shared_ptr<WatchGate> gate = nullptr)
      DANNAN_REQUIRES(_mutex);
  // Points the comparison at the committed head as it stands, dropping what was compared before.
  void against_locked() DANNAN_REQUIRES(_mutex);
  bool covered_locked(const Acceptance& head) DANNAN_REQUIRES(_mutex);
  void compare_locked(const NodeId& peer, const std::vector<Acceptance>& heads, CaughtUpReport& report, size_t& covered) DANNAN_REQUIRES(_mutex);
  // The answer by the space's rule: from the table, or for `fresh` from what was answered after its call.
  CaughtUpReport report_locked(const Pending* fresh) DANNAN_REQUIRES(_mutex);
  CaughtUpReport majority_report_locked(const Pending* fresh) DANNAN_REQUIRES(_mutex);
  CaughtUpReport holders_report_locked(const Pending* fresh) DANNAN_REQUIRES(_mutex);
  // The heads `peer` is judged by, none while it is unheard for this answer.
  const std::vector<Acceptance>* heads_locked(const NodeId& id, const Peer& peer, const Pending* fresh) const DANNAN_REQUIRES(_mutex);

  Services _services;
  const dannan::status::ScopedLogger _logger;
  const bool _majority;
  const boost::asio::any_io_executor _executor;

  mutable dannan::contract::Mutex _mutex;
  bool _stopped DANNAN_GUARDED_BY(_mutex) = false;
  bool _active DANNAN_GUARDED_BY(_mutex) = false;
  uint64_t _round DANNAN_GUARDED_BY(_mutex) = 0;
  uint64_t _asks DANNAN_GUARDED_BY(_mutex) = 0;
  std::map<NodeId, Peer> _peers DANNAN_GUARDED_BY(_mutex);
  std::map<uint64_t, Pending> _pending DANNAN_GUARDED_BY(_mutex);
  uint64_t _next_pending DANNAN_GUARDED_BY(_mutex) = 1;
  std::map<uint64_t, Watcher> _watchers DANNAN_GUARDED_BY(_mutex);
  uint64_t _next_watch DANNAN_GUARDED_BY(_mutex) = 1;
  std::optional<bool> _told DANNAN_GUARDED_BY(_mutex);
  std::optional<uint64_t> _space_watch DANNAN_GUARDED_BY(_mutex);
  // Space watches retired and not yet withdrawn: none once an entry point returns.
  std::vector<uint64_t> _retired DANNAN_GUARDED_BY(_mutex);
  // Coverage of a peer's head by the committed head named here, kept until it moves.
  Hash256 _covered_against DANNAN_GUARDED_BY(_mutex){};
  uint64_t _covered_generation DANNAN_GUARDED_BY(_mutex) = 0;
  std::map<Hash256, bool> _covered DANNAN_GUARDED_BY(_mutex);
  // The callbacks' hold on this object: a call or wait ending as it stops finds nothing.
  struct Hold {
    dannan::contract::Mutex mutex;
    CaughtUpTracker* tracker DANNAN_GUARDED_BY(mutex) = nullptr;
  };
  std::shared_ptr<Hold> _hold;
};

}  // namespace dagda::heads
