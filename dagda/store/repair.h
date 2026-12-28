//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "dagda/contract/object_ledger.h"
#include "dagda/contract/reachability.h"
#include "dagda/contract/time_budget.h"
#include "dagda/contract/work_share.h"
#include "dagda/export.h"
#include "dagda/ledger/claim_walk.h"
#include "dagda/store/availability.h"
#include "dagda/store/distributed_store.h"
#include "dannan/context.h"
#include "dannan/contract/time_source.h"
#include "dannan/sched/cpu_pacing.h"
#include "dannan/sched/retry.h"

namespace dagda::store {

/// The decision trace: `kind` names what was decided and `detail` how,
/// deterministically. Macha's kinds and words ("claim-walk", "data <id>
/// restored").
using RepairTrace = std::function<void(std::string_view kind, std::string_view detail)>;

/// Macha's maintenance figures that pace repair (config.hpp
/// MaintenanceConfig), with its defaults.
struct DAGDA_EXPORT RepairOptions {
  /// What repair is promised while a higher class is present, of the time and of the link: its
  /// reserve always, more as objects fall short of their copies, to its bound. Used when the owner
  /// gives no budget of its own (Repair's constructor).
  contract::WorkShareOptions share;
  /// The least a turn runs, while a higher class is present, before it yields; longer when the
  /// budget has more for it. What it uses past the budget is owed before the next turn.
  std::chrono::milliseconds slice{25};
  /// A class counts as present this long after its last activity.
  std::chrono::milliseconds foreground_quiet{2000};
  /// A peer's foreground traffic, in telemetry no older than this, paces
  /// repair as this node's own does: repair shares their links (Macha's
  /// three telemetry intervals, at least 3 s).
  std::chrono::milliseconds peer_window{3000};
  /// Repair's byte credit accrues at the link's estimated rate (initial_bandwidth
  /// until one is measured, at most max_bandwidth when set) while nothing of a
  /// higher class is present, here or at a peer, and while something is at this fraction
  /// of it, or the share promised when that is more; banked to five seconds of the link or an extent. Macha's key of
  /// the name maps here (the maintainer, 2026-11-19: an idle node's repair uses the link).
  double idle_bandwidth_fraction = 0.10;
  /// The link's rate until one is measured, in bytes a second.
  uint64_t initial_bandwidth = 32ULL * 1024 * 1024;
  /// The most the rate is taken to be, in bytes a second; 0: no limit.
  uint64_t max_bandwidth = 0;
  /// Above this share of a CPU in the rest of the process, repair's credit
  /// shrinks in proportion (Macha's cpu_target), never below the share promised. No source: not paced by CPU.
  double cpu_target = 0.10;
  /// Where the process's CPU is read.
  dannan::sched::CpuSource cpu = dannan::sched::system_cpu_sample;
  /// The credit's burst is the larger of this and five seconds of the link; it is
  /// also the window of transfers a turn keeps in flight (the repair redesign, stage 4,
  /// where the 16-call count a step went).
  size_t extent_size = 16 * 1024 * 1024;
  /// The burst's bound in bytes, whatever the link's estimate: what one step may read and
  /// hold, so a wrong estimate costs no more memory than this (live-a's OOM, 2026-11-21: an
  /// estimate of 20 GiB/s made a five-second burst of 100 GiB). A host sets it from its memory
  /// budget; at least an extent. It is also held under the node's transfer pool's bound
  /// (Context::buffers) less four extents, so every buffer the window moves can go back to the
  /// pool rather than be freed to glibc.
  uint64_t max_window_bytes = 256ULL * 1024 * 1024;
  /// The bound on the whole of one CONTROL object's fetch in refill_control(), every peer asked within it.
  std::chrono::milliseconds control_fetch{10000};
  /// The first retry of the CONTROL objects no peer gave, doubling to the ceiling.
  std::chrono::milliseconds control_retry_floor{1000};
  /// The longest wait between two tries of them.
  std::chrono::milliseconds control_retry_ceiling{300000};
  /// The copies under which a CONTROL object is sent to a peer before DATA is; the rest goes after it.
  /// A Node sets it to its store's.
  size_t control_copies = 2;
  /// The clock repair's credit and share run on. None: the node's. An owner's
  /// pass on its own clock gives it, as Macha's trace fixtures move its pass's
  /// time while reachability stays on real time.
  const dannan::contract::TimeSource* time = nullptr;
  /// The claim walk's restorer reports each missing claim here.
  RepairTrace trace;
};

/// Why a pass's repair did or did not run: it ran; a higher class held it to
/// its share; it is waiting for an event, or the first retry due, after a pass with nothing to do; or
/// its credit could not cover the next extent.
enum class RepairGate : uint8_t { ran, share, quiescent, credit };

/// The higher classes whose activity held repair to its share.
enum RepairPacedBy : uint8_t { paced_by_foreground = 1, paced_by_loader = 2, paced_by_peer_foreground = 4 };

/// What refill_control() did in one step.
struct DAGDA_EXPORT RepairRefill {
  /// Objects asked of the peers.
  size_t asked = 0;
  /// Of those, brought here.
  size_t fetched = 0;
  /// The bytes the peers sent, which the credit paid.
  uint64_t bytes = 0;
  /// It stopped with objects not yet asked for in this round.
  bool unfinished = false;
  /// It stopped for want of credit, before an object not yet asked for.
  bool waiting_for_credit = false;
  /// How long until those no peer gave are asked for again; none when there are none.
  std::optional<std::chrono::milliseconds> retry_in;
};

/// What push_control() did in one step.
struct DAGDA_EXPORT RepairPush {
  /// Objects the peers were asked whether they lack.
  size_t asked = 0;
  /// Objects they took.
  size_t sent = 0;
  /// The bytes sent, which the credit paid.
  uint64_t bytes = 0;
  /// It stopped with objects of its part not yet looked at.
  bool unfinished = false;
  /// It stopped for want of credit, with objects to send.
  bool waiting_for_credit = false;
  /// How long until a peer that lacks something is looked at again; none when none does.
  std::optional<std::chrono::milliseconds> retry_in;
};

/// Which CONTROL objects a push_control() is for: those short of RepairOptions::control_copies, or the rest.
enum class PushPart : uint8_t { short_of_copies, rest };

/// What a count of missing CONTROL objects rests on: no list made yet; heads some part of which could not be read, or
/// that may name what their space does not say, so there may be more; or a complete inventory and no such head.
enum class ControlBasis : uint8_t { none, incomplete, complete };

/// The CONTROL objects this node should hold and does not.
struct DAGDA_EXPORT ControlMissing {
  /// Those the inventory names, those the heads name beside it, and those claimed here, each once.
  uint64_t objects = 0;
  /// What the count rests on.
  ControlBasis basis = ControlBasis::none;
};

/// What one pass() did.
struct DAGDA_EXPORT RepairPass {
  /// Whether the survey asked peers.
  bool surveyed = false;
  /// Why repair did or did not run.
  RepairGate gate = RepairGate::ran;
  /// The higher classes present, as RepairPacedBy bits.
  uint8_t paced_by = 0;
  /// The credit when the gate was noted, in bytes: after the step, when one ran.
  uint64_t credit = 0;
  /// Claimed objects the claim walks brought back.
  size_t restored = 0;
  /// What the CONTROL refill did; empty when no turn ran.
  RepairRefill refill;
  /// What the CONTROL push did, both parts together; empty when no turn ran.
  RepairPush push;
  /// What the repair step did; empty when none ran.
  RepairResult step;
};

/// What earn_credit() found: the credit now, in bytes, the rate it earns at and
/// the seconds it earned for.
struct DAGDA_EXPORT RepairCredit {
  /// Bytes; zero while repair owes.
  uint64_t credit = 0;
  /// Bytes a second, after the fraction and the CPU's scale.
  double rate = 0.0;
  /// Seconds earned for.
  double seconds = 0.0;
};

/// What claim_walks() did: the claims each class's walk examined, those not
/// held, those brought back. `waiting_for_credit`: a walk met a missing claim
/// it could not afford, and stays before it. `unfinished`: a walk reached its
/// bound with claims left.
struct DAGDA_EXPORT RepairWalks {
  /// Claims examined, both classes.
  size_t examined = 0;
  /// Of those, claimed objects not held here.
  size_t missing = 0;
  /// Of those, brought back.
  size_t restored = 0;
  /// A walk stopped before a missing claim it could not afford.
  bool waiting_for_credit = false;
  /// A walk reached its bound with claims left.
  bool unfinished = false;
};

/// What a turn leaves owing, in Macha's order of asking: the transfer ran out of
/// credit, and earning the next extent's is what to wait for; it yielded to a
/// higher class; there is work left, or work was done, so another turn is due
/// after one interval; only a claim walk still waits for credit; or nothing to
/// do, the credit is dropped and repair waits for an event or for RepairResult::retry_in.
///
/// Yielded owes another turn after one interval too, as more_work does. The class
/// it yielded to may have arrived after the turn began, so a wake computed from
/// what the pass found when it began (a busy wake, the share's next turn) may not
/// be set, and with the credit past an extent no credit wake is either: a caller
/// that waits only on those sleeps until an unrelated event (Macha 0.93.6).
enum class RepairSettled : uint8_t { credit, yielded, more_work, waiting_for_credit, quiescent };

/// How a turn reads a peer's foreground traffic, whenever it asks whether a higher
/// class is present: from telemetry each time, or as the pass found it when it
/// began the turn, as Macha's does (maintenance.cpp:710-714).
enum class PeerReading : uint8_t { each_time, as_begun };

/// Why repair has more to do, as the last turn left it: what settle() found first, asked in
/// this order. `nothing`: the turn left nothing owing.
enum class RepairOwing : uint8_t {
  nothing,
  credit,         ///< The transfer ran out of credit.
  higher_class,   ///< It gave way to user access or bulk writes.
  in_flight,      ///< Transfers started and not landed.
  pass,           ///< The pass over the lists has not ended.
  restored,       ///< A claim walk brought an object back.
  landed,         ///< A transfer landed.
  claim_walk,     ///< A claim walk has claims left.
  claim_credit,   ///< A claim walk waits for credit.
  refill,         ///< CONTROL objects the heads name came, or are left to ask for.
  refill_credit,  ///< The CONTROL refill waits for credit.
  push,           ///< CONTROL objects went to a peer, or are left to send.
  push_credit,    ///< The CONTROL push waits for credit.
};

/// How often each gate was noted since the start, and the last one.
struct DAGDA_EXPORT RepairGates {
  /// Times RepairGate::ran was noted.
  uint64_t ran = 0;
  /// Times RepairGate::share was noted.
  uint64_t share = 0;
  /// Times RepairGate::quiescent was noted.
  uint64_t quiescent = 0;
  /// Times RepairGate::credit was noted.
  uint64_t credit = 0;
  /// The last gate noted; none before the first.
  std::optional<RepairGate> last;
  /// The higher classes present when it was, as RepairPacedBy bits.
  uint8_t paced_by = 0;
  /// The credit when a gate was last noted, in bytes (Macha's last_credit_bytes).
  uint64_t last_credit_bytes = 0;
  /// Why repair has more to do, from the last settle(); none before the first.
  std::optional<RepairOwing> owing;
  /// How far each claim walk has come, in thousandths of the id space; zero at the start of a
  /// round. A walk ends a round and begins the next.
  uint32_t data_walk_per_mille = 0;
  uint32_t control_walk_per_mille = 0;  ///< The CONTROL walk's, as data_walk_per_mille.
};

/// The repair stage of a node's maintenance pass (Macha's
/// service/maintenance.cpp:309-313 and :674-852): the availability survey
/// brought up to date, the claim walks with a restorer that spends network
/// credit, the refill of the CONTROL objects the heads here name and this node
/// lacks, the push of the CONTROL objects a peer lacks, those short of copies before the repair
/// step and the rest once it has nothing left, then one repair step from the survey's lists, paced against
/// foreground and loader work by a time budget and never stopped (law 3: a
/// node that is always busy still repairs). The rest of Macha's pass (its
/// metadata and catalogue stages, scrub, local rebalance) is not here.
///
/// pass() is these steps in Dagda's order, public so that an owner's pass can put
/// its own stages between them and decide for itself when repair is due, as
/// Macha's does: earn_credit() every pass, then paced_by(), may_start() and
/// note_gate() to decide, the collector's inventory step, survey(), list_control(), and on a turn
/// begin_turn(), claim_walks(), refill_control(), push_control(), lists(), transfer() and settle(). Whether repair
/// is quiet is the caller's: settle() says when it may be, and pass() alone keeps
/// its own state for that. No step looks at the owner's stop: only `pause`, inside
/// the survey's walks, may end one early with MaintenanceStopping, and no step
/// catches that or anything else, so what the rest of the pass does then is the
/// caller's.
///
/// Single owner: one thread calls pass() and the steps. gates() and control_missing() are thread-safe.
class DAGDA_EXPORT Repair {
 public:
  /// Answers what the heads name of CONTROL beside the inventory, given whether the inventory is short of whole (so that
  /// the spaces it answers for are to be read as well) and what to call between two reads.
  using NamedControlSource = std::function<std::shared_ptr<const contract::NamedControl>(bool answered_too, const std::function<void()>& pause)>;
  /// `activity`: the clocks the store notes object work on. None: the node's. `budget`: the time
  /// repair's turns are paid from, shared with the owner's other stages on the same thread and clock.
  /// None: repair's own. `named_control`: what the heads name of CONTROL that the inventory does not answer for, the same
  /// handle while it is unchanged; list_control() calls it with its `pause`, and it asks no peer. None: nothing beside the inventory.
  /// `control`: the CONTROL objects' survey, which outlives this. None: no CONTROL object is sent to a peer.
  Repair(dannan::Context& context, DistributedStore& store, AvailabilityService& availability, contract::ObjectLedger& ledger, RepairOptions options = {},
         dannan::status::ActivityClocks* activity = nullptr, contract::TimeBudget* budget = nullptr, NamedControlSource named_control = {},
         AvailabilityService* control = nullptr);
  /// Waits for nothing: an owner that wants what is in flight calls drain() first.
  ~Repair();
  /// Not copied.
  Repair(const Repair&) = delete;
  /// Not copied.
  Repair& operator=(const Repair&) = delete;

  /// What pass() waits on.
  static constexpr dannan::sched::Waits pass_waits = AvailabilityService::refresh_waits | dannan::sched::Waits::data_device;
  /// One whole pass: credit, survey, and a turn when one is due. Throws MaintenanceStopping out of the survey's walks once `stop` is
  /// requested. `stages`: how many of the owner's stages are still to run on the budget, this one
  /// among them; 0: it is another's turn, so it surveys and starts none (RepairGate::share).
  RepairPass pass(std::stop_token stop = {}, unsigned stages = 1);
  /// The gates noted so far. Thread-safe.
  RepairGates gates() const;
  /// The CONTROL objects this node should hold and does not, as list_control() and the last whole
  /// round of the CONTROL claim walk found them. Thread-safe; waits on nothing.
  ControlMissing control_missing() const noexcept;

  /// A turn of repair: begun against the time budget, and charged to it when this goes,
  /// whatever ended it, so a throw cannot leave the time it took unpaid.
  class Turn {
   public:
    /// Not copied: one turn is closed once.
    Turn(const Turn&) = delete;
    /// Not copied: one turn is closed once.
    Turn& operator=(const Turn&) = delete;
    /// Charges the turn to the budget.
    ~Turn();

   private:
    friend class Repair;
    Turn(Repair& repair, PeerReading reading, bool peer, std::optional<dannan::contract::TimePoint> contended_from, dannan::contract::TimePoint ends)
        : _repair(repair), _reading(reading), _peer(peer), _contended_from(contended_from), _ends(ends) {}
    Repair& _repair;
    const PeerReading _reading;
    // Whether a peer's foreground traffic was there when the turn began; read only as_begun.
    const bool _peer;
    // Since when a higher class was present in this turn, and when it is to end; none: not so far.
    std::optional<dannan::contract::TimePoint> _contended_from;
    dannan::contract::TimePoint _ends{};
  };

  /// The steps below are for the one thread that owns the pass.
  static constexpr dannan::sched::ThreadSafety step_safety = dannan::sched::ThreadSafety::single_owner;

  /// What earn_credit() waits on.
  static constexpr dannan::sched::Waits earn_credit_waits = dannan::sched::Waits::none;
  /// Accrues credit for the time since the last call, at `now` on repair's
  /// clock. `when_no_time_passed`: what to earn for instead when none has, as
  /// Macha's pass earns a whole interval (maintenance.cpp:388-390); none earns
  /// nothing, as pass() does. Reads the process's CPU.
  RepairCredit earn_credit(dannan::contract::TimePoint now, std::optional<std::chrono::milliseconds> when_no_time_passed = std::nullopt);
  /// The credit now, in bytes; zero while repair owes for an object larger than the credit
  /// can bank. Single owner.
  uint64_t credit() const noexcept { return _credit > 0.0 ? static_cast<uint64_t>(_credit) : 0; }

  /// What backlog() waits on.
  static constexpr dannan::sched::Waits backlog_waits = dannan::sched::Waits::none;
  /// What repair has waiting, from the last survey: the objects known, those short of copies and
  /// those on their last. None of them while repair is quiet on that survey's lists, having found
  /// nothing it can do. The garbage and space figures are as note_space() last gave them.
  contract::BackgroundBacklog backlog() const;
  /// The owner's part of the backlog: whether the collector has a sweep to finish, and the node's
  /// free bytes under its limit (0: none). Read by the next earn_credit().
  void note_space(bool garbage, uint64_t free_bytes, uint64_t limit_bytes) {
    _space.garbage = garbage;
    _space.free_bytes = free_bytes;
    _space.limit_bytes = limit_bytes;
  }
  /// The share of the time and the link promised to background work now, as the last
  /// earn_credit() worked it out from backlog().
  double promised() const noexcept { return _promised; }

  /// What survey() waits on.
  static constexpr dannan::sched::Waits survey_waits = AvailabilityService::refresh_waits;
  /// Brings the availability survey up to date; whether peers were asked.
  /// `pause` is called between pages and rounds. A peer that cannot answer is the
  /// survey's own; anything else, and what `pause` throws, is thrown from here.
  /// Beside a higher class it is paid from the time budget, whatever ended it, and while the budget
  /// owes it is not made (false), the first excepted.
  /// The CONTROL survey, when there is one, is brought up to date after DATA's, by the same rule.
  bool survey(const std::function<void()>& pause = {});
  /// When survey() next has something to do with no new event: the earlier of its surveys' due times.
  std::optional<dannan::contract::TimePoint> survey_due() const noexcept;

  /// What list_control() waits on.
  static constexpr dannan::sched::Waits list_control_waits = dannan::sched::Waits::state_device | dannan::sched::Waits::locks;
  /// Lists the CONTROL objects the inventory and the undeclared spaces' heads name and this node lacks, again only
  /// when what they name or what is held here has changed, and at most a tenth of the time. Neither before there is
  /// one of the two nor while the store cannot yet say what it holds. Asks no peer, so it is made whatever
  /// the gate says, and the count is right on a node that is cut off, busy or quiet. `pause` is called between pages.
  void list_control(const std::function<void()>& pause = {});

  /// What paced_by() waits on.
  static constexpr dannan::sched::Waits paced_by_waits = dannan::sched::Waits::none;
  /// The higher classes present now, as RepairPacedBy bits.
  uint8_t paced_by() const;
  /// What may_start() waits on.
  static constexpr dannan::sched::Waits may_start_waits = dannan::sched::Waits::none;
  /// Whether the time budget lets a turn start, against `paced`. Macha's gate.repair
  /// "share".
  bool may_start(dannan::contract::TimePoint now, uint8_t paced);
  /// What turn_wait() waits on.
  static constexpr dannan::sched::Waits turn_wait_waits = dannan::sched::Waits::none;
  /// How long until may_start() can say yes; zero now. What a pass parks for.
  std::chrono::milliseconds turn_wait(dannan::contract::TimePoint now, uint8_t paced);
  /// What note_gate() waits on.
  static constexpr dannan::sched::Waits note_gate_waits = dannan::sched::Waits::none;
  /// Counts a pass's gate in gates(), with the credit there is now. A pass may note
  /// more than one, as Macha's notes `credit` after `ran`; pass() notes one.
  void note_gate(RepairGate gate, uint8_t paced);

  /// What begin_turn() waits on.
  static constexpr dannan::sched::Waits begin_turn_waits = dannan::sched::Waits::none;
  /// Begins a turn at `now`; `paced` as paced_by() gave it, `reading` how the turn reads peers,
  /// `stages` how many of the owner's stages are still to run on the budget, this one among them.
  [[nodiscard]] Turn begin_turn(dannan::contract::TimePoint now, uint8_t paced, PeerReading reading = PeerReading::each_time, unsigned stages = 1);

  /// What claim_walks() waits on.
  static constexpr dannan::sched::Waits claim_walks_waits =
      dannan::sched::Waits::state_device | dannan::sched::Waits::data_device | dannan::sched::Waits::network | dannan::sched::Waits::locks;
  /// One bounded step of the DATA claim walk, then one of the CONTROL walk, a
  /// missing claim spending an extent of credit and traced through
  /// RepairOptions::trace. Runs to its bound: nothing here looks at a stop.
  RepairWalks claim_walks(Turn& turn);

  /// What refill_control() waits on.
  static constexpr dannan::sched::Waits refill_control_waits =
      dannan::sched::Waits::state_device | dannan::sched::Waits::data_device | dannan::sched::Waits::network | dannan::sched::Waits::locks;
  /// Objects refill_control() asks for in one step, at most.
  static constexpr size_t refill_bound = 16;
  /// Asks the peers for a bounded part of what list_control() listed, on the credit there is, which
  /// pays the bytes that came. An object no peer gave is asked for again after RepairRefill::retry_in,
  /// or once the members change. Yields between two objects when the turn's time is up, one asked for at least.
  RepairRefill refill_control(Turn& turn);

  /// What push_control() waits on.
  static constexpr dannan::sched::Waits push_control_waits = refill_control_waits;
  /// Objects a peer is asked about in one batch, at most.
  static constexpr size_t push_batch = 256;
  /// Objects refused by one peer after which it is sent no more until its retry.
  static constexpr size_t push_refused_bound = 1024;
  /// Sends the peers what the CONTROL survey says they lack, on the credit there is. Of the nodes that hold
  /// an object only the one whose id is nearest the object's sends it, until the peer has lacked it for
  /// RepairOptions::control_retry_ceiling: then any of them does. A peer that refuses or does not answer is
  /// tried again after a wait that doubles, and the others go on meanwhile. Yields between two batches.
  RepairPush push_control(Turn& turn, PushPart part);

  /// What lists() waits on.
  static constexpr dannan::sched::Waits lists_waits = dannan::sched::Waits::none;
  /// What a transfer works from, as the ledger and the survey stand now.
  RepairLists lists() const;

  /// What transfer() waits on.
  static constexpr dannan::sched::Waits transfer_waits = claim_walks_waits;
  /// One repair step from `lists` on the credit there is, which it spends: it tops up
  /// the window of transfers (the credit's burst) and returns without waiting for what
  /// it started, reporting what landed since the last (DistributedStore::repair_step).
  /// Yields at an operation boundary when the turn's time is up, and otherwise runs until the
  /// credit or the window is spent: nothing here looks at a stop.
  RepairResult transfer(Turn& turn, const RepairLists& lists);

  /// What drain() waits on.
  static constexpr dannan::sched::Waits drain_waits = dannan::sched::Waits::network | dannan::sched::Waits::data_device;
  /// Waits up to `deadline` for what the transfers have in flight, then reports what
  /// landed since the last step, its pulls paid for from the credit, and starts nothing:
  /// for an owner's orderly stop, before its transport goes.
  RepairResult drain(std::chrono::milliseconds deadline);

  /// What settle() waits on.
  static constexpr dannan::sched::Waits settle_waits = dannan::sched::Waits::none;
  /// What the turn leaves owing; drops the credit, never a debt, when that is nothing. Anything in
  /// flight is more work: a node never goes quiet with copies on the wire.
  RepairSettled settle(const RepairWalks& walks, const RepairResult& step, const RepairRefill& refill = {}, const RepairPush& push = {});

 private:
  class Restorer;
  bool higher_class_active(const Turn& turn) const;
  // The link's rate as the credit takes it, and the credit's burst at that rate.
  double bandwidth() const;
  uint64_t burst() const;
  // Takes what a step or a drain spent from the credit: never below zero, or below what was
  // owed already, but for what the step overdrew.
  void spend(const RepairResult& out);
  // A step's or a drain's figures in the node's observations.
  void observe(const RepairResult& out, const std::string& load);
  // A peer's telemetry shows foreground traffic now.
  bool peer_foreground_active() const;

  dannan::Context& _context;
  dannan::status::ActivityClocks& _activity;
  DistributedStore& _store;
  AvailabilityService& _availability;
  AvailabilityService* const _control_survey;
  contract::ObjectLedger& _ledger;
  const RepairOptions _options;
  const NamedControlSource _named_control;
  const dannan::status::ScopedLogger _logger;
  const dannan::contract::TimeSource& _time;
  // Earns the budget's time to `now`.
  void accrue(dannan::contract::TimePoint now, bool contended) { _budget.earn(now, _promised, contended); }
  // Whether the turn's time is up: a class that arrives while it runs ends it at once.
  bool should_yield(Turn& turn);
  void finish(Turn& turn);
  // Whether repair went quiet on the lists there are now.
  bool quiet_on(const RepairLists& lists) const;
  // Publishes how many CONTROL objects are missing, each once.
  void count_control();
  // An object no peer gave: a warning by name, at most one a minute.
  void note_control_miss(const ObjectId& id, const ControlLocal& local);

  // The time repair may take from the classes above it: the owner's, or its own.
  contract::TimeBudget _own_budget;
  contract::TimeBudget& _budget;
  double _promised;
  // Only its garbage and space figures are used.
  contract::BackgroundBacklog _space;
  ledger::ClaimWalk _data_walk;
  ledger::ClaimWalk _control_walk;
  dannan::sched::CpuPacer _cpu;
  // Below zero by what is owed for an object started past the bank (RepairResult::overdrawn).
  double _credit = 0.0;
  // What this turn's claim walks restored, for the transfer's figures.
  size_t _walks_restored = 0;
  std::optional<dannan::contract::TimePoint> _last;
  // Quiet after a pass with nothing to do, until an event, new lists, or the first retry
  // the pass left waiting is due.
  bool _quiescent = false;
  std::optional<dannan::contract::TimePoint> _quiescent_until;
  uint64_t _quiescent_events = 0;
  // The lists it went quiet on, held so another made at a freed one's
  // address is never taken for it.
  std::shared_ptr<const void> _quiescent_lists[5];
  // What one peer is still to be sent of CONTROL. `next`: where each part is in `list`. `pending`: ids to go
  // next. `refused`: ids to go again once `due`. `resting`: nothing goes to it before then. `earlier`: its list at
  // `earlier_at`. `overdue`: its list a ceiling or more before that: what is in both this and `list` goes from any holder.
  struct Lane {
    std::shared_ptr<const std::vector<ObjectId>> list;
    std::shared_ptr<const std::vector<ObjectId>> earlier;
    std::shared_ptr<const std::vector<ObjectId>> overdue;
    dannan::contract::TimePoint earlier_at{};
    size_t next[2] = {0, 0};
    std::vector<ObjectId> pending;
    std::vector<ObjectId> refused;
    bool resting = false;
    dannan::sched::RetryState retry;
    std::optional<dannan::contract::TimePoint> due;
  };
  std::map<dannan::identity::NodeId, Lane> _lanes;
  uint64_t _lanes_membership = 0;
  // The CONTROL objects the inventory and `_named_control` name and this node lacks, in id order, with what they were
  // listed from; a list that comes out the same keeps its handle.
  std::shared_ptr<const std::vector<ObjectId>> _control_list;
  contract::ObjectLedger::InventoryHandle _control_inventory;
  std::shared_ptr<const contract::NamedControl> _control_named;
  contract::HeldIdentity _control_identity;
  dannan::contract::TimePoint _control_list_due{};
  // The claimed CONTROL objects the walk did not bring back: in the round it is on, and in the last whole one.
  std::set<ObjectId> _walk_missing;
  std::set<ObjectId> _walked_missing;
  // Where the refill is in the list, what no peer gave since the last retry, and when the next is.
  size_t _refill_next = 0;
  std::set<ObjectId> _refill_missed;
  dannan::sched::RetryState _refill_retry;
  std::optional<dannan::contract::TimePoint> _refill_due;
  uint64_t _refill_membership = 0;
  std::optional<dannan::contract::TimePoint> _refill_warned;
  std::atomic<uint64_t> _control_missing{0};
  std::atomic<ControlBasis> _control_basis{ControlBasis::none};
  std::atomic<uint64_t> _ran{0};
  std::atomic<uint64_t> _gated_share{0};
  std::atomic<uint64_t> _gated_quiescent{0};
  std::atomic<uint64_t> _gated_credit{0};
  // 0x100 | gate << 4 | paced_by, so a reader never pairs a gate with
  // another pass's classes.
  std::atomic<uint16_t> _last_gate{0};
  std::atomic<uint64_t> _last_credit{0};
  // 0x100 | what the last settle() found owing; zero before the first.
  std::atomic<uint16_t> _owing{0};
  std::atomic<uint32_t> _data_walk_at{0};
  std::atomic<uint32_t> _control_walk_at{0};
};

}  // namespace dagda::store
