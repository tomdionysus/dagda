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
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "dagda/contract/in_flight.h"
#include "dagda/export.h"
#include "dagda/heads/caught_up.h"
#include "dagda/heads/convergence_demand.h"
#include "dagda/heads/messages.h"
#include "dagda/heads/space.h"
#include "dannan/context.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_source.h"
#include "dannan/contract/time_wait.h"
#include "dannan/membership/node_record.h"
#include "dannan/net/session.h"
#include "dannan/sched/retry.h"
#include "dannan/sched/work.h"
#include "dannan/status/log.h"

namespace dagda::heads {

/// What a node's head spaces exchange under: Macha's config at 9a08846 by default, the
/// names beside each its keys, so a facade fills them (second cutover 8c.2, 8c.3).
struct DAGDA_EXPORT ExchangeOptions {
  /// The message types the exchange's calls go out under, each by its name.
  message::Types types;
  /// A pristine node with bootstrap peers configured: it never holds genesis as authority
  /// and never forms a space alone. A founder: none configured. Macha's `bootstrap`.
  bool joiner = false;
  /// dht.metadata_write_copies: what a merge, a founding and a policy commit seek, never
  /// a mutation (R7). Advertised, and a peer's change of it is a membership event (H28).
  size_t write_copies = 2;
  /// A peer that made no progress on a commit call for this long is not asked again for
  /// `dead_after`: by then the roster has dropped it or it is answering. A majority commit's
  /// offer still asks it, within `majority_offer_call`, since a majority may need it.
  std::chrono::milliseconds write_stall{2500};
  std::chrono::milliseconds dead_after{30000};  ///< How long a stalled peer is not asked again.
  /// What bounds any other call to a peer: a metadata call in Macha's port (its
  /// call_deadline.hpp, the maintainer 2026-11-11). One it waits on synchronously ends sooner when
  /// it moves no byte for call_no_progress (control_no_progress_deadline); a commit
  /// call is watched by write_stall instead, and an asynchronous one by nothing else.
  std::chrono::milliseconds call_deadline{std::chrono::minutes(5)};
  std::chrono::milliseconds call_no_progress{30000};  ///< A synchronous call that moves no byte this long ends.
  /// A founder's survey of the peers' heads before it founds a space: each peer is given this
  /// long, all at once, so a peer cut off by a split delays the first commit into a new space by
  /// this, not by the call deadline. A joiner's is bounded by survey_call.
  std::chrono::milliseconds founding_survey_call{2500};
  /// Any other survey of the peers' heads (read_group: a converged read, maintenance under the
  /// space's mutation lock, a lease acquire's reads): every peer is asked at once and each is
  /// given this long, so a peer cut off by a split holds a survey this long at most. A peer
  /// that misses it is surveyed again on the next pass (the maintainer, 2026-12-02). A history
  /// push asks each entry within it, and each entry it sends ends when it moves no byte for it;
  /// a peer that answers neither is set aside for dead_after. Within one round of repair turns a
  /// peer that did not answer is not waited for again, whichever space asked (PeersPassedOver).
  std::chrono::milliseconds survey_call{2500};
  /// A majority commit's offer to one peer (confirm): every peer is offered it at once and each
  /// offer is given this long, so a peer that takes it and never answers holds the commit this
  /// long at most.
  std::chrono::milliseconds majority_offer_call{2500};
  /// A tree node this node lacks (a peer's push applied in its handler, maintenance's import under
  /// the space's mutation lock, a caller's commit or read): every peer is asked at once and the
  /// fetch waits this long at most. A history entry maintenance imports from a head's holders and
  /// its certificate's witnesses is asked of them at once within survey_call, each call of the walk
  /// after it within survey_call too (the maintainer, 2026-12-02).
  std::chrono::milliseconds tree_node_call{2500};
  /// The caught-up signal (CaughtUpTracker): one ask of a peer's heads is given this long, and a
  /// peer is asked at most once per caught_up_min_interval on its notices.
  std::chrono::milliseconds caught_up_call{2500};
  std::chrono::milliseconds caught_up_min_interval{100};  ///< The least time between two asks of one peer.
  /// dht.metadata_cache: a decoded view is reused this long with no notice (H31).
  std::chrono::milliseconds view_ttl{250};
  /// maintenance.convergence_settle and .convergence_max_delay: after a failed run, when
  /// a burst of events has settled, or at the latest, the run is retried. A run that failed
  /// within the settle of the burst's last event is retried once the burst settles, even if
  /// nothing arrives after it (a heal); a run that failed after the settle waits the backoff.
  std::chrono::milliseconds convergence_settle{1000};
  std::chrono::milliseconds convergence_max_delay{10000};  ///< The latest a failed run is retried.
  /// The wait after a failed run, doubling to the most: maintenance_background_interval
  /// and no_progress_backoff.
  std::chrono::milliseconds retry_backoff{30000};
  std::chrono::milliseconds retry_backoff_most{300000};  ///< The most the backoff doubles to.
  /// A space whose advert Dannan refuses (its cap on a node's adverts) warns once, then at most
  /// once in this long, however often the refusal recurs; every refusal is counted (ExchangeStatus).
  std::chrono::milliseconds advert_warn_interval{60000};
  /// History truncation's thresholds. No key on either side.
  size_t truncate_records = 256;
  uint64_t truncate_bytes = 64ULL * 1024 * 1024;  ///< History truncation's byte threshold.
  /// Flagged heads one pass of head repair takes.
  size_t repair_heads_per_pass = 64;
  /// What the decoded view's lifetime is measured by; none: the replica's clock.
  const dannan::contract::TimeSource* view_time = nullptr;
  /// A commit's claims; none: the store's, as a commit brings them in.
  ClaimBarrier* claims = nullptr;
  /// Told each stage a metadata-repair run enters, on the thread running it, and allowed
  /// to throw: Macha's maintenance_stage_hook, "metadata-repair-begin" among them.
  std::function<void(std::string_view)> stage;
};

/// `replicas`, local first, then by measured latency, then the rest in their given order:
/// the order a publish asks them in (H4).
DAGDA_EXPORT std::vector<dannan::membership::NodeRecord> order_commit_replicas(
    std::vector<dannan::membership::NodeRecord> replicas, const NodeId& local,
    const std::function<std::optional<std::chrono::milliseconds>(const NodeId&)>& latency);

/// Whether a space's head may be written here now. Every known node is capable, and any
/// node may accept a mutation alone.
enum class Availability : uint8_t { unavailable, read_only, writable };
/// The availability's name, as Status shows it.
DAGDA_EXPORT const char* availability_name(Availability availability) noexcept;

/// Macha's MetadataClusterStatus: what Status shows. Refreshed by the repair owner.
struct DAGDA_EXPORT ExchangeStatus {
  uint64_t generation = 0;                                ///< The head's generation as last observed.
  uint64_t observed_unix_ms = 0;                          ///< When it was observed, in Unix milliseconds.
  uint32_t replicas = 0;                                  ///< The nodes that hold the space.
  uint32_t replicas_online = 0;                           ///< Of those, the ones online.
  uint32_t write_replicas_required = 0;                   ///< The copies a write seeks.
  Availability availability = Availability::unavailable;  ///< Whether the head may be written here.
  bool stable = false;                                    ///< Whether the last validation passed.
  bool write_available = false;                           ///< Whether a write can be taken now.
  uint64_t head_holders = 0;                              ///< Of the active nodes repair last offered the head, those that took it.
  uint64_t head_present = 0;                              ///< The active nodes repair last offered the head.
  /// The space's adverts Dannan refused here since it opened (its cap on a node's adverts): each
  /// refused generation or write-copies advert, counted.
  uint64_t adverts_refused = 0;
  std::string advert_refused_why;  ///< The last refusal: which advert, and Dannan's words.
  uint64_t advert_warnings = 0;    ///< The warnings written for them: at most one an advert_warn_interval.
};

/// What history transfers have done since start.
struct DAGDA_EXPORT TransferDiagnostics {
  uint64_t transfers = 0;          ///< History transfers made.
  uint64_t entries_submitted = 0;  ///< History entries sent in them.
  uint64_t peak_in_flight = 0;     ///< The most entries in flight at once.
};

/// What the fold of several heads has done since start.
struct DAGDA_EXPORT ReconcileDiagnostics {
  uint64_t merges = 0;                ///< Merges made.
  uint64_t conflicts_created = 0;     ///< Conflicts a merge recorded.
  uint64_t conflicts_superseded = 0;  ///< Conflicts a later merge superseded.
  uint64_t set_aside = 0;             ///< Heads no merge could be made with, set aside.
};

/// One peer's refusal, as it said it: the scope check's words and generation.
struct DAGDA_EXPORT PeerRefusal {
  NodeId peer{};    ///< The peer that refused.
  std::string why;  ///< Its words.
};

/// A commit as a publish left it: who holds it, who accepted it, who refused and why.
struct DAGDA_EXPORT PublishedCommit {
  Record record;                     ///< The commit.
  Acceptance acceptance;             ///< Its acceptance here.
  std::vector<NodeId> stored_on;     ///< The nodes that stored it.
  std::vector<NodeId> accepted_on;   ///< The nodes that accepted it.
  std::vector<PeerRefusal> refused;  ///< The peers that refused it, and why.
};

/// The peers that left an ask unanswered in one round of repair turns, over every space of a node:
/// the turns after pass them over, as peers that did not answer, so a peer cut off is waited for
/// once a round and not once a space. One round's; the next asks every peer afresh.
using PeersPassedOver = std::set<NodeId>;

/// Why nobody has founded a space, as this node's last turns found it.
enum class Unfounded {
  waiting,  ///< It waits: for the node that founds it to run, or for the peers to settle first.
  refused,  ///< This node's last run to found it failed, and none has succeeded since.
};
/// The reason's name, as Status shows it.
DAGDA_EXPORT const char* unfounded_name(Unfounded why) noexcept;

/// What one turn of metadata repair did.
struct DAGDA_EXPORT RepairTurn {
  /// Demand stands, or stands again.
  bool dirty = false;
  /// It got as far as a run.
  bool ran = false;
  /// The run did not complete.
  bool failed = false;
  /// A virgin follower or a settling founder, waiting: the node goes on with what does
  /// not depend on the head.
  bool waited = false;
  /// The run failed with recovery required or no head yet: nothing else in the pass may
  /// proceed (maintenance.cpp:514-517). Macha rethrows; this is that, as evidence.
  bool hold_pass = false;
  /// Exchange::unfounded(), with another space of the node founded: `hold_pass` and `dirty` are
  /// this space's own, and hold back nothing of the others'. The node's round sets it.
  bool unfounded = false;
  std::string why;  ///< Why the run failed or waited; empty otherwise.
};

/// One space's exchange with its peers: Macha's MetadataManager at 9a08846 from here out
/// (import, push, publish, survey, founding, the fold of several heads, repair, the
/// replicator) and MetadataServer (what a peer's request does, the adverts and notices), and
/// the metadata half of its maintenance loop. Over an owner's Codec and Merge and with no
/// owner's type.
///
/// Thread-safe, except that repair_turn() and turn_due() have one owner at a time, the holder of the
/// node's convergence lock: its convergence thread, or a pass asked for by hand.
/// Lock order: Space's _mutation_mutex, then _reconciliation_mutex, then a replica's, then
/// _owed_mutex, _stalled_mutex, _unacceptable_mutex or _advert_mutex, each a leaf. No lock here is held
/// across a call to a peer but the mutation mutex, which a mutation's reconfigure holds across
/// a publish, as Macha's does (the plan's D6), and the reconciliation's, across a merge's.
class DAGDA_EXPORT Exchange {
 public:
  /// Thread-safe, but for repair_turn()'s one owner.
  static constexpr dannan::sched::ThreadSafety safety = dannan::sched::ThreadSafety::thread_safe;
  /// The survey, the import, the publish and the repair all wait on each peer in turn,
  /// each call within its deadline.
  /// A merge among it: its claims check DATA presence, and it waits for another reconciler.
  static constexpr dannan::sched::Waits repair_waits = dannan::sched::local_waits | dannan::sched::Waits::data_device | dannan::sched::Waits::network;
  /// Head repair: the peers, with no merge among it.
  static constexpr dannan::sched::Waits head_repair_waits = dannan::sched::local_waits | dannan::sched::Waits::network;
  /// Truncation: this node alone.
  static constexpr dannan::sched::Waits truncate_waits = dannan::sched::local_waits;
  /// A wait of the caller's own, on the replicator.
  static constexpr dannan::sched::Waits wait_replicated_waits = dannan::sched::Waits::locks;
  /// Status waits on nothing.
  static constexpr dannan::sched::Waits status_waits = dannan::sched::Waits::none;

  /// What an exchange runs on.
  struct Services {
    dannan::Context& context;  ///< The node's context.
    ExchangeOptions options;   ///< What the exchange runs under.
    SpaceId space{};           ///< The space exchanged.
    std::string name;          ///< The space's name, for logs and Status.
    /// This space's messages carry no space id: the one an owner's peers expect.
    bool unaddressed = false;
    /// The adverts, under their names; none: Dagda's own under the space's id.
    std::string generation_advert;
    std::string write_copies_advert;  ///< The write-copies advert's name; none: Dagda's own.
    /// What the peers' share of a commit's claims goes through.
    ClaimBarrier* claims = nullptr;
    /// Dates a set-aside head; its wait is `garbage_grace`.
    const dannan::contract::WallClock* wall = nullptr;
    std::chrono::milliseconds garbage_grace{std::chrono::hours(24 * 30)};  ///< How long a set-aside head is kept.
    /// What repair's turns are timed by: the node's maintenance clock.
    const dannan::contract::TimeSource* time = nullptr;
    dannan::status::NodeEvents::Kind metadata_event = 0;  ///< The node event a head set moved raises.
    /// Told, on any thread and with nothing held, that a turn may be due.
    std::function<void()> wake;
    /// The node's check on what a caller's work may wait on.
    dannan::sched::WaitGuard* guard = nullptr;
    /// With the node's maintenance off, where a catch-up read runs (the spaces' thread); false when
    /// it is refused, as stopping. None: the convergence loop fetches what the caught-up signal
    /// learns, as one of its runs.
    std::function<bool(std::function<void()>)> catch_up_on;
  };

  /// An exchange over `services`, idle until attach().
  explicit Exchange(Services services);
  ~Exchange();
  Exchange(const Exchange&) = delete;
  Exchange& operator=(const Exchange&) = delete;

  /// Starts the replicator, the adverts and the roster watch over `space`, which outlives
  /// this. Once.
  void attach(Space& space);
  /// Ends them. What is owed stays owed: the commits are accepted here and repair offers their
  /// heads after a restart. Nothing restores a claim record that did not reach a peer:
  /// repair_once offers heads only, and the peer's copies are protected by the head's inventory
  /// and the 30-day gates, as in Macha. A call in flight is cancelled. Idempotent.
  void stop() DANNAN_EXCLUDES(_owed_mutex);
  /// The exchange begins to stop: every call to a peer waited on is answered at once, as stopping,
  /// and none is placed after. A node calls it before it joins the threads that call through the
  /// exchange (convergence and maintenance), so a peer that does not answer never holds the stop (law 4).
  /// Idempotent; thread-safe; waits on nothing.
  void begin_stop() noexcept;

  /// The space's name.
  const std::string& name() const noexcept { return _services.name; }
  /// The space's id.
  const SpaceId& space_id() const noexcept { return _services.space; }
  /// Whether this space's messages carry no space id.
  bool unaddressed() const noexcept { return _services.unaddressed; }
  /// The space attached.
  Space& space() noexcept { return *_space; }

  // ---- The seams a Space runs on ------------------------------------------
  /// What a read or a mutation with no usable head stands on: Macha's read_record_base, by one
  /// time point, survey_call after it begins (the ruling of 2026-12-13). Each stage, the survey,
  /// a head's holders and each fetch of its history, is given survey_call or the time left, the
  /// lesser; none starts once it has passed, and no merge is started then. What the read left by
  /// it is named in the answer's short_why, and the head is the best it had, this node's own at
  /// least. So one read holds the spaces worker survey_call at most, plus the commits it makes
  /// (a founding, a merge started in time), each bounded as a commit. `by`, when sooner and not the
  /// epoch, ends the read there instead (a commit's deadline): a founding survey it cuts short
  /// founds nothing, and the read throws HeadsNotReady saying so.
  ConvergedRecord read_base(dannan::contract::TimePoint by = {});
  /// The agreed members and active peers but this node, and those of them not active now.
  OtherNodes others() const;
  /// read_base(), and how many of the nodes a majority is of (majority_nodes()) its head covers: a node counts when it
  /// answered the read's survey with its heads and each is in the head's history, never by the
  /// clocks alone. One that did not answer, has not opened this space, or holds a head that could
  /// not be imported or was set aside does not. Every active peer among them is asked at once; the read goes on as
  /// soon as a majority counts and ends the calls still out, whose peers it holds nothing against.
  /// Short of one it waits for every answer, and names each node left out. Nothing it asks waits
  /// past `by`, on this exchange's clock: each call, the survey's and the fetches of the heads it
  /// found, is given survey_call or the time left, the lesser, and none starts once `by` has passed.
  /// Throws as read_base() does.
  ComparedHead read_by_majority(dannan::contract::TimePoint by);
  /// A commit accepted here: the adverts, and a notice when the head set moved.
  void accepted(const Acceptance& acceptance, bool heads_changed, const Record& committed);
  /// A policy commit, published to the active set on the control frame (R2).
  PublishedCommit publish_to_active(const Record& record);
  /// `record`, accepted here, offered on the control frame, at once, to every active peer among the
  /// cluster's agreed members until a majority of the members, this node counted, hold it
  /// (SpaceSpec::majority): how many held it of how many members, and short of a majority the
  /// members nothing was sent to and those that did not confirm. A peer that already holds it counts. Each offer is
  /// bounded by majority_offer_call, and those still running once a majority holds it are
  /// cancelled; a peer that fails is passed over. Waits on the peers, majority_offer_call at most.
  MajorityOffer confirm(const Record& record);
  /// The cluster's agreed members, this node counted: what a majority here is of. Waits on nothing.
  size_t members() const;
  /// What this node knows of the peers' heads, for the space's reads.
  RemoteKnown remote_known() const noexcept;
  /// Nothing, or why `writer` may not commit to this space as the peers see it.
  std::optional<std::string> scope_refusal(const NodeId& writer) const;

  // ---- A peer's request ----------------------------------------------------
  /// `peer`'s notice of a head set moved: an equal generation may carry a sibling, and only one
  /// made stale by a strictly newer generation is ignored.
  void note_notice(const NodeId& peer, uint64_t generation);
  /// A head a holder has that this node does not cover, as the caught-up signal learned it. It is
  /// demand: the convergence loop's next run fetches it, or with no loop (`catch_up_on`) one
  /// catch-up read at a time does, bounded by survey_call, again while it fails on the node's
  /// clock, from convergence_settle doubling to retry_backoff.
  void note_behind(const Acceptance& head);
  /// How many catch-up reads ran.
  uint64_t catch_ups() const noexcept { return _catch_ups.load(std::memory_order_relaxed); }
  /// How many of those catch-up reads failed.
  uint64_t catch_up_failures() const noexcept { return _catch_up_failures.load(std::memory_order_relaxed); }

  // ---- The caught-up signal ------------------------------------------------
  /// This space's, once attached; nothing before.
  CaughtUpTracker* caught_up() noexcept { return _caught_up.get(); }
  /// Keeps this space's caught-up table from attach to stop, for held_by_all(): a space whose
  /// tombstones wait for every holder (SpaceSpec::sweep_after_holders). Call once, after attach.
  void keep_holders_table();
  /// CaughtUpTracker::held_by_all(), waiting on nothing; none before attach.
  std::optional<HeadClock> held_by_all();
  /// Whether keep_holders_table() was called: Status names who holds the sweep only then.
  bool keeps_holders_table() const noexcept { return _holders_kept.load(std::memory_order_acquire); }
  /// CaughtUpTracker::holding(), waiting on nothing; none holds it before attach.
  CaughtUpTracker::Holding sweep_holding();

  // ---- The replica's answers, remote's and known generations ---------------
  /// The highest generation a peer has advertised or announced.
  uint64_t remote_generation() const noexcept;
  /// The highest generation known here, this node's own or a peer's.
  uint64_t known_generation() const;
  /// Moves each time the remote generation rises.
  uint64_t remote_epoch() const noexcept { return _remote_epoch.load(std::memory_order_acquire); }
  /// How many times this node announced that its head set moved.
  uint64_t announcements() const noexcept { return _announcements.load(std::memory_order_relaxed); }
  /// How many offers of an accepted head a present peer did not take, each peer of each offer
  /// counted. It has the head from its own repair instead. Thread-safe; waits on nothing.
  uint64_t offers_deferred() const noexcept { return _offers_deferred.load(std::memory_order_relaxed); }
  /// The heads, as the exchange's own survey asks of this node.
  std::vector<Acceptance> certificates() const;

  // ---- Publish -------------------------------------------------------------
  /// Stores `record` on `nodes`, nearest first, until the write copies hold it, this node
  /// being the first and required, and accepts it on each, its ancestry pushed first. A
  /// peer's failure is recorded and does not fail it. Throws when this node cannot.
  PublishedCommit publish_commit(const std::vector<dannan::membership::NodeRecord>& nodes, const Record& record, std::span<const uint8_t> delta,
                                 dannan::sched::FrameType frame, const TreePause& pause = {});

  // ---- Repair --------------------------------------------------------------
  /// Macha's repair_once: selects a head under the space's mutation lock, then offers it
  /// to every node present without. Throws HeadsNotReady when it cannot, and what `pause`
  /// throws.
  void repair_once(const TreePause& pause = {});
  /// repair_once, its waits checked against `work`'s (repair_waits).
  void repair_once(const dannan::sched::WorkContext& work, const TreePause& pause = {});
  /// Each head flagged unreconstructable, fetched whole from a peer and re-anchored. How
  /// many were. A peer's failure moves on to the next.
  size_t repair_unreconstructable_heads(dannan::sched::FrameType frame, const TreePause& pause = {});
  /// repair_unreconstructable_heads, its waits checked against `work`'s (head_repair_waits).
  size_t repair_unreconstructable_heads(const dannan::sched::WorkContext& work, dannan::sched::FrameType frame, const TreePause& pause = {});
  /// The record `hash` names, from a peer that holds it, for a caller that only reads it: nothing is kept here. Every
  /// active peer is asked at once whether it does, then those that do in turn, each step within survey_call. A record
  /// whose hash does not hold over its fields is passed over. None where no peer gave it. Throws only what `pause` throws.
  std::optional<Record> fetch_record(const Hash256& hash, dannan::sched::FrameType frame, const TreePause& pause = {});
  /// What each active peer that answered says of the authors it made for this space (Replica::own_authors), every one
  /// asked at once and given survey_call. A peer that fails, does not have the space open or is of a build that does
  /// not know the question is left out, and so is this node. Throws only what `pause` throws.
  std::vector<message::AuthorsReply> peer_authors(dannan::sched::FrameType frame, const TreePause& pause = {});
  /// What this node answers one that asks peer_authors: the put numbers it knows are closed, its own authors' and
  /// others', then its heads. No numbers while it knows its heads were lost.
  message::AuthorsReply authors_answer() const;
  /// Of the authors in `wanted`, each with the highest number a claim held here bears, up to which number the puts are
  /// closed, as a holder may release by: no head this node lacks can name what was put under one. An author with
  /// nothing closed has no entry. Nothing at all while a head accepted here cannot be used, or while this node knows
  /// its heads were lost. Peers are asked, as peer_authors asks, only for what this node's own numbers and what it
  /// has learnt (Replica::facts) leave uncovered; an answer counts only beside heads known here. Read what the heads name after this, never before. Throws only
  /// what `pause` throws. Thread-safe.
  HeadClock closed_puts(const HeadClock& wanted, dannan::sched::FrameType frame, const TreePause& pause = {});
  /// Expires what was set aside past the grace, then re-roots history past the thresholds.
  /// Under the space's mutation lock, so a commit waits for it.
  void truncate_history(size_t record_threshold, uint64_t byte_threshold);
  /// truncate_history at the options' thresholds.
  void truncate_history();
  /// truncate_history at the options' thresholds, its waits checked against `work`'s (truncate_waits).
  void truncate_history(const dannan::sched::WorkContext& work);
  /// One turn of the node's convergence thread, the metadata half of Macha's loop (maintenance.cpp:344-542):
  /// events absorbed, then a run if demand stands and it is due. `forced` ignores the
  /// settle and the backoff, as run_maintenance_once does. `round` is the round's own, shared by the
  /// turns of its spaces: the peers in it are passed over, and those that leave an ask of this turn's
  /// unanswered join it. None: this turn's alone. Throws only what a stop throws.
  RepairTurn repair_turn(std::stop_token stop, bool forced = false, PeersPassedOver* round = nullptr);
  /// Nobody is known to have founded the space, and the last run could not or waits for its founder:
  /// genesis alone here, no head lost, no later generation heard of. It names nothing. The
  /// value is why; none when the space is founded or not known to be unfounded. As
  /// repair_turn(), one owner at a time.
  std::optional<Unfounded> unfounded() const;
  /// When a turn next has anything to do, with demand standing.
  std::optional<dannan::contract::TimePoint> turn_due() const;

  // ---- The replicator ------------------------------------------------------
  /// Commits accepted here whose head is not yet offered or whose claims are not yet made.
  size_t replication_pending() const DANNAN_EXCLUDES(_owed_mutex);
  /// Waits until the replicator has offered the head owed and made the claims owed. False on timeout.
  bool wait_replicated(std::chrono::milliseconds timeout) DANNAN_EXCLUDES(_owed_mutex);
  /// The space's seam: a commit is owed.
  void wake_replicator() DANNAN_EXCLUDES(_owed_mutex);

  // ---- What Status shows ---------------------------------------------------
  /// The replica's last validation, and why it failed if it did, for Status.
  void note_validation(bool validated, std::string_view reason = {});
  /// What Status shows, as last refreshed.
  ExchangeStatus status() const noexcept;
  /// How many peers this node has compared itself with since the space opened: every head such a peer
  /// answered with was taken here, so a number of this node's that it knew would have been seen.
  size_t peers_compared() const DANNAN_EXCLUDES(_compared_mutex);
  /// The convergence demand's counters.
  ConvergenceDemandDiagnostics demand() const noexcept { return _demand.diagnostics(); }
  /// What history transfers have done since start.
  TransferDiagnostics transfers() const noexcept {
    return {_history_transfers.load(std::memory_order_relaxed), _history_entries_submitted.load(std::memory_order_relaxed),
            _history_peak_in_flight.load(std::memory_order_relaxed)};
  }
  /// What the fold has done since start.
  ReconcileDiagnostics reconciliations() const noexcept {
    return {_reconciliations.load(std::memory_order_relaxed), _conflicts_created.load(std::memory_order_relaxed),
            _conflicts_superseded.load(std::memory_order_relaxed), _heads_set_aside.load(std::memory_order_relaxed)};
  }
  /// The refusals peers gave this node last, one per peer.
  std::vector<PeerRefusal> refusals() const DANNAN_EXCLUDES(_refusals_mutex);
  /// Whether `peer` is in its time out from commit calls.
  bool stalled(const NodeId& peer) const DANNAN_EXCLUDES(_stalled_mutex);
  /// The turn's demand, for an owner whose own event wants a run.
  void request_demand();

 private:
  struct PendingCall {
    std::shared_ptr<contract::CallWait> wait;
    std::shared_ptr<dannan::net::CallHandle> handle;
  };

  using Peer = dannan::membership::NodeRecord;
  using FrameType = dannan::sched::FrameType;

  // Whether a commit call or history push skips `peer`: in its time out, unless a majority offer asks.
  bool set_aside(const NodeId& peer) const DANNAN_EXCLUDES(_stalled_mutex);

  NodeId self() const;
  // The nodes a majority is of: the cluster's agreed members (the maintainer, 2026-12-24), present or
  // not; never none.
  std::set<NodeId> majority_nodes() const;
  Bytes addressed(Bytes payload) const;
  PendingCall start_call(const Peer& owner, message::MessageType type, Bytes payload, FrameType frame, std::chrono::milliseconds deadline,
                         dannan::net::CallWatch watch = {}, std::shared_ptr<contract::CallArrivals> arrivals = {});
  // The outcome, by the call's deadline; throws std::runtime_error while stopping.
  dannan::net::CallOutcome wait_call(PendingCall& pending);
  dannan::net::CallOutcome call(const Peer& owner, message::MessageType type, Bytes payload, FrameType frame);
  // A reply, or throw why none came.
  dannan::net::Message reply_of(dannan::net::CallOutcome outcome) const;
  // True for a yes. A refusal is noted against the peer; anything else is a no.
  bool bool_of(const Peer& owner, const dannan::net::Message& reply);
  void note_refusal(const Peer& owner, const dannan::net::Message& reply) DANNAN_EXCLUDES(_refusals_mutex);
  // Whether `peer`'s last answer was that it has not opened the space, so it is no holder of it.
  bool without_space(const NodeId& peer) const DANNAN_EXCLUDES(_refusals_mutex);
  // Forgets that answer: `peer` is to be asked again. Whether there was one.
  bool forget_without_space(const NodeId& peer) DANNAN_EXCLUDES(_refusals_mutex);

  // A read's one time point: nothing it asks is given past `by`, and nothing starts once `by` has
  // passed. What it left by then is named in `left`, each "<host> (<stage>)": the read is short.
  struct ReadBound {
    dannan::contract::TimePoint by{};
    std::vector<std::string> left;
    // When the read began: its first survey was given `by - started`, which the time point cut short
    // only if that is less than the survey's own call.
    dannan::contract::TimePoint started{};
    // The peers whose answer to its last survey said what they hold. One missing here is only named
    // (SpaceView::unheard); it stops nothing, as one in `left` does.
    std::set<NodeId> heard{};
    void leave(const std::string& host, std::string_view stage);
    std::string why() const;  // `left`, joined; empty for a whole read.
  };
  // With `bound`, each call of the walk is given that long rather than the call deadline. With
  // `read`, no call is given past its time point, and none starts once it has passed.
  bool import_history_from_peer(const Peer& owner, const Hash256& target, FrameType frame, const TreePause& pause,
                                std::optional<std::chrono::milliseconds> bound = std::nullopt, ReadBound* read = nullptr);
  // Of `sources`, those that answer for `hash`'s history entry within `bound`, all asked at once.
  // One that leaves it unanswered joins `missed`.
  std::vector<Peer> history_holders(const std::vector<Peer>& sources, const Hash256& hash, FrameType frame, std::chrono::milliseconds bound,
                                    PeersPassedOver& missed);
  bool push_history_to_peer(const Peer& owner, const Hash256& target, FrameType frame, const TreePause& pause);
  HistoryEntry commit_history_entry(const Record& record, std::span<const uint8_t> delta = {}) const;
  std::vector<Hash256> record_parents(const Record& record) const;
  // What this node knows is closed, where that is true beside `record`; nothing where it is not known to be.
  HeadClock closed_beside(const Record& record) const;
  // A peer's commit call, waited for while it makes progress. Throws when the peer is
  // stalled or stalls.
  dannan::net::Message commit_call(const Peer& owner, message::MessageType type, Bytes payload, FrameType frame) DANNAN_EXCLUDES(_stalled_mutex);
  bool store_commit_on(const Peer& owner, const HistoryEntry& compact, const Record& record, FrameType frame, const TreePause& pause);
  bool accept_commit_on(const Peer& owner, const Record& record, const Acceptance& acceptance, FrameType frame);
  // What a survey found: every head, beside the node that answered with it.
  using HeadSurvey = std::vector<std::pair<Peer, Acceptance>>;
  // Every head the `nodes` hold: every peer but those in `missed` is asked at once and given
  // `bound`, and one that leaves it unanswered joins them.
  // Those whose answer says what they hold, their heads or none (holds_none()), join `heard`, when given.
  HeadSurvey discover_accepted_heads(const std::vector<Peer>& nodes, FrameType frame, std::chrono::milliseconds bound, PeersPassedOver& missed,
                                     std::set<NodeId>* heard = nullptr);
  // Whether `reply`, a refusal of a head survey, proves that `owner` holds no head of the space.
  bool holds_none(const Peer& owner, const dannan::net::Message& reply) const;
  bool replicate_accepted_head(const Peer& owner, const Record& record, const Acceptance& acceptance, FrameType frame, const TreePause& pause);
  // The survey, the import, the fold of what stands (mgr:1127-1315), and the one head left.
  // A head no merge can be made with is set aside, so this never waits for one. Throws
  // HeadsNotReady when no head stands, or several and this space's owner gave no merge.
  // A peer in `missed`, or that joins it here, is asked nothing more; none given: this read's alone.
  // With `read`, its survey is given survey_call or the time left, and a peer it could not ask by
  // then, or that did not answer in the time cut short, is left.
  Record read_group(const std::vector<Peer>& nodes, FrameType frame, const TreePause& pause = {}, PeersPassedOver* missed = nullptr, ReadBound* read = nullptr);
  // read_group() past its survey: `surveyed` is what `nodes` answered. With `read`, each fetch of a
  // head's history is given survey_call or the time left, the lesser, and a head not had by the
  // time point is left, as one nobody gave is, and named. A merge it publishes is a commit, bounded
  // as one; with `read`, none is started past the time point or on a read already short, and this
  // node's own head is the answer. A head from a short read is returned uncached: the Space
  // installs it labelled.
  Record settle_heads(const std::vector<Peer>& nodes, HeadSurvey surveyed, FrameType frame, const TreePause& pause, PeersPassedOver& missed,
                      ReadBound* read = nullptr) DANNAN_EXCLUDES(_unacceptable_mutex, _compared_mutex);
  // survey_call, or the time left before `read`'s time point when that is less: zero once it has passed.
  std::chrono::milliseconds survey_bound(const ReadBound* read) const;
  // One merge and its publish: `left` is the lower hash. Throws what sets a head aside, a
  // MergeUnavailable or a DecodeError, and anything else for what ends the read.
  void reconcile(const std::vector<Peer>& nodes, const Record& left, const Record& right, FrameType frame, const TreePause& pause, size_t remaining);
  struct RecoverySurvey {
    bool complete = false;
    bool durable_history = false;
  };
  // With `read`, each call is given survey_call or the time left; one not made by then leaves the survey incomplete.
  RecoverySurvey recover_from_committed_checkpoints(const std::vector<Peer>& active, const ReadBound* read = nullptr);
  // With `read`, its survey and what follows run by the read's time point, and a space is not
  // founded on a survey that time cut short.
  Record discover_or_form(const TreePause& pause = {}, PeersPassedOver* missed = nullptr, ReadBound* read = nullptr);
  // repair_once, passing over the peers in `missed`, which those that leave an ask unanswered join.
  void repair_round(const TreePause& pause, PeersPassedOver& missed);
  // Whether a commit call or a history push set `peer` aside at `since` or after.
  bool stalled_since(const NodeId& peer, dannan::contract::TimePoint since) const DANNAN_EXCLUDES(_stalled_mutex);
  void enter(const dannan::sched::WorkContext& work, dannan::sched::Waits declared, std::string_view operation) const;

  void advertise_generation(uint64_t generation);
  void announce(uint64_t generation);
  void raise_remote(uint64_t generation) noexcept;
  void submit_catch_up();
  void catch_up();
  void notify_metadata();
  void observe_roster(const dannan::RosterChange& change) DANNAN_EXCLUDES(_roster_mutex);
  void replication_loop(std::stop_token stop) DANNAN_EXCLUDES(_owed_mutex);
  void offer_to_all(const Record& head, const std::stop_token& stop);
  // Counts a peer that did not take the head offered, and warns of it, once a minute at most.
  void note_offer_deferred(const NodeId& peer, uint64_t generation, std::string_view why, const std::stop_token& stop) DANNAN_EXCLUDES(_offer_warned_mutex);
  void claims_loop(std::stop_token stop) DANNAN_EXCLUDES(_owed_mutex);
  bool absorb_events();
  void note_retry_trigger(dannan::contract::TimePoint now);
  std::optional<dannan::contract::TimePoint> retry_trigger_due() const;
  void enter_stage(std::string_view stage) const;
  void publish_replica_state(bool validated, std::string_view reason);

  const Services _services;
  const ExchangeOptions& _options;
  dannan::Context& _context;
  const dannan::contract::TimeSource& _time;
  const dannan::status::ScopedLogger _logger;
  Space* _space = nullptr;
  std::atomic_bool _stopping{false};
  // The calls waited on, which stop() ends.
  contract::InFlightCalls _calls{"node is stopping; a call to a peer was cancelled"};

  std::atomic_uint64_t _remote_generation{0};
  std::atomic_uint64_t _remote_epoch{0};
  std::atomic_uint64_t _heard{0};
  std::atomic_uint64_t _announcements{0};
  std::atomic_uint64_t _advertised{0};
  std::atomic_uint64_t _offers_deferred{0};
  mutable dannan::contract::Mutex _offer_warned_mutex;
  std::optional<dannan::contract::TimePoint> _offer_warned DANNAN_GUARDED_BY(_offer_warned_mutex);

  mutable dannan::contract::Mutex _stalled_mutex;
  mutable std::map<NodeId, dannan::contract::TimePoint> _stalled_until DANNAN_GUARDED_BY(_stalled_mutex);
  // Peer certificates this replica cannot accept, not tried again for 30 s: read_group
  // runs on nearly every read, and would reject and log them afresh. Expired ones go as a new
  // one is added.
  struct Unacceptable {
    dannan::contract::TimePoint until;
    bool unadmitted = false;  ///< Refused by the owner's admission (D6's HLC): owed, so tried again.
  };
  mutable dannan::contract::Mutex _unacceptable_mutex;
  std::map<Hash256, Unacceptable> _unacceptable_until DANNAN_GUARDED_BY(_unacceptable_mutex);
  // The earliest a head left unadmitted may be tried again, noted by any settle since maintenance
  // last looked: a run that took everything else keeps its demand until then, so the head is
  // merged once the wall passes its stamp with no event to wake it (keep-both, case 19).
  std::optional<dannan::contract::TimePoint> _admit_again DANNAN_GUARDED_BY(_unacceptable_mutex);
  mutable dannan::contract::Mutex _refusals_mutex;
  std::map<NodeId, std::string> _refusals DANNAN_GUARDED_BY(_refusals_mutex);
  // The peers whose last answer was that they have not opened the space.
  std::set<NodeId> _without_space DANNAN_GUARDED_BY(_refusals_mutex);

  // The peers whose every head was taken here since the open; nothing runs under it.
  mutable dannan::contract::Mutex _compared_mutex;
  std::set<NodeId> _compared DANNAN_GUARDED_BY(_compared_mutex);

  // The accepted heads, where every one of them can be used here; nothing where one cannot, or there is none.
  std::optional<std::vector<Record>> every_head_usable() const;

  // Each peer's write-copies advert as last seen; nothing runs under it.
  dannan::contract::Mutex _roster_mutex;
  std::map<NodeId, std::optional<uint64_t>> _peer_write_copies DANNAN_GUARDED_BY(_roster_mutex);
  uint64_t _roster_watch = 0;
  // The space's watch on its committed head, which advertises the generation.
  uint64_t _moved_watch = 0;
  // The watches' hold on this object, so a change posted as it stops finds nothing.
  struct RosterHold {
    dannan::contract::Mutex mutex;
    Exchange* exchange DANNAN_GUARDED_BY(mutex) = nullptr;
  };
  std::shared_ptr<RosterHold> _roster_hold;

  // With no convergence loop, the one catch-up read: set while it is queued, running or waiting
  // out its backoff, so it never runs twice at once. The backoff is the flight's own.
  std::atomic_bool _catching_up{false};
  std::atomic_uint64_t _catch_ups{0};
  std::atomic_uint64_t _catch_up_failures{0};
  std::chrono::milliseconds _catch_up_backoff{0};
  dannan::contract::Mutex _catch_up_mutex;
  std::shared_ptr<dannan::contract::TimeWait> _catch_up_wait DANNAN_GUARDED_BY(_catch_up_mutex);

  // Guards no state: serialises merge and publish, so readers who all see one divergence do
  // not each mint a commit. Held across the merge's tree reads, claims and publish, and taken
  // only on seeing several heads. After Space's _mutation_mutex, which a repair run holds
  // here and a read does not.
  dannan::contract::IoMutex _reconciliation_mutex;
  std::atomic_uint64_t _reconciliations{0};
  std::atomic_uint64_t _conflicts_created{0};
  std::atomic_uint64_t _conflicts_superseded{0};
  std::atomic_uint64_t _heads_set_aside{0};

  // What the replicator's two threads are doing, beside the space's own queue.
  mutable dannan::contract::Mutex _owed_mutex;
  std::condition_variable_any _owed_changed;
  bool _replicating DANNAN_GUARDED_BY(_owed_mutex) = false;  // offering a head
  bool _claiming DANNAN_GUARDED_BY(_owed_mutex) = false;     // making commits' claims

  std::atomic_uint64_t _history_transfers{0};
  std::atomic_uint64_t _history_entries_submitted{0};
  std::atomic_uint64_t _history_peak_in_flight{0};

  std::atomic_uint64_t _status_generation{0};
  std::atomic_uint64_t _status_observed_unix_ms{0};
  std::atomic_uint32_t _status_replicas{0};
  std::atomic_uint32_t _status_replicas_online{0};
  std::atomic_uint32_t _status_write_required{0};
  std::atomic<Availability> _status_availability{Availability::unavailable};
  std::atomic_bool _status_stable{false};
  std::atomic_bool _status_write_available{false};
  std::atomic_uint64_t _head_holders{0};
  std::atomic_uint64_t _head_present{0};

  // The adverts Dannan refused this space, and the warning's pace. A leaf; nothing runs under it.
  void advert_refused(std::string_view which, std::string_view why) DANNAN_EXCLUDES(_advert_mutex);
  std::atomic_uint64_t _adverts_refused{0};
  std::atomic_uint64_t _advert_warnings{0};
  mutable dannan::contract::Mutex _advert_mutex;
  std::string _advert_refused_why DANNAN_GUARDED_BY(_advert_mutex);
  std::optional<dannan::contract::TimePoint> _advert_warned DANNAN_GUARDED_BY(_advert_mutex);

  // The turn's: repair_turn() alone reads and writes these.
  ConvergenceDemand _demand;
  uint64_t _absorbed_metadata = 0;
  uint64_t _absorbed_topology = 0;
  uint64_t _last_remote_epoch = 0;
  uint64_t _last_local_generation = 0;
  std::vector<NodeId> _last_active;
  dannan::contract::TimePoint _retry_due{};
  dannan::contract::TimePoint _formation_settle_due{};
  // A failed run's backoff, doubling from retry_backoff to retry_backoff_most and never
  // parked: repair is retried for as long as there is demand.
  dannan::sched::RetryState _retry;
  dannan::sched::RetryPolicy retry_policy() const noexcept;
  // What a run that waits (a virgin space, a follower) waits: the backoff as it stands.
  std::chrono::milliseconds waited_backoff() const noexcept;
  std::optional<dannan::contract::TimePoint> _retry_first;
  dannan::contract::TimePoint _retry_last{};
  bool _failed = false;
  bool _waited = false;  // The last turn with demand waited for a founder, or for the peers to settle.
  // When a turn last saw an event: a run begun within the settle of it had not seen the burst
  // settle, and failing, is retried once it has (a heal's burst, which nothing may follow).
  std::optional<dannan::contract::TimePoint> _last_event;

  std::unique_ptr<CaughtUpTracker> _caught_up;
  std::atomic<bool> _holders_kept{false};  // keep_holders_table() was called
  std::jthread _replicator;                // offers heads
  std::jthread _claimer;                   // makes commits' claims on the peers
};

}  // namespace dagda::heads
