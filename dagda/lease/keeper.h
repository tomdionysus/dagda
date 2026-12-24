//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <boost/asio/any_io_executor.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>

#include "dagda/export.h"
#include "dagda/lease/lease.h"
#include "dagda/lease/membership.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_source.h"

// The lease logic (plan, "Store: leases and claimed collections";
// requirement E7): a lease holds while its holder is a member; after the
// holder has been absent for the absence window another member takes it at
// epoch + 1; a holder that returns and finds a higher epoch stands down.
// Takers ranked by the owner wait rank times a step, so the preferred one
// goes first. Macha's coordinator does this over the claims in its claimed
// collection; here it is any owner's.
namespace dagda::lease {

/// How long a lease survives its holder's absence, and how ranked takers are spaced.
struct DAGDA_EXPORT LeaseOptions {
  /// How long a holder may be absent before another member takes the lease
  /// (Macha's claim lease: ten minutes, so a restart or a brief drop does not
  /// move the work).
  std::chrono::milliseconds absence{std::chrono::minutes(10)};
  /// How long a taker the owner ranks r waits, r times this, from when it
  /// first found the lease takeable (Macha: 30 s).
  std::chrono::milliseconds rank_step{std::chrono::seconds(30)};
};

/// What this node may do about a lease now.
struct DAGDA_EXPORT Decision {
  /// The answer.
  enum class Kind : uint8_t {
    held_here,       ///< this node holds it
    held_elsewhere,  ///< a member holds it, or one absent for less than the window
    waiting,         ///< takeable, but this node's rank has not come
    take,            ///< propose `proposed`
  };
  /// The answer; held elsewhere until decided.
  Kind kind = Kind::held_elsewhere;
  /// With take: {self, the record's epoch + 1 (or 1), now on the wall clock}.
  std::optional<Lease> proposed;
  /// Why, in words.
  std::string why;
};

/// A holder's check before it acts: does its lease still stand against the
/// record as this node holds it?
struct DAGDA_EXPORT Standing {
  /// True while the holder's lease stands.
  bool holds = false;
  /// The record as this node holds it; empty for none.
  std::optional<Lease> current;
  /// Why, in words.
  std::string why;
};

/// How an acquire, take-over or release settled, for a host deciding what to do next without
/// reading `why` (contract version 9). Exactly one holds for every answer.
enum class Settled : uint8_t {
  /// It may yet land: the deadline answered first, or the write failed where it cannot be known
  /// whether it was written. `proposed` is what may stand: ask standing() with it, or read the
  /// record, before trying again. The default, so an answer no path set never reads as refused.
  may_land,
  finished,           ///< It ran to its end: the outcome, or `released`, says what it came to.
  short_of_majority,  ///< `proposed` stands on this node and no majority was seen to hold it; it may spread, and is not read as held here.
  refused,            ///< Nothing was written: no majority to compare the record with, or the node is stopping. `why` says which.
  invalid,            ///< Nothing was written, and trying again cannot help: an empty name, a scope holding a NUL, or the two past max_lease_name.
};

/// The settled value's name, for logs and evidence.
DAGDA_EXPORT const char* settled_name(Settled settled) noexcept;

/// What acquire() did, as evidence.
struct DAGDA_EXPORT Acquisition {
  /// What happened.
  enum class Outcome : uint8_t {
    held,            ///< this node already held it; nothing written
    taken,           ///< written, and the record as it stands names this node
    held_elsewhere,  ///< a member holds it; nothing written
    waiting,         ///< takeable, this node's rank has not come; nothing written
    lost,            ///< written, but another's claim stands
    failed,          ///< the write did not happen, or may not have: `settled` says which (why)
  };
  /// What happened; failed until it is known.
  Outcome outcome = Outcome::failed;
  /// How it settled: finished for every outcome but failed, and for failed which kind.
  Settled settled = Settled::may_land;
  /// The claim this call joined into the record, whenever it asked for one: with may_land or
  /// short_of_majority, the lease that may stand. Empty when nothing was proposed.
  std::optional<Lease> proposed;
  /// The record as this node holds it afterwards: {holder, epoch, since}.
  /// Empty when there is none and nothing was written.
  std::optional<Lease> lease;
  /// Why, in words.
  std::string why;
  /// True for held, held_elsewhere and waiting: answered from the record this node held, with
  /// nothing read from the peers and nothing written. `lease` is that record's stamp.
  bool from_held_record = false;
  /// Then, how long since that record was taken, on the node's clock; nothing when unknown. A
  /// stale held_elsewhere costs a retry, never a second holder: only a write's own read decides.
  std::optional<std::chrono::milliseconds> record_age;
};

/// The outcome's name, for logs and evidence.
DAGDA_EXPORT const char* outcome_name(Acquisition::Outcome outcome) noexcept;

/// What release() did, as evidence. `released`: the record as it stands is this node's release.
/// Otherwise `why` says why not: the lease was not this node's to release (it no longer stands), or
/// the write did not happen.
struct DAGDA_EXPORT Release {
  /// True when the record as it stands is this node's release.
  bool released = false;
  /// How it settled: finished when released, or when the lease was not this node's to release.
  Settled settled = Settled::may_land;
  /// The release this call joined into the record, whenever it asked for one (no holder, at the
  /// lease's epoch + 1): with may_land or short_of_majority, the release that may stand.
  std::optional<Lease> proposed;
  /// The record as this node holds it afterwards.
  std::optional<Lease> lease;
  /// Why not, when not released.
  std::string why;
  /// True when it was not this node's to release by the record it held: nothing read from the
  /// peers, nothing written, and `lease` is that record's stamp.
  bool from_held_record = false;
  /// Then, how long since that record was taken, on the node's clock; nothing when unknown.
  std::optional<std::chrono::milliseconds> record_age;
};

/// Where lease records live: THE STEP-4 SEAM. A lease record is a key in a
/// head space the owner owns (`scope` names it), merged by lease::merge (as a
/// LeaseTable, lease_table.h, is). Step 4's head spaces implement this; until
/// then a test implements it in memory.
class DAGDA_EXPORT LeaseRecords {
 public:
  /// What a join did.
  struct Joined {
    /// The record as it stands after the join, re-read: what the caller
    /// decides by.
    std::optional<Lease> standing;
    /// Empty when the join was written; else why it was not.
    std::string failure;
    /// With `failure`: how it settled (may_land, short_of_majority, refused or invalid). An
    /// implementation that cannot tell leaves may_land, never claiming nothing was written.
    Settled failed_as = Settled::may_land;
  };
  /// Told what a join did.
  using JoinDone = std::function<void(Joined)>;

  virtual ~LeaseRecords() = default;
  /// The record as this node holds it now; empty for none. Waits on nothing;
  /// thread-safe.
  virtual std::optional<Lease> read(const std::string& scope, const std::string& name) const = 0;
  /// read() without what it does to keep the record fresh for later reads: what a lease
  /// operation starts from, so nothing is queued ahead of the operation's own read. Waits on
  /// nothing; thread-safe.
  virtual std::optional<Lease> read_held(const std::string& scope, const std::string& name) const { return read(scope, name); }
  /// How long since the records read_held() answers from were last taken, on the node's clock;
  /// nothing before the first. Zero where they are always current (this node's own records).
  virtual std::optional<std::chrono::milliseconds> held_age() const { return std::chrono::milliseconds::zero(); }
  /// Joins `proposed` into the record, written as the space writes, and
  /// completes on `executor` (never inline) by `deadline`. Thread-safe.
  virtual void join(const std::string& scope, const std::string& name, const Lease& proposed, std::chrono::milliseconds deadline,
                    boost::asio::any_io_executor executor, JoinDone done) = 0;
};

/// One per owner and node. Absence comes from `membership` (Dannan's roster
/// in a node), steady time from `time`, claim times from `wall`; each must
/// outlive this. Thread-safe; decide(), vacant() and standing() wait on
/// nothing.
class DAGDA_EXPORT LeaseKeeper {
 public:
  /// Told what acquire() or take_over() did.
  using Done = std::function<void(Acquisition)>;
  /// Told what release() did.
  using Released = std::function<void(Release)>;

  /// Keeps this node's leases for one owner under `options`.
  LeaseKeeper(const Membership& membership, const dannan::contract::TimeSource& time, const dannan::contract::WallClock& wall, LeaseOptions options = {});

  /// Whether this node may take the lease `name` whose record is `current`:
  /// a lease with no record is takeable; a lease held by an absent member is
  /// takeable once the absence window has passed. `rank` is the owner's
  /// ranking of this node among the takers (0 first). A released lease is takeable at once.
  /// `absence`, when given, is the window for this lease in place of the options' (a scope's own);
  /// absence counts from when the roster dropped the holder, so the wait after a silent holder is
  /// Dannan's dead_after and then the window.
  Decision decide(const std::string& name, const std::optional<Lease>& current, size_t rank = 0,
                  std::optional<std::chrono::milliseconds> absence = std::nullopt);
  /// As decide(), when the owner itself says nobody is doing the work (Macha's
  /// request awaiting a node): takeable whoever the record names.
  Decision vacant(const std::string& name, const std::optional<Lease>& current, size_t rank = 0);
  /// `mine` stands while it is the record: this node's, at its epoch and claim time. A lease
  /// this node was never given, and one that ended before this node took the name again at a
  /// later epoch, do not stand; otherwise the holder stands down.
  Standing standing(const Lease& mine, const std::optional<Lease>& current) const;
  /// This node's claim over `current`: {self, epoch + 1 (or 1), now}. Also a
  /// holder's own re-claim (requirement E8).
  Lease next(const std::optional<Lease>& current) const;

  /// acquire(name, scope) -> {holder, epoch, since}: decides on the record
  /// `records` holds, and when this node may take it, joins its claim there
  /// and decides by the record as it then stands. Completes on `executor`,
  /// never inline, by `deadline`.
  void acquire(LeaseRecords& records, const std::string& scope, const std::string& name, std::chrono::milliseconds deadline,
               boost::asio::any_io_executor executor, Done done, size_t rank = 0, std::optional<std::chrono::milliseconds> absence = std::nullopt);
  /// take_over(name, scope): takes the lease at epoch + 1 whoever holds it, on the caller's word
  /// that the holder's work has ended (vacant()); the old holder's standing() turns false, so the
  /// epoch fences anything it still does. Held here already: nothing written.
  void take_over(LeaseRecords& records, const std::string& scope, const std::string& name, std::chrono::milliseconds deadline,
                 boost::asio::any_io_executor executor, Done done);
  /// release(name, scope, mine): the holder lets the lease go, writing no holder at epoch + 1, so
  /// the next taker anywhere takes it at once. Refused, nothing written, unless `mine` still stands.
  void release(LeaseRecords& records, const std::string& scope, const std::string& name, const Lease& mine, std::chrono::milliseconds deadline,
               boost::asio::any_io_executor executor, Released done);

  /// The options this keeper was built with.
  const LeaseOptions& options() const noexcept { return _options; }

 private:
  Decision takeable(const std::string& name, const std::optional<Lease>& current, size_t rank, std::string why);
  // Joins a decision's claim, or answers why none was made.
  void claim(LeaseRecords& records, const std::string& scope, const std::string& name, const std::optional<Lease>& current, Decision decision,
             std::chrono::milliseconds deadline, boost::asio::any_io_executor executor, Done done);
  void forget(const std::string& name);

  const Membership& _membership;
  const dannan::contract::TimeSource& _time;
  const dannan::contract::WallClock& _wall;
  const LeaseOptions _options;
  const NodeId _self;

  mutable dannan::contract::Mutex _mutex;
  // When each lease first became takeable here, for rank waits.
  std::map<std::string, dannan::contract::TimePoint, std::less<>> _takeable_since DANNAN_GUARDED_BY(_mutex);
};

}  // namespace dagda::lease
