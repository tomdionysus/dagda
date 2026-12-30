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
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "dagda/export.h"
#include "dagda/heads/cache_seed.h"
#include "dagda/heads/codec.h"
#include "dagda/heads/record.h"
#include "dagda/heads/replica.h"
#include "dagda/heads/tree.h"
#include "dagda/heads/watch_gate.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_source.h"
#include "dannan/sched/work.h"
#include "dannan/status/log.h"

namespace dagda::heads {

/// A mutation or a read this node cannot serve now, and may on another try: Macha's
/// MetadataNotReady. A commit's own refusal says which floor failed.
class DAGDA_EXPORT HeadsNotReady : public std::runtime_error {
 public:
  /// Takes the reason as std::runtime_error does.
  using std::runtime_error::runtime_error;
};

/// A commit or a merge whose own tree node was gone from this node once it was claimed: not published,
/// and made again.
class DAGDA_EXPORT NodeGone : public HeadsNotReady {
 public:
  /// Takes the reason as std::runtime_error does.
  using HeadsNotReady::HeadsNotReady;
};

/// A space with no head here, whose owner refuses to found it now (SpaceSpec::founding): nothing is
/// written. A read tells from `unproven()` whether that is because nobody has written the space.
class DAGDA_EXPORT NotFounded : public HeadsNotReady {
 public:
  /// Takes the reason as std::runtime_error does.
  using HeadsNotReady::HeadsNotReady;
  /// The members that did not show, when asked, that they hold no head of the space: those away,
  /// those that did not answer, and those whose answer does not say. Empty: every agreed member and
  /// every active peer holds none, so a read finds nothing. None: the members were not asked.
  const std::optional<std::vector<NodeId>>& unproven() const noexcept { return _unproven; }
  /// Records what the members answered.
  void asked(std::vector<NodeId> unproven) { _unproven = std::move(unproven); }

 private:
  std::optional<std::vector<NodeId>> _unproven;
};

/// A commit that failed after this node took one of its attempts: it may stand here, and may yet
/// reach the peers, so the caller reads before writing again. Every other exception out of a
/// commit, CommitNotReplicated and contract::MaintenanceStopping aside, means nothing was written
/// by it or an earlier attempt of it. A HeadsNotReady, as it always was.
class DAGDA_EXPORT CommitMayLand final : public HeadsNotReady {
 public:
  /// Takes the reason as std::runtime_error does.
  using HeadsNotReady::HeadsNotReady;
};

class Exchange;

/// A key a caller owns, naming its mutation so that it can tell after a crash whether
/// it took effect: Macha's MetadataMutationIdentity. `sequence` increases across that
/// caller's mutations, and a head whose clock has reached it holds the mutation.
struct DAGDA_EXPORT ExternalIdentity {
  NodeId origin{};        ///< The caller's own id, an entry of the head's clock.
  uint64_t sequence = 0;  ///< This mutation's place in the caller's order; never zero.
};

/// Where a space's heads are kept. Macha has one every-node space. `node_local` is
/// this node's alone (slice 1, D3): never advertised, exchanged, offered or repaired,
/// its tree nodes in a pack of its own under the node-local key. Its values and its head may
/// name neither a DATA nor a CONTROL object, held here or not, as nothing would keep it: a
/// commit that names one afresh is refused, saying which. `replicas: N` is L2's,
/// which waits on holders that do not exist yet (slice 2), and open() refuses it.
struct DAGDA_EXPORT Policy {
  /// Which placement the space is under.
  enum class Kind : uint8_t {
    every_node,  ///< Every node of the domain holds the space (the default).
    replicas,    ///< `replicas` holders per head (L2's); refused until holders exist.
    node_local   ///< This node's alone, never exchanged (D3).
  };
  Kind kind = Kind::every_node;  ///< The placement.
  uint32_t replicas = 0;         ///< The holder count for Kind::replicas; zero otherwise.

  /// Every node holds the space.
  static Policy every_node() { return {}; }
  /// `count` holders per head; open() refuses it until L2 places holders.
  static Policy replicas_of(uint32_t count) { return {Kind::replicas, count}; }
  /// This node's alone.
  static Policy node_local() { return {Kind::node_local, 0}; }
  /// Whether this is the node-local policy.
  bool is_node_local() const noexcept { return kind == Kind::node_local; }
};

/// Nothing, or why a space may not open under `policy`: every_node and node_local open,
/// replicas is refused with the reason. Waits on nothing.
DAGDA_EXPORT std::optional<std::string> policy_refusal(const Policy& policy);

/// The claims a commit named: what the peers' share is, not a second derivation.
struct DAGDA_EXPORT CommitClaims {
  std::vector<ObjectId> data;     ///< DATA objects claimed under the commit's dot.
  std::vector<ObjectId> control;  ///< CONTROL objects claimed under the commit's dot.
  /// The ids' size in bytes, what the owed backlog is bounded by.
  uint64_t bytes() const noexcept { return (data.size() + control.size()) * sizeof(ObjectId); }
};

/// Two heads the reconciler is folding, in the one order every reconciler takes them:
/// `primary` has the lower hash, and is the commit's previous; `secondary` is its one merge
/// parent. Valid for the call.
struct DAGDA_EXPORT MergeHeads {
  const Record& primary;         ///< The head with the lower hash: the merge's previous.
  const Record& secondary;       ///< The other head: the merge's one merge parent.
  const State& primary_state;    ///< `primary` decoded by the owner's codec.
  const State& secondary_state;  ///< `secondary` decoded by the owner's codec.
  const TreeNodeStore& reader;   ///< The node store as it stands, on this node alone.
  TreeNodeStore& nodes;          ///< The node store that writes the merged tree, on this node alone.
  const TreePause& pause;        ///< Called between steps of a long walk; what it throws goes through.
  /// The two heads show one dot issued twice, a snapshot reverted (Replica::forked): a clock's
  /// coverage of a dot is no proof the other side saw that write. Told only to a merge that
  /// reads it (Merge::reads_fork); false otherwise.
  bool fork = false;
};

/// The owner's merge of two heads: an owner's type lives behind this, and Dagda knows only
/// what it says of the result. Thread-safe.
///
/// Every reconciler of a pair must mint one commit (H8), so the state is a function of the
/// two heads alone: their clocks joined and nothing of this node's in them (R3), their tree
/// merged by what differs, and merge parents of exactly the secondary's hash.
///
/// `base` is the two heads' common ancestor as this node holds it, and is outside that
/// promise. History truncates per node (H16), so one reconciler may hold the ancestor and
/// another not; a merge that lets `base` change its result makes sibling commits, which are
/// two heads like any others and are folded in their turn. Such a merge must settle when it
/// folds its own siblings, or the nodes never reach one head (the plan's Q5, C40). The walk
/// is only made for a merge that says it reads `base`; Macha's does not.
class DAGDA_EXPORT Merge {
 public:
  /// What a merge came to.
  struct Result {
    /// The merged state. Empty, with `why`: the merge cannot be made with what this node can
    /// reach now, and the head that is not this node's own is set aside (H10).
    State state;
    /// Why there is no state; empty when there is one.
    std::string why;
    /// The change against the primary, when the owner can say it. The frame is this if it is
    /// strictly smaller than the record, else the record (H9).
    Bytes delta;
    /// What the commit brings in beside its tree's nodes, which Dagda collects itself: objects
    /// the change names, conflict alternatives among them. All claimed here under the merge's
    /// dot (H22). None is looked for elsewhere: a merge refuses nothing for an object this node
    /// does not hold, as its parents' holders may be away.
    CommitClaims claims;
    /// Conflicts this merge made, for the reconciliation's line and figures. The conflicts are
    /// the owner's blob (H11).
    uint64_t conflicts_created = 0;
    /// Conflicts this merge settled, for the reconciliation's line and figures.
    uint64_t conflicts_superseded = 0;
    /// Conflicts still standing after this merge, for the reconciliation's line and figures.
    uint64_t conflicts_standing = 0;
  };
  /// Destroyed through the interface.
  virtual ~Merge() = default;
  /// The merge of `heads`, with their common ancestor `base` when this merge reads it and
  /// this node holds it. Throwing DecodeError is as `why`: a node one branch needs that no
  /// node present can supply. Anything else ends the read or the repair run that asked, and
  /// what a pause throws goes through.
  virtual Result merge(const std::optional<State>& base, const MergeHeads& heads) const = 0;
  /// Whether merge() reads `base`; only then is the walk to the ancestor made. False here.
  virtual bool reads_base() const { return false; }
  /// Whether merge() reads MergeHeads::fork; only then is the walk that tells it made. False here.
  virtual bool reads_fork() const { return false; }
  /// Told once the merge is published here, holding the reconciliation's lock: what the owner
  /// says of it, such as its conflicts, in its own words. Does nothing here.
  virtual void published(const Result& result, const Record& commit) const {
    (void)result;
    (void)commit;
  }
};

/// What an owner gives a mutation attempt. Valid for that attempt.
struct DAGDA_EXPORT MutationContext {
  const Record& parent;             ///< The head the attempt extends.
  const State& parent_state;        ///< `parent` decoded by the owner's codec.
  const HeadFields& parent_fields;  ///< What the codec says of `parent_state`.
  /// Durable before the owner sees it, and the same on every attempt but one: where an attempt finds that this node
  /// was restored from a backup, its number may be another commit's, and the next attempt has a new one.
  Dot dot;
  const std::optional<ExternalIdentity>& identity;  ///< The caller's identity for the mutation, if any.
  /// The node store as it stands, here alone: a tree's, and any other CONTROL object the
  /// head will name.
  const TreeNodeStore& reader;
  /// The node store that writes this attempt's nodes, here alone.
  TreeNodeStore& nodes;
  int64_t now_ns = 0;      ///< The node's wall clock at this attempt, in nanoseconds.
  const TreePause& pause;  ///< Called between steps of a long walk; what it throws goes through.
  /// The node making the attempt. Not `dot.author`: a node's author id is never its node id
  /// (it is a fresh id per author chain), so an owner that records who wrote names this.
  NodeId node{};
  /// What every holder of the space is known to have: the clock each holder's last reported
  /// head covers, the least of them; null when that is not known (a holder unheard, or a head
  /// it reported not held here). A keep-both register space sweeps a tombstone only once this
  /// covers its dot, so nothing is swept during a split or while a member is away.
  const HeadClock* covered = nullptr;
};

/// What a commit brings in, as the owner reads it from its own change (Macha's
/// retain_metadata_publication, service/node_services.cpp:376-449).
struct DAGDA_EXPORT Introduced {
  /// Every DATA object the change refers to afresh, claimed here when held here.
  std::vector<ObjectId> data;
  /// Those of `data` and `control` the change names afresh. A node present must hold each, or the commit is
  /// refused, saying which: it would publish a name for bytes nobody here has. An object named in `data` or
  /// `control` and left out here is claimed where it is held and never missed.
  std::vector<ObjectId> brought;
  /// What the parent already named, of either class, whose holder may be away and which is not looked for.
  std::vector<ObjectId> carried;
  /// CONTROL objects the head names beside its tree's nodes.
  std::vector<ObjectId> control;
};

/// The owner's half of one attempt, called in Macha's order (mgr:1699-1811) and never
/// from two threads at once. An owner's state is opaque here, so everything that edits
/// it is the owner's and everything about the order is Dagda's. Whatever is thrown
/// before the commit is accepted ends the mutation, unless it is HeadsNotReady from
/// the acceptance, which the path retries with the same dot.
class DAGDA_EXPORT Mutation {
 public:
  /// Destroyed through the interface.
  virtual ~Mutation() = default;
  /// The caller's edit, on a working copy of the parent with its merge parents cleared.
  virtual void edit(const MutationContext& context) = 0;
  /// What every change says of where it came from, against the parent. After the
  /// policy is checked, and with the working clock still the parent's.
  virtual void stamp(const MutationContext& context) = 0;
  /// Writes the dot, and the identity when there is one, into the clock and the delta.
  virtual void advance_clock(const MutationContext& context) = 0;
  /// The change applied to the tree through `context.nodes`, and whatever else the
  /// head names written there; then what depends on the tree as it now stands.
  virtual void apply(const MutationContext& context) = 0;
  /// The working copy, cheap to take at any point after edit().
  virtual State state() const = 0;
  /// The exact change, for mutate_delta. Its size decides the frame's body: an empty delta,
  /// or one not smaller than the new record, sends the whole record instead, and the commit
  /// is the same either way. Returning empty is how a mutation says it has no cheaper form.
  virtual Bytes delta() const = 0;
  /// The objects the change brings in, for the commit's claims.
  virtual Introduced introduced(const MutationContext& context) const = 0;
};

/// Makes one attempt's Mutation on the parent's state; called once per attempt.
using MutationFactory = std::function<std::unique_ptr<Mutation>(const State& parent)>;

/// The put number a commit closes: that of a hold no one but the commit has any longer. Asked as each
/// attempt's record is made, under the mutation lock, and waits on nothing. None for a hold still shared,
/// which stays open, and for one nothing was put under.
using PutClosing = std::function<std::optional<PutNumber>()>;

/// What a claim of CONTROL objects on this node came to.
struct DAGDA_EXPORT ControlClaimed {
  /// The claim was recorded for every object that is here.
  bool recorded = false;
  /// Those not here that no node present gave, sorted: nothing was claimed for them.
  std::vector<ObjectId> absent;
};

/// A commit's claims on this node, on the store (H22). Thread-safe.
class DAGDA_EXPORT ClaimBarrier {
 public:
  /// Destroyed through the interface.
  virtual ~ClaimBarrier() = default;
  /// Claims here whichever of `ids` this node holds, and returns the rest sorted.
  virtual std::vector<ObjectId> retain_data_here(const std::vector<ObjectId>& ids, const Dot& dot) = 0;
  /// Claims on a node present; returns, sorted, those no node present holds.
  virtual std::vector<ObjectId> retain_data(const std::vector<ObjectId>& ids, const Dot& dot) = 0;
  /// Claims here, each object not here fetched first from a node present. Says which could not be had.
  virtual ControlClaimed retain_control_here(const std::vector<ObjectId>& ids, const Dot& dot) = 0;
  /// Makes each of these CONTROL objects held here young, durably, and returns, sorted, those not here.
  /// Throws std::runtime_error when one here cannot be. None is missing here.
  virtual std::vector<ObjectId> renew_control_here(const std::vector<ObjectId>& ids) {
    (void)ids;
    return {};
  }
  /// The same for DATA objects; one that cannot be made young is answered as not here. None is missing here.
  virtual std::vector<ObjectId> renew_data_here(const std::vector<ObjectId>& ids) {
    (void)ids;
    return {};
  }
  /// A commit's claims on this node stand: what a claim's waiters wake on. Does nothing here.
  virtual void claimed() {}
  /// Records, durably before it returns, that every other member is owed the claims just made here under
  /// `dot`; `elsewhere` are the DATA objects among them this node does not hold. Called before the commit
  /// is accepted, so an answer never goes out with nothing owed. Names the attempt on the peers, which
  /// ends in retain_on_peers() or leave_to_walk(); zero when nobody is owed. Throws HeadsNotReady, and the
  /// commit is refused, when the record is full. Owes nobody here.
  virtual uint64_t owe_peers(const Dot& dot, const std::vector<ObjectId>& elsewhere) {
    (void)dot;
    (void)elsewhere;
    return 0;
  }
  /// The peers' share of a commit or merge already accepted here, from the replicator, under the ticket
  /// owe_peers() gave. `space` is the one the commit was made in, by which each member judges whether the
  /// claims are still needed. A member on which not every claim was made stays owed. May throw, and then the
  /// caller leaves the ticket to the walk. Does nothing here.
  virtual void retain_on_peers(const SpaceId& space, const Dot& dot, const CommitClaims& claims, uint64_t ticket) {
    (void)space;
    (void)dot;
    (void)claims;
    (void)ticket;
  }
  /// The attempt `ticket` names will not be made: the walk of each member owed makes its claims. Does
  /// nothing here.
  virtual void leave_to_walk(uint64_t ticket) noexcept { (void)ticket; }
};

/// One attempt on the peers that owe_peers() named. Whatever becomes of its holder, it is settled or left
/// to the walk, so a claim owed is never dropped. Not thread-safe.
class DAGDA_EXPORT OwedTicket {
 public:
  /// None.
  OwedTicket() = default;
  /// `ticket`, of `barrier`, which outlives it.
  OwedTicket(ClaimBarrier& barrier, uint64_t ticket) noexcept : _barrier(&barrier), _ticket(ticket) {}
  /// Takes the other's, leaving it none.
  OwedTicket(OwedTicket&& other) noexcept : _barrier(other._barrier), _ticket(std::exchange(other._ticket, 0)) {}
  /// Leaves its own to the walk, and takes the other's.
  OwedTicket& operator=(OwedTicket&& other) noexcept;
  /// Not copyable.
  OwedTicket(const OwedTicket&) = delete;
  /// Not copyable.
  OwedTicket& operator=(const OwedTicket&) = delete;
  /// Leaves it to the walk, unless it was settled.
  ~OwedTicket() { leave(); }
  /// Its number; zero for none.
  uint64_t number() const noexcept { return _ticket; }
  /// The attempt was made: the barrier knows on whom.
  void settled() noexcept { _ticket = 0; }
  /// Leaves it to the walk now.
  void leave() noexcept;

 private:
  ClaimBarrier* _barrier = nullptr;
  uint64_t _ticket = 0;
};

/// One commit's claims, kept for the peers.
struct DAGDA_EXPORT OwedClaims {
  Dot dot;              ///< The commit's dot, the claims' name.
  CommitClaims claims;  ///< What the commit claimed.
  OwedTicket ticket;    ///< The attempt on the peers.
};

/// What the peers are owed, as Status shows it.
struct DAGDA_EXPORT OwedBacklog {
  size_t commits = 0;        ///< Commits whose claims are queued.
  uint64_t claim_bytes = 0;  ///< Those claims' size in bytes.
  uint64_t left = 0;         ///< Commits whose claims were left to the walk past the bound, since start.
};

/// Mutation wall time split into the claims and the local commit; totals and maxima since
/// start. Measured for Status alone.
struct DAGDA_EXPORT MutationTiming {
  uint64_t mutations = 0;           ///< Mutations measured.
  uint64_t retention_ms_total = 0;  ///< Milliseconds spent on claims, in total.
  uint64_t retention_ms_max = 0;    ///< The longest one mutation's claims took.
  uint64_t publish_ms_total = 0;    ///< Milliseconds spent on the local commit, in total.
  uint64_t publish_ms_max = 0;      ///< The longest one local commit took.
  uint64_t remade = 0;              ///< Times a commit was made again, another node's head having passed its parent.
};

/// What the exchange knows of the peers' heads beyond this node's own.
struct DAGDA_EXPORT RemoteKnown {
  uint64_t epoch = 0;       ///< Moves with every notice, and with every move of this node's own heads.
  uint64_t generation = 0;  ///< The highest generation heard of that is news.
  uint64_t heard = 0;       ///< Moves with every word of a peer's heads, and with nothing this node does.
};

/// Where a view's answer came from (contract version 10), for a caller that must not take a
/// local answer for a converged one. SpaceView::short_why says the same for people.
enum class ViewFrom : uint8_t {
  /// A head held here, as it stands: nothing merged and no peer asked for it now (HeadRead::local,
  /// a commit made here, a head a notice named). The default, so a view no path labels never
  /// claims more than it is.
  held,
  converged,  ///< A converged read: the heads held here and those the peers told, merged.
  named,      ///< The head the caller named, read as held here.
  /// A converged read could not merge the heads (the owner's merge could not be made, or a
  /// head could not be read), and this node's own head stands in for it; `short_why` says why.
  /// Every read the same view serves says so, until the view changes.
  own_head_after_failure,
};

/// What a space's reads are at: a head, its state, and the witness that moves when the
/// tree does.
struct DAGDA_EXPORT SpaceView {
  uint64_t generation = 0;  ///< The head's generation.
  /// The witness: moves when the head's tree root does. Zero for a view of a named head.
  uint64_t revision = 0;
  Hash256 hash{};  ///< The head's record hash; with `generation`, its HeadIdentity.
  State state;     ///< The head decoded by the owner's codec.
  /// Empty when the read that gave this view was whole. Otherwise the read's one time point
  /// (survey_call after it began) passed before it was, and this names what it left, each
  /// "<host> (<stage>)": the view is the best head it had by then, this node's own at least,
  /// and nothing is written on it (a mutation refuses it; a claim reads by majority instead).
  std::string short_why;
  /// For a converged read: the agreed members and active peers, by id and in order, that have not
  /// said what they hold, those away among them. Any of them may hold a head this view lacks, so a
  /// read is whole only with this and `short_why` both empty. Unlike `short_why` it stops nothing:
  /// the view is merged and written on as ever, and a member's own head is merged when it is heard.
  /// A cached view stands on whom its read heard; a member away since then is named too. Empty for a
  /// view no peer was asked for (Space::current, and Space::local where this node has a head), for a
  /// read by majority (ComparedView::left_out) and in a node-local space.
  std::vector<NodeId> unheard = {};
  ViewFrom from = ViewFrom::held;  ///< Where the answer came from.
};

/// The views of one space that running operations hold, so what their heads name is kept once the head
/// is replaced. In this node's memory only; a restart ends them. Thread-safe; waits on nothing.
class DAGDA_EXPORT HeldHeads {
 public:
  /// Holds `view`'s head once more.
  void add(const SpaceView& view) DANNAN_EXCLUDES(_mutex);
  /// Ends one hold on `head`.
  void drop(const Hash256& head) noexcept DANNAN_EXCLUDES(_mutex);
  /// The views held whose heads are not among `standing`, in hash order.
  std::vector<SpaceView> replaced(std::span<const HeadIdentity> standing) const DANNAN_EXCLUDES(_mutex);

 private:
  struct Held {
    SpaceView view;
    size_t holds = 0;
  };
  mutable dannan::contract::Mutex _mutex;
  std::map<Hash256, Held> _held DANNAN_GUARDED_BY(_mutex);
};

/// One operation's hold on the head it reads or builds on, until this goes: every object that head names,
/// of both kinds, is kept on this node meanwhile, though the head is replaced. Single owner.
class DAGDA_EXPORT HeadHold {
 public:
  /// Holds `view` in `heads`.
  HeadHold(std::shared_ptr<HeldHeads> heads, SpaceView view) : _heads(std::move(heads)), _view(std::move(view)) { _heads->add(_view); }
  /// Takes the other's hold, leaving it none.
  HeadHold(HeadHold&&) noexcept = default;
  /// Not assignable.
  HeadHold& operator=(HeadHold&&) = delete;
  /// Ends the hold.
  ~HeadHold() {
    if (_heads) _heads->drop(_view.hash);
  }
  /// The view held.
  const SpaceView& view() const noexcept { return _view; }

 private:
  std::shared_ptr<HeldHeads> _heads;
  SpaceView _view;
};

/// What a converged read of the peers' heads stood on, and, when its time point cut it
/// short, what it left (SpaceView::short_why).
struct ConvergedRecord {
  ConvergedRecord() = default;
  /// A whole read's head, or one cut short with what it left.
  ConvergedRecord(Record read, std::string why = {}) : record(std::move(read)), short_why(std::move(why)) {}  // NOLINT(google-explicit-constructor)
  Record record;                                                                                              ///< The head read.
  std::string short_why;                                                                                      ///< Empty: the time point cut nothing.
  std::set<NodeId> heard = {};          ///< The peers that said what they hold: what SpaceView::unheard is told from.
  ViewFrom from = ViewFrom::converged;  ///< Where the head came from (SpaceView::from).
};

/// The cluster's other nodes, as a space names those it has not heard.
struct DAGDA_EXPORT OtherNodes {
  std::vector<NodeId> all;   ///< Every agreed member and active peer but this node, in order.
  std::vector<NodeId> away;  ///< Those of `all` that are not active now, in order.
};

/// A node a read by majority was not compared with, and why.
struct NodeNotCompared {
  std::string host;  ///< The node, as the roster names it; its id when the roster no longer knows it.
  std::string why;   ///< No answer, a refusal, a head that could not be had, or a member that is not active.
};

/// A view, and how many of the nodes a majority is of it was compared with: the cluster's agreed
/// members (Dannan's Nodes::members()), present or not.
struct ComparedView {
  SpaceView view;       ///< The view.
  size_t compared = 1;  ///< The nodes whose every head the view holds, this one included.
  size_t active = 1;    ///< The nodes the majority is of, this one included.
  /// Short of a majority, every node that does not count. Empty with one: the nodes not heard by
  /// then were not waited for, which says nothing against them.
  std::vector<NodeNotCompared> left_out = {};
  /// How many of them make a majority.
  size_t needed() const noexcept { return active / 2 + 1; }
  /// Whether it was compared with a majority: it then holds whatever a majority has confirmed.
  bool by_majority() const noexcept { return compared >= needed(); }
};

/// A move of this node's committed head, as a watch is told of it (the three-systems
/// design, D4): the head before and the head after.
struct DAGDA_EXPORT HeadMoved {
  HeadIdentity before;  ///< The committed head the last notice named as `after`.
  HeadIdentity after;   ///< The committed head now.
  /// Equal when both heads are.
  bool operator==(const HeadMoved&) const = default;
};

/// What a mutation came to.
struct DAGDA_EXPORT CommitOutcome {
  /// What became of it.
  enum class Kind : uint8_t {
    committed,  ///< A new head was committed.
    covered,    ///< An earlier attempt's dot, or the identity, is already in the head; nothing was committed.
    unchanged   ///< The payload equalled the parent's (Macha's branch, unreachable while the clock is in the payload, R1).
  };
  Kind kind = Kind::committed;                         ///< What became of it.
  Record record;                                       ///< The head committed, or for `covered` the head that holds it.
  std::optional<Dot> dot;                              ///< The mutation's dot; none when the identity was covered before an attempt made one.
  HistoryEntry::Body body = HistoryEntry::Body::full;  ///< Whether the frame carried the delta or the whole record.
  size_t attempts = 0;                                 ///< Attempts made, the last included.
  CommitClaims claims;                                 ///< What the commit claimed.
  /// The nodes seen to hold the head, this one included. It answers as soon as `needed` hold it, so
  /// it is not a count of all that do. 1 where the space asks no majority: the peers get it after.
  size_t held = 0;
  size_t needed = 0;   ///< The nodes that had to hold it: a majority of `members` with SpaceSpec::majority, else 1.
  size_t members = 0;  ///< The cluster's agreed members when it was confirmed, those away included.
  /// For a commit made on a read of the peers' heads, as the first here is, which may found the
  /// space: the members that read had not heard (SpaceView::unheard). Empty for one that asked nobody.
  std::vector<NodeId> unheard = {};
};

/// The heads as this node holds them, as evidence.
struct DAGDA_EXPORT HeadsReport {
  std::vector<Acceptance> certificates;  ///< Every accepted head's certificate.
  std::vector<HeadIdentity> usable;      ///< The accepted heads not set aside.
  HeadIdentity preferred;                ///< This node's committed head.
  uint64_t set_aside_generation = 0;     ///< The highest generation among heads set aside, zero when none.
  bool recovery_required = false;        ///< The replica carries the recovery marker: reads and commits recover from the peers first.
};

/// What an owner names at open(). `codec` and `merge` are the owner's; so are the
/// magics, the tree's shape (none: a space with no tree) and the rest.
struct DAGDA_EXPORT SpaceSpec {
  std::string name;                       ///< The space's name; its id is made from it and the domain.
  std::shared_ptr<const Codec> codec;     ///< The owner's codec; required.
  std::shared_ptr<const Merge> merge;     ///< The owner's merge; none leaves several heads standing.
  Policy policy;                          ///< Where the heads are kept.
  ReplicaMagics magics;                   ///< The magics of the replica's files.
  Magic seed_magic{};                     ///< The cache seed's magic.
  std::shared_ptr<const TreeShape> tree;  ///< The tree's shape; none for a space with no tree.
  /// A founder holds genesis as an accepted head; a joiner never does.
  bool accept_pristine_genesis_authority = true;
  /// The bound in bytes on the replica's cache of materialized (decoded) heads.
  uint64_t materialization_cache_limit_bytes = 128ULL * 1024 * 1024;
  /// A policy commit is the owner's call, carrying no dot (R2). Told each head a commit
  /// or a read is about to stand on: its state with the policy changed and its merge
  /// parents cleared, or nothing. May throw, ending what asked. None: never.
  std::function<std::optional<State>(const State&)> reconfigure;
  /// Told of the committed head when the space opens, and of every head as it becomes the one
  /// reads are at. Must not throw.
  std::function<void(const State&)> on_head;
  /// The owner's counters for Status, each published as "heads.<space>.<name>". Called from the
  /// node's status loop; waits on nothing. None: the owner reports nothing.
  std::function<std::vector<std::pair<std::string, uint64_t>>()> status;
  /// Judges a head a peer offers before it is accepted here (D6's HLC admission): nothing to
  /// admit it, or why not. Called where a peer's head enters (its push, the survey's import),
  /// never in the merge and never for this node's own commits; a refused head stays out of
  /// the head set and is offered again later. None: every head is admitted.
  std::function<std::optional<std::string>(const State& offered, const NodeId& peer)> admit;
  /// True when this node holds `head`: a usable head, or an ancestor of one.
  using HeldHead = std::function<bool(const Hash256& head)>;
  /// Judges a peer's head that rewrites history (a restamp) against what this node holds:
  /// nothing to admit it, or why not. Called beside `admit`, where it is, only for a head this
  /// node does not hold already; `held` answers from this node's head set. None: nothing is
  /// judged so.
  std::function<std::optional<std::string>(const State& offered, const NodeId& peer, const HeldHead& held)> admit_rewrite;
  /// Generation 2 from nothing, on the deterministic founder: the state the owner was
  /// configured with, its tree written through `nodes`. A function of that alone, so
  /// founders configured alike build one commit. None: this node forms no space.
  std::function<State(TreeNodeStore& nodes)> founding;
  /// This space's messages carry no space id, and an unaddressed message is this space's:
  /// the one space an owner's peers already speak to. At most one on a node.
  bool unaddressed = false;
  /// The advert of the generation, under a name of the owner's. Empty: Dagda's own, named
  /// by the space's id.
  std::string generation_advert;
  /// The advert of the write copies, under a name of the owner's. Empty: Dagda's own, named
  /// by the space's id.
  std::string write_copies_advert;
  /// A commit here is acknowledged only once a majority of the active nodes hold it (the
  /// maintainer, 2026-11-29: "Majority, opt-in"). mutate() then offers the new head to every
  /// active peer at once, each offer bounded by ExchangeOptions::majority_offer_call, until a
  /// majority, this node counted, store and accept it, and throws CommitNotReplicated if they
  /// do not; the commit stands here all the same, owed to the rest.
  /// Off: a commit is acknowledged once this node holds it, the further copies best effort.
  /// For a record that must outlive the node that wrote it: a lease, a ref a client was told is
  /// pushed.
  ///
  /// The majority, a commit's and a read's (Space::converged_by_majority), is of the cluster's
  /// agreed members (Dannan's Nodes::members()), never of the nodes active just then (leases, the
  /// maintainer, 2026-12-21; every space, 2026-12-24). A member that is down or cut off still
  /// counts, so of two sides of a split at most one has a majority, however long the split lasts,
  /// and no answer claims more nodes than hold the commit. With half or more of the members away
  /// nobody has one: a commit then stands on its node, short of its majority, until they are back
  /// or an operator retires those gone for good (Nodes::retire()). Only a member's holding counts.
  /// A cluster of one member is its own majority; two members need both.
  bool majority = false;
  /// A tombstone here is swept only once every holder of the space has its dot
  /// (SpaceServices::held_by_all, MutationContext::covered): a keep-both register space with a
  /// tombstone window sets it, so a put on a side that never saw a remove is not left alone.
  bool sweep_after_holders = false;
  /// The owner's build says all that every value references, so a mutation of it may record so in
  /// the head (HeadFields::values_say_references). Setting this changes nothing by itself. Without
  /// it no head that records it is stood on here: not turned on, founded, taken from a peer or
  /// opened, each refused naming this option. Set it on every node of the space before one of
  /// them turns the flag on: a node without it takes no head from then on.
  /// Declaring is also what makes repair complete. In a tree space not declared, repair brings the tree nodes and the
  /// CONTROL objects the codec reports; one a value names and the codec does not report is not found by it, and a
  /// node that lacks it goes on lacking it until something reads it or its author sends it.
  bool values_say_references = false;
};

/// How the offer of a commit to the cluster's agreed members came out (SpaceServices::confirm).
struct DAGDA_EXPORT MajorityOffer {
  size_t held = 1;     ///< The members seen to hold it, this node included.
  size_t members = 1;  ///< The cluster's agreed members, those away included.
  /// Short of a majority, the other members by id and in order: those nothing was sent to, not being
  /// active in this node's roster, and those that did not confirm in time that they hold it, which
  /// may hold it all the same. Both empty with a majority, which does not wait for the rest.
  std::vector<NodeId> not_offered = {};
  std::vector<NodeId> unconfirmed = {};  ///< See `not_offered`.
  /// How many of the members make a majority.
  size_t needed() const noexcept { return members / 2 + 1; }
};

/// A commit that stands on this node but did not reach the majority its space asks for
/// (SpaceSpec::majority, Space::confirm_majority): it is not lost, and the replicator still
/// owes it to the peers, but it may not yet outlive this node. Asking again confirms it.
class DAGDA_EXPORT CommitNotReplicated final : public std::runtime_error {
 public:
  /// Says how the offer came out.
  CommitNotReplicated(const std::string& why, MajorityOffer offer) : std::runtime_error(why), _offer(std::move(offer)) {}
  /// The nodes that held it, this one included.
  size_t held() const noexcept { return _offer.held; }
  /// The nodes a majority needed.
  size_t needed() const noexcept { return _offer.needed(); }
  /// The cluster's agreed members the majority was of, those away included.
  size_t members() const noexcept { return _offer.members; }
  /// The members it was not offered to, not being active in this node's roster (MajorityOffer::not_offered).
  const std::vector<NodeId>& not_offered() const noexcept { return _offer.not_offered; }
  /// The members it was offered to that did not confirm in time that they hold it.
  const std::vector<NodeId>& unconfirmed() const noexcept { return _offer.unconfirmed; }
  /// The commit that stands here, for a mutation's; none when confirm_majority() was asked
  /// outright.
  const std::optional<CommitOutcome>& outcome() const noexcept { return _outcome; }

 private:
  friend class Space;
  MajorityOffer _offer;
  std::optional<CommitOutcome> _outcome;
};

/// The head a read stood on, and how many of the nodes a majority is of it covers.
struct ComparedHead {
  Record record;                               ///< The head.
  size_t compared = 1;                         ///< The nodes whose every head it holds in its history, this one included.
  size_t active = 1;                           ///< As ComparedView::active.
  std::vector<NodeNotCompared> left_out = {};  ///< As ComparedView::left_out.
};

/// What a space runs on. The node fills this; a test may hold any part.
struct DAGDA_EXPORT SpaceServices {
  NodeId self{};  ///< This node's id.
  /// Makes the node store a commit writes its tree nodes through.
  std::function<std::unique_ptr<TreeNodeStore>()> commit_nodes;
  /// Makes the node store a read reads through, asking a peer for a node not held here.
  std::function<std::unique_ptr<TreeNodeStore>()> read_nodes;
  /// As read_nodes, where what is `left` is asked before each fetch and ends it: no node is asked
  /// for once it is zero. None: read_nodes serves, for a space whose nodes come from no peer.
  std::function<std::unique_ptr<TreeNodeStore>(std::function<std::chrono::milliseconds()> left)> read_nodes_within;
  ClaimBarrier* claims = nullptr;  ///< A commit's claims; none claims nothing.
  /// Required: the wall clock a commit is stamped by; outlives the space.
  const dannan::contract::WallClock* wall = nullptr;
  /// Checks a call's work context against what it declares it waits on; none checks nothing.
  dannan::sched::WaitGuard* guard = nullptr;
  /// The cache seed. None: nothing kept in the cache.
  CacheSeed* seed = nullptr;
  SpaceId space{};  ///< The space's id.
  /// Moves when the membership does. A head set aside is retried when it has (R6, R8).
  std::function<uint64_t()> membership_stamp;
  /// What a read or a mutation with no usable head stands on: the exchange's survey, its
  /// import, its founding and its fold of what they find, all by one time point; a read that
  /// left something by it says what. That time point is `by` when it is sooner than the read's
  /// own (a commit's deadline); the epoch is none. None: this node's own head.
  std::function<ConvergedRecord(dannan::contract::TimePoint by)> converge;
  /// Who else there is, for SpaceView::unheard. None: a view names nobody.
  std::function<OtherNodes()> others;
  /// A commit was accepted here, and whether the head set and the committed record moved,
  /// for the exchange's adverts and notices. HeadsNotReady from here is an acceptance
  /// interrupted, which the mutation path retries with the same dot; nothing at Macha's
  /// 9a08846 raises one on this path (the plan's D13).
  std::function<void(const Acceptance&, bool heads_changed, const Record& committed)> accepted;
  /// A commit is owed; the replicator wakes.
  std::function<void()> owed_changed;
  /// A policy commit reaches the active set through this (R2). None: this node alone.
  std::function<void(const Record&)> publish_policy;
  /// How long a decoded view is reused with nothing heard, on the replica's clock (H31).
  /// None of this and of `remote`: only this node's commits make a view stale.
  std::optional<std::chrono::milliseconds> view_ttl;
  /// What `view_ttl` is measured by; none: the replica's clock.
  const dannan::contract::TimeSource* view_time = nullptr;
  /// What the peers are known to hold; a newer generation or epoch makes a view stale.
  std::function<RemoteKnown()> remote;
  /// Why this node may not write the space now, as every replica that counts checks its
  /// writer before storing (H29). None: it may.
  std::function<std::optional<std::string>()> scope_refusal;
  /// What every holder of the space is known to have (CaughtUpTracker::held_by_all), for a space
  /// that sets SpaceSpec::sweep_after_holders; none when not known. None of this: this node is
  /// the only holder.
  std::function<std::optional<HeadClock>()> held_by_all;
  /// Offers `record`, accepted here, to the active peers until a majority of the cluster's agreed
  /// members, this node counted, hold it, and answers how that came out. None: this node alone,
  /// one of one.
  std::function<MajorityOffer(const Record& record)> confirm;
  /// The cluster's agreed members, this node counted, waiting on nothing. None: one.
  std::function<size_t()> members;
  /// What `converge` answers, read from the peers now, and how many of the nodes a majority is of it
  /// was compared with, asking nothing past the time point given. None: this node alone, one of one.
  std::function<ComparedHead(dannan::contract::TimePoint by)> compare;
};

/// One head space on this node: Macha's MetadataManager at 9a08846 as far as one node
/// goes, over an owner's Codec, with no owner's type here. Everything to do with a peer is
/// the Exchange's, through SpaceServices, the fold of several heads among it. Macha has one
/// every-node space.
///
/// Every operation is thread-safe. Lock order: _mutation_mutex, then _own_mutex, then the
/// replica's, then _view_mutex or _owed_mutex. A mutation holds _mutation_mutex across its local
/// commit: its device writes, its claims and any fetch a tree's read makes.
///
/// Each call that takes a dannan::sched::WorkContext is the same call, with the wait guard
/// checking that context against the waits the call declares.
class DAGDA_EXPORT Space {
 public:
  /// Every operation is thread-safe.
  static constexpr dannan::sched::ThreadSafety safety = dannan::sched::ThreadSafety::thread_safe;

  /// Replays locally and fetches a tree node it lacks. Throws, naming the file, when
  /// the primary state fails and there is no valid seed.
  static constexpr dannan::sched::Waits open_waits = Replica::open_waits;
  /// The newest decoded state this node holds, or nothing before the first. Never reads.
  static constexpr dannan::sched::Waits current_waits = dannan::sched::Waits::none;
  /// This node's own head: every commit it has made or accepted, with no peer asked.
  /// Reads the state device once after the head set moves.
  static constexpr dannan::sched::Waits local_waits = dannan::sched::local_waits;
  /// The state at the newest generation known: the cache when current, else as
  /// `converge` says. That can be a merge, and a merge's claims check DATA presence.
  static constexpr dannan::sched::Waits converged_waits = dannan::sched::local_waits | dannan::sched::Waits::data_device | dannan::sched::Waits::network;
  /// A commit on this node. Claims check DATA presence and may ask a peer.
  static constexpr dannan::sched::Waits mutate_waits = dannan::sched::local_waits | dannan::sched::Waits::data_device | dannan::sched::Waits::network;
  /// A page of a view's tree. Nodes this node lacks are fetched from peers.
  static constexpr dannan::sched::Waits entries_waits = dannan::sched::local_waits | dannan::sched::Waits::network;
  /// heads(): the replica's locks.
  static constexpr dannan::sched::Waits heads_waits = dannan::sched::Waits::locks;
  /// current_generation() and current_revision(): nothing.
  static constexpr dannan::sched::Waits generation_waits = dannan::sched::Waits::none;

  /// A claim barrier's refusal of DATA, in Macha's words: it names the floor that failed, then the objects.
  static constexpr std::string_view data_unheld_refusal = "DATA object is held by no node present before metadata publication";
  /// A claim barrier's refusal of a commit that brings a CONTROL object no node present gave; the objects follow.
  static constexpr std::string_view control_unheld_refusal = "CONTROL object could not be had from any node present before metadata publication";
  /// A claim barrier's refusal of CONTROL, in Macha's words: it names the floor that failed.
  static constexpr std::string_view control_unclaimed_refusal = "CONTROL retention claim could not be recorded on this node";
  /// A commit's refusal when what the other members are owed cannot be recorded: the record is full.
  static constexpr std::string_view owed_full_refusal = "the record of claims owed to other members is full";
  /// The bound on owed claims in bytes; past it the oldest commits' claims are left to the walk.
  static constexpr uint64_t owed_claim_bytes_max = 32ULL * 1024 * 1024;
  /// Attempts a mutation makes by default before HeadsNotReady.
  static constexpr size_t default_retries = 8;
  /// Times one mutation is made again because another node's head passed its parent, before
  /// HeadsNotReady. Apart from the attempts, as nothing failed.
  static constexpr size_t remakes_max = 32;

  /// Opens the replica and replays it. Throws what Replica throws, and
  /// std::invalid_argument for what `spec` cannot be: a policy refused (policy_refusal),
  /// no codec, or `services` without its node stores.
  Space(SpaceSpec spec, ReplicaOptions replica, SpaceServices services);
  /// Not copyable.
  Space(const Space&) = delete;
  /// Not copyable.
  Space& operator=(const Space&) = delete;
  /// Closes every watch: a notice still queued is dropped. Waits as unwatch() does.
  ~Space();

  /// The space's name. Waits on nothing.
  const std::string& name() const noexcept { return _spec.name; }
  /// Where the space's heads are kept. Waits on nothing.
  const Policy& policy() const noexcept { return _spec.policy; }
  /// What the exchange folds several heads with. None: they stand until a commit's clock
  /// covers them, and a read falls back to this node's own.
  const std::shared_ptr<const Merge>& merge() const noexcept { return _spec.merge; }
  /// The owner's codec. Waits on nothing.
  const std::shared_ptr<const Codec>& codec() const noexcept { return _spec.codec; }
  /// The node's replica of this space, for its exchange and for tests.
  Replica& replica() noexcept { return *_replica; }
  /// The spec the space was opened with. Waits on nothing.
  const SpaceSpec& spec() const noexcept { return _spec; }
  /// Takes a certificate for a commit this node stores, moving the seed and telling the
  /// exchange what moved: what a peer's acceptance and this node's own go through. False
  /// when the replica would not hold it. `behind_by_clock` says the commit was let go on the
  /// clocks alone, so this node does not vouch for it. Waits as Replica::accept_commit does.
  bool accept(const Acceptance& acceptance, bool* behind_by_clock = nullptr);

  /// The newest decoded view this node holds, or nothing before the first. current_waits.
  std::optional<SpaceView> current() const DANNAN_EXCLUDES(_view_mutex);
  /// How long since current()'s view was last taken, from a read or a commit, on the node's clock;
  /// nothing before the first. current_waits.
  std::optional<std::chrono::milliseconds> view_age() const DANNAN_EXCLUDES(_view_mutex);
  /// current(), checked against `work`.
  std::optional<SpaceView> current(const dannan::sched::WorkContext& work) const DANNAN_EXCLUDES(_view_mutex);
  /// Moves the current view to `at`, a head held here, when the view is behind it: a caught-up
  /// answer of true is followed by a read at none that sees what it covered (the maintainer,
  /// 2026-12-02). Nothing when the view is at or past it, when `at` is not held here, or when it is
  /// the genesis record, which says nothing of what the members hold: a read of a space not founded
  /// yet still asks them. Calls
  /// the owner's SpaceSpec::on_head as any read that moves the view does. Asks no peer.
  void follow(const HeadIdentity& at) DANNAN_EXCLUDES(_view_mutex);
  /// This node's own head, with no peer asked; with several heads, the one carrying the
  /// most of this node's own commits (own_head). Falls back to converged() while the replica
  /// recovers or holds nothing past genesis. local_waits.
  ///
  /// It never goes back: a commit it has shown is in every later answer, whatever heads other
  /// nodes send and whatever is committed here. That holds for the life of this object, not over
  /// a restart, and not past a head set aside, a recovery, or a head that can no longer be
  /// rebuilt here. converged() makes no such promise.
  SpaceView local() DANNAN_EXCLUDES(_view_mutex);
  /// local(), checked against `work`.
  SpaceView local(const dannan::sched::WorkContext& work) DANNAN_EXCLUDES(_view_mutex);
  /// The view at the newest generation known: the cached view while it is current, else
  /// what `converge` stands on, else this node's own head. Throws what that read throws when
  /// no head serves. converged_waits.
  SpaceView converged() DANNAN_EXCLUDES(_view_mutex);
  /// converged(), checked against `work`.
  SpaceView converged(const dannan::sched::WorkContext& work) DANNAN_EXCLUDES(_view_mutex);
  /// The view read from the peers now, whatever is cached, and how many of the cluster's agreed
  /// members it was compared with: one counts when it answered with its heads and the view holds each in
  /// its history, so not when it did not answer, has not opened the space, or holds a head that
  /// could not be had or folded here. It answers as soon as a majority counts, so `compared` is
  /// then not a count of all that agree. A peer whose head moves meanwhile still counts: the head
  /// it answered with is in the view, and what it made after is as any commit made after the read.
  /// With a majority (ComparedView::by_majority) the view holds
  /// every commit confirm_majority() has acknowledged among the nodes counted now, but one
  /// confirmed by a peer since put back from an older copy. Short of one it is still the best
  /// view to be had. Nothing it asks of a peer waits past `by`, on the node's clock: a peer that
  /// has not answered by then is left out, "no answer by the deadline". Throws what converged()
  /// throws when no head serves. converged_waits.
  ComparedView converged_by_majority(dannan::contract::TimePoint by) DANNAN_EXCLUDES(_view_mutex);
  /// current()'s generation, without taking the view. generation_waits.
  uint64_t current_generation() const noexcept { return _available_generation.load(std::memory_order_acquire); }
  /// current()'s witness, without taking the view. generation_waits.
  uint64_t current_revision() const noexcept { return _available_revision.load(std::memory_order_acquire); }
  /// The heads as this node holds them. heads_waits.
  HeadsReport heads() const;
  /// What the codec says of the view's state. Waits on nothing.
  HeadFields fields(const SpaceView& view) const { return _spec.codec->head_fields(view.state); }
  /// The view of a head this node holds, a notice's before or after; its revision is zero.
  /// Throws HeadsNotReady for one it does not hold. Waits on what materializing it reads.
  SpaceView view_of(const HeadIdentity& head) const;
  /// Why a read of this space's tree at heads failed, and whether to read again at the head as it is now.
  struct ReadFailure {
    std::string why;          ///< What failed; ends by saying to read again where that is the answer.
    bool read_again = false;  ///< A head read was replaced here, so what it named may be gone.
  };
  /// What `error`, thrown by a read at `read`, comes to. It is `read_again` only where a node of a tree or a head
  /// itself could not be had, and one of `read` was replaced: it stands here no longer and is no newer than this
  /// node's committed head. A miss under a head that stands is a loss, and one ahead of this node has yet to come.
  /// Waits on nothing.
  ReadFailure read_failure(std::span<const HeadIdentity> read, const std::exception& error) const;
  /// A node store to read this space's tree through, as its own reads do: a node not yet
  /// here is asked of a peer, so a read through it waits as entries_waits.
  std::unique_ptr<TreeNodeStore> reader() const { return _services.read_nodes(); }
  /// Holds the head `view` is of until the answer goes: a reader's, or a writer's that builds on it. None
  /// where that head stands here no longer, as what it names may be going: read again. Waits on nothing.
  std::optional<HeadHold> hold(const SpaceView& view) const;
  /// The number a hold's puts are claimed under, open until the answer goes (Replica::open_put), past all
  /// that this node's usable heads show of its author. Waits on the state device.
  std::unique_ptr<OpenPut> open_put();
  /// The views held whose heads are not among `standing`: read `standing` first, so a head replaced
  /// meanwhile is in one or the other.
  std::vector<SpaceView> held_beside(std::span<const HeadIdentity> standing) const { return _held->replaced(standing); }
  /// What a sweep keeps of this space: its usable heads, and the views held whose heads no longer stand.
  struct Kept {
    std::vector<HeadIdentity> heads;  ///< The usable heads.
    std::vector<SpaceView> held;      ///< Those held beside them.
  };
  /// Both as they stood at one moment. A merge published between a look at the heads and one at what is held
  /// would be in neither, so the heads are read on either side until they agree. None when they moved at every
  /// look, of which there are a few: nothing may be released on it. Waits on nothing.
  std::optional<Kept> kept() const;
  /// The owner's judgement of the head `hash` a peer offers (SpaceSpec::admit): nothing to
  /// admit it, or why not; and Dagda's own (declaration_refusal), which stands before it. A head
  /// whose state cannot be had here is left to acceptance, which refuses it. Waits on what materializing it reads.
  std::optional<std::string> admit(const Hash256& hash, const NodeId& peer) const;
  /// Why this node may not stand on a head with these fields: the head records that its values
  /// say their references and the space was opened without SpaceSpec::values_say_references.
  /// Nothing when it may. Waits on nothing.
  std::optional<std::string> declaration_refusal(const HeadFields& fields) const;
  /// Throws std::runtime_error, never retried, unless a commit may lead from `before` (none: a
  /// founding) to `after`: HeadFields::values_say_references is not turned off; it is on only
  /// where the space was opened with it; turned on, every value of the tree says all it
  /// references; on already, every value this commit wrote does. The refusal names the first key
  /// at fault. Reads the whole tree when it is turned on, else only where the trees differ.
  void check_declaration(const HeadFields* before, const HeadFields& after, const TreeNodeStore& nodes, const TreePause& pause = {}) const;
  /// Brings here every tree node the head `hash` introduced over its parent (the whole tree
  /// when the parent is not held), each asked of a peer through reader() when not held: a node
  /// takes a peer's acceptance only holding them, so a head a majority accepted has its tree on
  /// that majority (finding 1d, 2026-12-03). True when held, and for a space with no tree; false
  /// when the head is not held here or a node could not be had. Waits as entries_waits.
  bool hold_introduced(const Hash256& hash) const;
  /// Brings here every tree node the head `hash` has and this node's own head has not, whatever
  /// commits lie between them, each asked of a peer within what is `left` when not held: a node
  /// takes a head for its own only holding its tree, since the commit's author may be the one node
  /// that has it, and gone for good it would leave a space no write can be made in. True when held,
  /// for a head this node's heads already carry, for a space with no tree, and for a node with no
  /// head past genesis, which has nothing to keep and would fetch the whole tree before its first
  /// read. False when a node could not be had; those that were stay, so a later call goes on from
  /// them. Calls `pause` between steps; what it throws goes through. `introduced_held`: the caller has
  /// just had true of hold_introduced() for `hash`, so a head made on this node's own needs nothing more.
  /// Waits as entries_waits.
  bool hold_beyond_own(const Hash256& hash, const std::function<std::chrono::milliseconds()>& left, const TreePause& pause = {},
                       bool introduced_held = false) const;
  /// Whether `view` holds the commit `dot` names (CommitOutcome::dot). The shared view moves
  /// forward by generation, not by cause: with several heads, current() and converged() can
  /// stand on a head that lacks a commit this node has already made, until a fold carries
  /// it; local() always holds this node's own. A view that does not cover a commit lags it
  /// and says nothing of what became of it. No dot is covered by nothing. Waits on nothing.
  bool covers(const SpaceView& view, const Dot& dot) const { return clock_covers(fields(view).clock, dot); }

  /// A commit of `mutation` on this node, retried up to `retries` attempts with one dot.
  /// The caller supplies the exact change (Mutation::delta), and this is the only way a
  /// commit carries one it did not diff. Applied only if the identity, when given, has
  /// not yet been reached. It stands on what local() has shown: when another node's head passes
  /// its parent while it is made, it is made again on that head, which spends no attempt. Throws
  /// HeadsNotReady for a floor that failed, retries spent, or a parent passed more than
  /// remakes_max times or once `work`'s deadline has gone, nothing being committed then;
  /// std::logic_error on a head with no tree in a space that has one, and
  /// std::invalid_argument for an identity of sequence zero. Everything a pause throws
  /// goes through, as does whatever the mutation throws. The head it makes says closed what `closing`
  /// answers, beside every put of this node's whose hold has ended. mutate_waits.
  CommitOutcome mutate_delta(const MutationFactory& mutation, size_t retries = default_retries, std::optional<ExternalIdentity> identity = {},
                             const TreePause& pause = {}, const PutClosing& closing = {}) DANNAN_EXCLUDES(_view_mutex, _owed_mutex);
  /// mutate_delta(), checked against `work`.
  CommitOutcome mutate_delta(const dannan::sched::WorkContext& work, const MutationFactory& mutation, size_t retries = default_retries,
                             std::optional<ExternalIdentity> identity = {}, const TreePause& pause = {}, const PutClosing& closing = {})
      DANNAN_EXCLUDES(_view_mutex, _owed_mutex);
  /// The same path, with the delta the codec's encode_delta makes of the two states;
  /// none when it can say no such thing, and then the frame is whole.
  CommitOutcome mutate(const MutationFactory& mutation, size_t retries = default_retries, std::optional<ExternalIdentity> identity = {},
                       const TreePause& pause = {}, const PutClosing& closing = {}) DANNAN_EXCLUDES(_view_mutex, _owed_mutex);
  /// mutate(), checked against `work`.
  CommitOutcome mutate(const dannan::sched::WorkContext& work, const MutationFactory& mutation, size_t retries = default_retries,
                       std::optional<ExternalIdentity> identity = {}, const TreePause& pause = {}, const PutClosing& closing = {})
      DANNAN_EXCLUDES(_view_mutex, _owed_mutex);

  /// Acknowledges `record`, a head accepted here, only once a majority of the cluster's agreed
  /// members, this one counted, hold it: offers it to the active peers among them until they do, and
  /// answers how many held it. What a space with SpaceSpec::majority does after every
  /// commit, and what any owner may ask of one commit of its own. Throws
  /// CommitNotReplicated, saying how many held it of how many were needed, when the peers
  /// present cannot make a majority; the record stands here regardless, owed to the rest.
  /// Waits on the network, each peer's call bounded by the exchange's call deadline.
  size_t confirm_majority(const Record& record);
  /// The same for this node's committed head: what a caller whose mutation changed nothing
  /// confirms, the head that already holds its change.
  size_t confirm_majority();

  /// Of several heads, the one carrying the most of what this node authored: by its
  /// current author id first, then each earlier one. On a tie the head local() last showed or a
  /// commit last stood on, else one that covers it, else the lower hash (R4).
  Record own_head(const std::vector<Record>& heads) const DANNAN_EXCLUDES(_view_mutex);
  /// Sets `head` aside until the membership changes, for the reconciler.
  /// False when it is the only head not set aside, as a node always keeps one.
  bool set_aside(const Record& head, std::string_view reason);
  /// Accepted heads, without those set aside. Reads can write (R6): a set-aside whose
  /// membership has moved is cleared here.
  std::vector<Record> usable_heads() const;
  /// Which those are, in hash order, without reading any: what tells a caller that the set
  /// has changed. Clears a set-aside as usable_heads() does.
  std::vector<HeadIdentity> usable_head_identities() const;

  /// Owes the peers `claims`, a merge's, beside whatever head is owed already. Waits on nothing.
  void owe_claims(OwedClaims claims) DANNAN_EXCLUDES(_owed_mutex);
  /// Takes the claims owed, each commit's, oldest first, leaving none. Past the bound the oldest
  /// were left to the walk of the members owed.
  std::deque<OwedClaims> take_owed_claims() DANNAN_EXCLUDES(_owed_mutex);
  /// Takes the newest head owed, whose history carries the rest, leaving none; none when none is.
  std::optional<Record> take_owed_head() DANNAN_EXCLUDES(_owed_mutex);
  /// Whether a head is owed.
  bool head_owed() const DANNAN_EXCLUDES(_owed_mutex);
  /// Whether the view at `hash` was short of the converged answer only because a head stands
  /// aside after a failed merge, and not also because a read of the peers failed or was cut
  /// short. False when the view is no longer at `hash`. Waits on nothing; thread safe.
  bool set_aside_only(const Hash256& hash) const DANNAN_EXCLUDES(_view_mutex);
  /// Commits whose claims are owed, and one more while a head is owed.
  size_t owed_commits() const DANNAN_EXCLUDES(_owed_mutex);
  /// What the peers are owed, for Status.
  OwedBacklog owed_backlog() const DANNAN_EXCLUDES(_owed_mutex);
  /// Mutation timing since start, for Status. Waits on nothing.
  MutationTiming mutation_timing() const noexcept;
  /// Heads set aside as this node last looked. Waits on nothing.
  uint64_t set_aside_count() const noexcept { return _set_aside_count.load(std::memory_order_relaxed); }
  /// Converged reads cut short by their time point since start (SpaceView::short_why), for
  /// Status. Waits on nothing.
  uint64_t converged_short() const noexcept { return _converged_short.load(std::memory_order_relaxed); }
  /// What the last of those left; empty before any. Waits on nothing but the view lock.
  std::string converged_short_last() const DANNAN_EXCLUDES(_view_mutex);

  /// Walks a view's tree a page at a time, Macha's entries(): a page of `view` after
  /// `from`, in key order, one budget operation per entry. A view with no tree has
  /// nothing in it.
  template <class Value>
  dannan::sched::Page<typename Tree<Value>::Item, std::string> entries(const Tree<Value>& tree, const SpaceView& view, dannan::sched::Cursor<std::string> from,
                                                                       dannan::sched::Budget& budget) const {
    const auto root = _spec.codec->head_fields(view.state).root;
    if (!root) {
      dannan::sched::Page<typename Tree<Value>::Item, std::string> page;
      page.stopped = dannan::sched::Stop::end;
      return page;
    }
    const auto reader = _services.read_nodes();
    return tree.entries(*root, reader.get(), from, budget, *_time);
  }
  /// entries(), checked against `work` as entries_waits.
  template <class Value>
  dannan::sched::Page<typename Tree<Value>::Item, std::string> entries(const dannan::sched::WorkContext& work, const Tree<Value>& tree, const SpaceView& view,
                                                                       dannan::sched::Cursor<std::string> from, dannan::sched::Budget& budget) const {
    enter(work, entries_waits, "heads::Space::entries");
    return entries(tree, view, from, budget);
  }

  /// The change notice (D4). `notice` is posted to `executor`, never called inline, each
  /// time this node's committed head moves: a commit here, or one taken from a peer. The
  /// notices are delivered one at a time and in the order of the moves, each one's `before`
  /// the last one's `after`, whichever threads told of the moves and on any executor. The
  /// executor must outlive the watch. Waits on nothing. Returns the token unwatch() takes.
  uint64_t watch(boost::asio::any_io_executor executor, std::function<void(HeadMoved)> notice) DANNAN_EXCLUDES(_watch_mutex);
  /// Once it returns, nothing more is delivered for the token: a notice already posted and
  /// not yet run is dropped. Never call unwatch while holding a lock the watch's notice
  /// takes. Waits as locks: for the token's notice running on another thread, never for one
  /// it is called from. An unknown token is nothing to withdraw.
  void unwatch(uint64_t token) DANNAN_EXCLUDES(_watch_mutex);
  /// How many watches stand, for tests and Status. Waits on nothing.
  size_t watches() const DANNAN_EXCLUDES(_watch_mutex);
  /// What one upkeep_node_local() pass did.
  struct Upkeep {
    bool truncated = false;  ///< History was re-rooted, holding fewer records than before.
    bool collected = false;  ///< `collect` was handed the reached nodes.
    uint64_t reached = 0;    ///< Tree nodes the heads reach, as handed to `collect`.
  };
  /// A node-local space's upkeep (D3), what the exchange's truncation and the store's
  /// collector do for a shared one. Under the mutation lock, so no commit writes a node
  /// meanwhile: history is re-rooted at the one head once it stands, and then, when
  /// history holds nothing but the heads, `collect` is handed every tree node they reach,
  /// which is all the space still needs. Throws std::logic_error on a space that is not
  /// node-local. Waits on the state device.
  Upkeep upkeep_node_local(const std::function<void(const std::set<ObjectId>&)>& collect) DANNAN_EXCLUDES(_view_mutex, _owed_mutex);

  /// Tells the watches if the committed head moved since they were last told. accept()
  /// calls it; so does any path that moves the head without it (an imported history that
  /// prunes an accepted head). Waits on nothing but the replica's memory.
  void notice_if_moved() DANNAN_EXCLUDES(_watch_mutex);

  /// The keys whose entries differ between two heads this node holds, in key order, one
  /// budget operation per key, after `from`. Only where the two trees differ is read
  /// (Tree::diff), so the cost follows the change, not the tree; each page reads that
  /// difference again. Keys present on one side only are named; a head with no tree has
  /// no keys. Throws HeadsNotReady for a head this node does not hold. entries_waits.
  template <class Value>
  dannan::sched::Page<std::string, std::string> changed(const Tree<Value>& tree, const HeadIdentity& before, const HeadIdentity& after,
                                                        dannan::sched::Cursor<std::string> from, dannan::sched::Budget& budget) const {
    dannan::sched::Page<std::string, std::string> page;
    page.next = from;
    std::vector<std::string> keys;
    if (before != after) {
      const auto before_root = root_of(before);
      const auto after_root = root_of(after);
      const auto reader = _services.read_nodes();
      if (before_root && after_root) {
        for (auto& [key, _] : tree.diff(*before_root, *after_root, *reader)) keys.push_back(key);
      } else if (before_root || after_root) {
        tree.walk(before_root ? *before_root : *after_root, *reader, [&](const std::string& key, const Value&) { keys.push_back(key); });
      }
    }
    for (auto& key : keys) {
      if (from.after && key <= *from.after) continue;
      if (const auto stop = budget.must_stop(_time->now())) {
        page.stopped = *stop;
        return page;
      }
      if (!budget.take_operation()) {
        page.stopped = dannan::sched::Stop::budget;
        return page;
      }
      page.next.after = key;
      page.items.push_back(std::move(key));
    }
    page.next = {};
    page.stopped = dannan::sched::Stop::end;
    return page;
  }

 private:
  friend class Exchange;
  // A watch's moves in the order they were told, appended under _watch_mutex and taken one
  // per posted notice inside the gate, so delivery follows the moves whatever order the posts
  // reach the executor. A leaf: taken after _watch_mutex or the gate, never before either.
  struct Moves {
    dannan::contract::Mutex mutex;
    std::deque<HeadMoved> queue DANNAN_GUARDED_BY(mutex);
  };
  struct Watch {
    boost::asio::any_io_executor executor;
    std::function<void(HeadMoved)> notice;
    // Fences delivery against unwatch(): every posted notice runs through it.
    std::shared_ptr<WatchGate> gate;
    std::shared_ptr<Moves> moves;
  };
  // A held head's tree root; none for a head with no tree. Throws HeadsNotReady for a
  // head this node does not hold.
  std::optional<ObjectId> root_of(const HeadIdentity& head) const;
  // `by`, when not the epoch, cuts the exchange's read off there (a commit's deadline).
  ConvergedRecord read_base(dannan::contract::TimePoint by = {});
  // A read cut short commits nothing: no policy, and recovery stays owed.
  ConvergedRecord read_uncached(dannan::contract::TimePoint by = {});
  ConvergedRecord read_record();
  Record maybe_reconfigure(const Record& initial);
  // `by`: the caller's deadline, less what answering takes; the epoch is none. Anything thrown
  // once an attempt has reached the replica is CommitMayLand.
  CommitOutcome commit_path(const MutationFactory& make, size_t retries, const std::optional<ExternalIdentity>& identity, const TreePause& pause, bool supplied,
                            dannan::contract::TimePoint by, const PutClosing& closing);
  CommitOutcome commit_attempts(const MutationFactory& make, size_t retries, const std::optional<ExternalIdentity>& identity, const TreePause& pause,
                                bool supplied, dannan::contract::TimePoint by, bool& reached, const PutClosing& closing);
  // `outcome`, once a majority hold its head when the spec asks for one, saying how many nodes
  // hold it, how many had to and how many members there are.
  CommitOutcome confirmed(CommitOutcome outcome);
  // confirm_majority(): the nodes that held `record`, and the members a majority is of.
  MajorityOffer confirm_of_members(const Record& record);
  // The commit's claims made here, and owed to the peers before it returns. `nodes` is what the commit put
  // its tree through; throws NodeGone when one of them is no longer here.
  OwedClaims claim(const Dot& dot, const HeadFields& before, const HeadFields& after, const Introduced& introduced, const TreeNodeStore& reader,
                   const TreeNodeStore& nodes, const TreePause& pause);
  // Not taken only for a commit under `own`: see Replica::accept_own_commit. Refused is thrown. `taken` names the commit once
  // the replica has the commit, whatever what follows throws.
  Replica::Own accept_locally(const Record& record, std::span<const uint8_t> delta, HistoryEntry::Body* body, const Dot* own = nullptr,
                              std::optional<Hash256>* taken = nullptr);
  // The head this node's own reads and commits stand on.
  struct OwnHead {
    Record record;
    State state;
  };
  // Picks it and notes it as shown, in one step; none while no head is usable.
  std::optional<OwnHead> stand_on_own() DANNAN_REQUIRES(_own_mutex);
  // Genesis is not worth keeping to: every head has it behind.
  void show_locked(const HeadIdentity& head, State state) DANNAN_REQUIRES(_view_mutex);
  // The first head shown, when local() had none of its own to serve.
  SpaceView first_shown(SpaceView view) DANNAN_EXCLUDES(_own_mutex, _view_mutex);
  // What follows a commit the replica took.
  void accepted(const Acceptance& acceptance, const HeadIdentity& before, bool heads_changed);
  void owe(Record head, std::optional<OwedClaims> claims) DANNAN_EXCLUDES(_owed_mutex);
  // Those past the bound, for the caller to leave to the walk once it has let the mutex go.
  std::vector<OwedClaims> queue_owed(OwedClaims claims) DANNAN_REQUIRES(_owed_mutex);
  // The state of a record this node holds, shared where it can be. Throws when the
  // record decodes to nothing.
  State state_of(const Record& record) const;
  // Reads move forward only: the view never goes back to an older record. `short_why` labels a
  // view from a read cut short, set with it so no reader sees it unlabelled.
  // `heard` is RemoteKnown::heard from before the peers were asked; none from what asked none,
  // which leaves unread whatever they have said.
  // `heard_from` is ConvergedRecord::heard of the read behind the record; none from what asked no
  // peer, whose view stands on what the last read heard.
  // `from` is the answer's source, SpaceView::from. A converged answer while a head stands set
  // aside is this node's own head after a failed merge, and is labelled so, both ways, until
  // no head stands aside. Caching the same record again as held keeps the label it has.
  Record cache_record(const Record& record, State state, std::string short_why = {}, std::optional<uint64_t> heard = std::nullopt,
                      std::optional<std::set<NodeId>> heard_from = std::nullopt, ViewFrom from = ViewFrom::held) DANNAN_EXCLUDES(_view_mutex);
  // A converged read that took the cached view of `hash` as its answer says so of it, and is given the
  // label and the why it then carries: this node's own head while another stands aside (M4).
  std::pair<ViewFrom, std::string> converged_on(const Hash256& hash, std::string short_why) DANNAN_EXCLUDES(_view_mutex);
  // The label a held view takes as a converged answer, under the view lock.
  void held_to_converged_locked() DANNAN_REQUIRES(_view_mutex);
  std::optional<ConvergedRecord> cached_record() const DANNAN_EXCLUDES(_view_mutex);
  // Counts a read that served less than a whole one, and keeps what it left.
  void noted_short(const std::string& why) DANNAN_EXCLUDES(_view_mutex);
  // A view, and the peers heard by the read it stands on: `unheard` is told from them at each
  // answer, so it is right for a member that joined, left or was retired since.
  struct HeardView {
    SpaceView view;
    std::set<NodeId> heard;
  };
  std::optional<HeardView> cached_view() const DANNAN_EXCLUDES(_view_mutex);
  HeardView converged_view();
  // SpaceView::unheard for a read that heard `heard`. Takes Dannan's locks: never called under one here.
  std::vector<NodeId> unheard_of(const std::set<NodeId>& heard) const DANNAN_EXCLUDES(_view_mutex);
  // A cached record at `generation` still stands: its lifetime, the peers' epoch, and
  // nothing newer known here or there.
  bool view_current_locked(uint64_t generation) const DANNAN_REQUIRES(_view_mutex);
  void view_taken_locked() DANNAN_REQUIRES(_view_mutex);
  std::unique_ptr<TreeNodeStore> commit_nodes() const { return _services.commit_nodes(); }
  void enter(const dannan::sched::WorkContext& work, dannan::sched::Waits declared, std::string_view operation) const;

  const SpaceSpec _spec;
  const SpaceServices _services;
  const dannan::contract::TimeSource* const _time;
  CostCounters* const _costs;
  const dannan::status::ScopedLogger _logger;
  std::unique_ptr<Replica> _replica;

  // Guards no state: serialises mutations, as Macha's does, across each local commit.
  dannan::contract::IoMutex _mutation_mutex;
  // Guards no state: one choice of this node's own head at a time, so an older one is never noted
  // as shown after a newer. Held while the chosen head's state is read, never across an edit, a
  // read of the peers' heads or the owner's on_head.
  dannan::contract::IoMutex _own_mutex;
  // A set-aside made under another membership is dropped, as a read of the heads does first.
  void clear_stale_set_aside() const;
  // The membership heads were set aside under.
  mutable std::atomic_uint64_t _set_aside_stamp{0};
  mutable std::atomic_uint64_t _set_aside_count{0};

  // The views running operations hold; shared with each hold, which may outlast the space.
  const std::shared_ptr<HeldHeads> _held = std::make_shared<HeldHeads>();

  // The newest view; nothing is read holding it.
  mutable dannan::contract::Mutex _view_mutex;
  std::optional<Record> _view_record DANNAN_GUARDED_BY(_view_mutex);
  State _view_state DANNAN_GUARDED_BY(_view_mutex);
  uint64_t _view_generation DANNAN_GUARDED_BY(_view_mutex) = 0;
  uint64_t _view_revision DANNAN_GUARDED_BY(_view_mutex) = 0;
  Hash256 _view_hash DANNAN_GUARDED_BY(_view_mutex){};
  // local()'s answer, and the head-set revision it was taken at.
  std::optional<SpaceView> _local_view DANNAN_GUARDED_BY(_view_mutex);
  uint64_t _local_view_revision DANNAN_GUARDED_BY(_view_mutex) = 0;
  // The head last served by local() or stood on by a commit, which later choices keep to.
  std::optional<Hash256> _shown DANNAN_GUARDED_BY(_view_mutex);
  State _shown_state DANNAN_GUARDED_BY(_view_mutex);
  dannan::contract::TimePoint _view_until DANNAN_GUARDED_BY(_view_mutex){};
  dannan::contract::TimePoint _view_taken_at DANNAN_GUARDED_BY(_view_mutex){};
  uint64_t _view_remote_epoch DANNAN_GUARDED_BY(_view_mutex) = 0;
  // What the peers had said when the last read of them began.
  uint64_t _view_heard DANNAN_GUARDED_BY(_view_mutex) = 0;
  // A view from a read cut short: what it left, and the peers' generation it was read at. It
  // stands while nothing newer is heard, so readers queued behind it take it, not a survey each.
  std::string _view_short DANNAN_GUARDED_BY(_view_mutex);
  // The peers the last read heard: nobody before one, or after one that failed.
  std::set<NodeId> _view_heard_from DANNAN_GUARDED_BY(_view_mutex);
  // Where the view came from, and whether it stands on a head set aside: it goes stale when
  // none stands aside, so its label goes with its cause.
  ViewFrom _view_from DANNAN_GUARDED_BY(_view_mutex) = ViewFrom::held;
  bool _view_aside DANNAN_GUARDED_BY(_view_mutex) = false;
  // The view is short only because a head stands aside: the read itself heard the peers in full.
  bool _view_aside_only DANNAN_GUARDED_BY(_view_mutex) = false;
  uint64_t _view_remote_generation DANNAN_GUARDED_BY(_view_mutex) = 0;
  std::string _converged_short_last DANNAN_GUARDED_BY(_view_mutex);
  std::atomic_uint64_t _converged_short{0};
  std::atomic_uint64_t _available_generation{0};
  std::atomic_uint64_t _available_revision{0};

  // The watches (D4) and the head they were last told of, none while nobody watches.
  // Taken before the replica's own locks and before a watch's Moves mutex, and never held
  // while anything is posted, nor while a watch's gate is taken.
  mutable dannan::contract::Mutex _watch_mutex;
  std::map<uint64_t, Watch> _watches DANNAN_GUARDED_BY(_watch_mutex);
  uint64_t _next_watch DANNAN_GUARDED_BY(_watch_mutex) = 1;
  std::optional<HeadIdentity> _told DANNAN_GUARDED_BY(_watch_mutex);

  // What is owed the peers. Nothing is sent holding it.
  mutable dannan::contract::Mutex _owed_mutex;
  std::deque<OwedClaims> _owed_claims DANNAN_GUARDED_BY(_owed_mutex);
  uint64_t _owed_claim_bytes DANNAN_GUARDED_BY(_owed_mutex) = 0;
  std::optional<Record> _owed_head DANNAN_GUARDED_BY(_owed_mutex);
  std::atomic_uint64_t _owed_left{0};

  std::atomic_uint64_t _mutations{0};
  std::atomic_uint64_t _retention_ms_total{0};
  std::atomic_uint64_t _retention_ms_max{0};
  std::atomic_uint64_t _publish_ms_total{0};
  std::atomic_uint64_t _publish_ms_max{0};
  std::atomic_uint64_t _remade{0};
};

}  // namespace dagda::heads
