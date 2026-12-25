//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "dagda/export.h"
#include "dagda/heads/codec.h"
#include "dagda/heads/space.h"
#include "dagda/heads/tree.h"
#include "dannan/contract/hlc.h"
#include "dannan/contract/time_source.h"
#include "dannan/membership/node_record.h"
#include "dannan/sched/walk.h"
#include "dannan/status/log.h"

// The register map (D6, TODO/2026-11-20-register-map.md): Dagda's own owner of a head
// space, so a hosted system opens one rather than writing its codec, merge and mutation.
// A key maps to a register, a value or a tombstone, ordered by (stamp, node id); the merge
// of two heads is the greater register per key and nothing else. See the Registers guide.
namespace dagda::heads {

/// The stamp seam: how a register space stamps what it writes. Fixed per space at open and
/// recorded in every head, so two nodes cannot disagree.
enum class StampKind : uint8_t {
  /// A counter, one more than the highest stamp the parent's map has carried: for the cases
  /// and for a space with no clock; no space is opened on it in a release.
  lamport = 1,
  /// The node's hybrid clock (the maintainer, Q2), kept above the highest stamp the parent's
  /// map has carried; a peer's head is admitted by its highest stamp through
  /// HlcClock::admit at acceptance. The default through Context::registers().
  hlc = 2
};

/// The default tombstone window, 30 days: the three-systems design's window, Dannan's
/// forget_after and the exchange's garbage_grace.
inline constexpr std::chrono::milliseconds register_tombstone_window{std::chrono::hours(24 * 30)};

/// How long a space keeps its tombstones.
struct DAGDA_EXPORT TombstonePolicy {
  /// Which policy.
  enum class Kind : uint8_t {
    window = 1,  ///< A tombstone older than `window` is dropped by the next mutation that touches its leaf.
    never = 2    ///< Tombstones are kept for good.
  };
  Kind kind = Kind::window;                                      ///< Which policy; a window by default.
  std::chrono::milliseconds window = register_tombstone_window;  ///< The window's length; longer than zero. Unused for Kind::never.
  /// A window of `length`.
  static TombstonePolicy within(std::chrono::milliseconds length) { return {Kind::window, length}; }
  /// Tombstones kept for good.
  static TombstonePolicy never() { return {Kind::never, std::chrono::milliseconds{0}}; }
  /// Equal when kind and window are.
  bool operator==(const TombstonePolicy&) const = default;
};

/// A register's place in the order, and what a conditional write names: ordered by stamp,
/// then by node id.
struct DAGDA_EXPORT RegisterVersion {
  uint64_t stamp = 0;  ///< The stamp the commit that wrote it took.
  NodeId node{};       ///< The node that wrote it; all zero for a founding entry.
  /// Ordered by stamp, then node id.
  auto operator<=>(const RegisterVersion&) const = default;
};

/// What a space does with two writes to one key that neither side saw of the other. Recorded
/// in every head; a space keeps the rule it was founded or reformed with.
enum class ConcurrentRule : uint8_t {
  /// The lesser of the two by (stamp, node id) is dropped at the merge. Only a space asked
  /// for by this name, and one founded before 0.9.0 until its owner reforms it.
  later_write_wins = 1,
  /// Both are kept: the greater is the key's value and the other its sibling, until the
  /// owner settles them. The default.
  keep_both = 2
};

/// Names one register's bytes: what a settle says it read. Opaque to a host.
using RegisterToken = Hash256;

/// What a keep-both entry keeps of a register without a dot that a commit took out of it (an
/// adopted one, or one the reform held), so a later-write-wins head that still holds it does
/// not bring it back. Never read, listed or counted as a sibling (design section 9).
struct DAGDA_EXPORT RegisterAnswered {
  uint64_t stamp = 0;     ///< The register's stamp: an entry keeps the greatest by (stamp, token).
  RegisterToken token{};  ///< The register's token (RegisterMap::token).
  /// Equal when every field is.
  bool operator==(const RegisterAnswered&) const = default;
};

/// What a key holds: a value or a tombstone, with its version, its expiry and the objects
/// it names. In a keep-both space a key may hold more than one: the greatest is the value
/// and carries the others as its siblings.
struct DAGDA_EXPORT Register {
  Bytes value;  ///< The value's bytes, at most RegisterMap::value_max_bytes; empty for a tombstone.
  /// Objects the register names, claimed by the commit that writes it; at most
  /// RegisterMap::refs_max. The collector frees an object once no register names it.
  std::vector<ObjectId> refs;
  bool tombstone = false;  ///< A remove: the key reads as absent through get().
  uint64_t stamp = 0;      ///< The version's stamp; zero for a founding entry.
  NodeId node{};           ///< The version's node id; all zero for a founding entry.
  /// Wall nanoseconds; past it the key reads as absent, and the next mutation that touches
  /// its leaf drops it. None: it never expires.
  std::optional<int64_t> expires_ns;
  /// The wall time of the commit that wrote it, in nanoseconds: what the tombstone window
  /// is measured from.
  int64_t written_ns = 0;
  /// The dot of the commit that wrote it, in a keep-both space; none in a later-write-wins
  /// space, on a register the space's reform held and on an adopted one.
  Dot dot{};
  /// Taken from a later-write-wins head at a merge with a keep-both one.
  bool adopted = false;
  /// The key's other registers, greatest first; empty on a sibling and wherever the key
  /// holds one register. Each names its own refs, claimed until the owner settles.
  std::vector<Register> siblings;
  /// The entry's answered marks, at most RegisterMap::answered_max, on the first register of a
  /// keep-both entry only; empty in everything a read returns.
  std::vector<RegisterAnswered> answered;
  /// Its place in the order.
  RegisterVersion version() const noexcept { return {stamp, node}; }
  /// Equal when every field is, the siblings' included.
  bool operator==(const Register&) const = default;
};

/// Whether `a` is ordered before `b`. With `tombstone_wins` a tombstone is above any value
/// of its key, and (stamp, node id) orders only value against value and tombstone against
/// tombstone. Equal order is neither.
DAGDA_EXPORT bool register_before(const Register& a, const Register& b, bool tombstone_wins) noexcept;

/// What a space records of its options in every head, so two nodes cannot disagree. A node
/// that opens the space with another form is refused (RegisterRefused).
struct DAGDA_EXPORT RegisterForm {
  StampKind stamp = StampKind::lamport;  ///< How writes are stamped.
  TombstonePolicy tombstones;            ///< How long tombstones are kept.
  /// A tombstone is above any value of its key. Only with TombstonePolicy::never, under
  /// which a removed key is also never written again.
  bool tombstone_wins = false;
  /// What becomes of two writes neither side saw of the other. An existing head's rule
  /// governs: a later-write-wins space opened with the default is served as it is, and a
  /// keep-both space opened as later_write_wins is refused.
  ConcurrentRule concurrent = ConcurrentRule::keep_both;
  /// Equal when every field is.
  bool operator==(const RegisterForm&) const = default;
};

/// What a register space is opened with.
struct DAGDA_EXPORT RegisterOptions {
  RegisterForm form;  ///< Recorded in every head.
  /// The founding entries' values, written with stamp zero and no node.
  std::map<std::string, Bytes> founding;
  Policy policy;  ///< Where the space's heads are kept.
  /// A commit this node makes here returns only once a majority of the cluster's agreed members
  /// hold it, and otherwise throws CommitNotReplicated with the write standing here
  /// (SpaceSpec::majority, which says what a majority is of).
  /// Not recorded in the head: it binds the commits of the node that opens with it, so every
  /// node that writes the space sets it alike. Off: a commit returns once this node holds it.
  bool majority = false;
  /// The node's hybrid clock (Context::hlc), which an hlc space stamps by and admits a peer's
  /// head through; it outlives the map. Required for StampKind::hlc, unused for Lamport.
  /// Context::Registers::open fills it with the node's clock when it is none.
  dannan::contract::HlcClock* hlc = nullptr;
  /// Where an hlc space says its head is stamped past the bound, and that it no longer is.
  /// Context::Registers::open fills it with the node's when it is none; none writes nothing.
  std::optional<dannan::status::ScopedLogger> logger;
  /// The cluster's agreed members, counted (Dannan's Nodes::members()). A keep-both entry holds
  /// one register per author chain that wrote it unseen, so more than the members only after
  /// disk losses or restores while it stayed unsettled: a fold that widens an entry past them
  /// warns through `logger`, once per new width. Context::Registers::open fills it when it is
  /// none; none warns of nothing.
  std::function<size_t()> members;
  /// The members that have not said they read the keep-both form (members_not_reading_keep_both
  /// over the roster): founding a keep-both space and the reform are refused with FormNotRead
  /// while it names any. Context::Registers::open fills it when it is none; none asks nobody.
  std::function<std::vector<NodeId>()> unread;
};

/// What dagda-restamp records in the head it writes: the head it rewrote and the `--at` it was
/// given. Kept by every later commit and merge, so a peer still holding the rewritten head
/// refuses it rather than merging the stamps back ahead.
struct DAGDA_EXPORT RegisterRestamp {
  Hash256 rewrote{};   ///< The head the tool rewrote.
  uint64_t at_ms = 0;  ///< Registers stamped at or below this millisecond kept their stamps.
  /// Equal when every field is.
  bool operator==(const RegisterRestamp&) const = default;
};

/// The head as the codec decodes it.
struct DAGDA_EXPORT RegisterHead {
  /// Zero only on genesis, which records no form.
  uint32_t floor = 1;
  HeadClock clock;                     ///< The dots of every commit the head holds.
  std::vector<Hash256> merge_parents;  ///< The merged head's hash for a fold; empty otherwise.
  std::optional<ObjectId> root;        ///< The register tree's root; none on genesis.
  RegisterForm form;                   ///< The options the space records.
  /// The highest stamp any register in the map has carried, of either kind: Lamport's next is
  /// one more, an HLC stamp is kept above it, and a peer's head is admitted by it.
  uint64_t lamport = 0;
  /// Set by dagda-restamp and kept after it; none on every head the tool never touched, whose
  /// bytes are then those of a head before it existed.
  std::optional<RegisterRestamp> restamp;
  /// The dot of the commit that reformed the space to keep both; none on a head founded so
  /// and on a later-write-wins one. A register without a dot stands as if it bore this.
  Dot reform{};
  uint64_t unsettled = 0;  ///< Keys holding more than one register. Keep-both only.
  uint32_t widest = 0;     ///< The most registers one key holds. Keep-both only.
  /// Equal when every field is.
  bool operator==(const RegisterHead&) const = default;
};

/// What a conditional write names it read: nothing, a version, or that the key was absent.
/// Checked against this node's view only: two nodes can each pass at once, and the merge
/// then decides by order. It prevents stale overwrites through one node; it is not a lock.
struct DAGDA_EXPORT RegisterExpect {
  /// What is expected.
  enum class Kind : uint8_t {
    any,      ///< Nothing: the write is unconditional.
    version,  ///< The key holds `version` (a tombstone's included), not expired.
    absent,   ///< The key holds nothing live: never written, expired, or a tombstone (unless tombstone_wins, where a tombstone fails it).
    settling  ///< The key holds exactly the registers `tokens` name, and the write replaces them all.
  };
  Kind kind = Kind::any;              ///< What is expected.
  RegisterVersion version{};          ///< The version expected, for Kind::version.
  std::vector<RegisterToken> tokens;  ///< The registers read, for Kind::settling; their order is not looked at.
  /// Unconditional.
  static RegisterExpect any() { return {}; }
  /// The key still holds the version `read`.
  static RegisterExpect at(RegisterVersion read) { return {Kind::version, read, {}}; }
  /// The key holds nothing.
  static RegisterExpect absent() { return {Kind::absent, {}, {}}; }
  /// The key holds exactly the registers `read` names (RegisterMap::tokens of what a read
  /// answered), and the write replaces them all: how an owner settles a key that holds more
  /// than one, and a conditional write by the bytes read on a key that holds one. Naming
  /// none is absent().
  static RegisterExpect settling(std::vector<RegisterToken> read) {
    if (read.empty()) return absent();
    return {Kind::settling, {}, std::move(read)};
  }
};

/// One write in a commit: a put or a remove of one key.
struct DAGDA_EXPORT RegisterOp {
  /// Which write.
  enum class Kind : uint8_t {
    put,    ///< Writes a value.
    remove  ///< Writes a tombstone.
  };
  Kind kind = Kind::put;              ///< Which write.
  std::string key;                    ///< The key; never empty, at most the tree's key bound.
  Bytes value;                        ///< The value a put writes.
  std::vector<ObjectId> refs;         ///< The objects a put's register names.
  std::optional<int64_t> expires_ns;  ///< A put's expiry, wall nanoseconds; none never expires.
  RegisterExpect expect;              ///< What the key must hold on this node's view.

  /// A put of `bytes` under `name`, naming `objects`, expiring at `expiry`, on condition
  /// `expected`. Throws std::invalid_argument past the bounds (an empty key or one past the
  /// tree's key bound, a value past value_max_bytes, refs past refs_max): the put is
  /// refused before any commit.
  static RegisterOp put(std::string name, Bytes bytes, std::vector<ObjectId> objects = {}, std::optional<int64_t> expiry = {}, RegisterExpect expected = {});
  /// A remove of `name` on condition `expected`. Throws std::invalid_argument for an empty
  /// key or one past the tree's key bound.
  static RegisterOp remove(std::string name, RegisterExpect expected = {});
};

/// Why a write was refused on a key, as a value.
enum class RegisterConflictKind : uint8_t {
  stale,      ///< The key moved since it was read: read it again.
  unsettled,  ///< The key holds more than one register: settle it (RegisterExpect::settling).
  tombstoned  ///< A tombstone_wins space, where a removed key is never written again: such a key settles only as a remove.
};

/// One register of a key with the token that names it.
struct DAGDA_EXPORT RegisterHeld {
  RegisterToken token{};  ///< Names this register's bytes.
  Register value;         ///< The register; its siblings are the entry's other items, not repeated here.
};

/// One key a refused commit touched, with everything it holds on the refusing node's view.
struct DAGDA_EXPORT RegisterConflicted {
  std::string key;                                          ///< The key.
  RegisterConflictKind kind = RegisterConflictKind::stale;  ///< Which refusal.
  std::vector<RegisterHeld> entry;                          ///< Every live register the key holds, greatest first; empty when it holds none.
};

/// A conditional write refused on this node's view: nothing was committed. what() names the
/// key and the reason.
class DAGDA_EXPORT RegisterConflict final : public std::runtime_error {
 public:
  /// Every conflicted key the commit touched; key() and found() speak of the first.
  explicit RegisterConflict(std::vector<RegisterConflicted> conflicted, const std::string& why);
  /// Every conflicted key the commit touched, in key order of the commit's ops, each with
  /// its whole entry: one retry can settle them all.
  const std::vector<RegisterConflicted>& conflicted() const noexcept { return _conflicted; }
  /// Which refusal the first key's was.
  RegisterConflictKind kind() const noexcept { return _conflicted.empty() ? RegisterConflictKind::stale : _conflicted.front().kind; }
  /// The conflict on `key`, the register its parent held, and why.
  RegisterConflict(std::string key, std::optional<Register> found, const std::string& why);
  /// The key whose condition failed.
  const std::string& key() const noexcept { return _key; }
  /// The parent's register, tombstone included; none when absent or expired.
  const std::optional<Register>& found() const noexcept { return _found; }

 private:
  std::string _key;
  std::optional<Register> _found;
  std::vector<RegisterConflicted> _conflicted;
};

/// A head recording other options than this node opened the space with, or a stamp kind
/// this build cannot issue.
class DAGDA_EXPORT RegisterRefused final : public std::runtime_error {
 public:
  /// Takes the reason as std::runtime_error does.
  using std::runtime_error::runtime_error;
};

/// Founding a keep-both space, or the reform, refused while members have not said they read the
/// form (design section 9, the check): nothing is written, and it is retried once they are
/// upgraded and heard, or retired. Never founded as later-write-wins instead.
class DAGDA_EXPORT FormNotRead final : public HeadsNotReady {
 public:
  /// The refusal naming `members`.
  explicit FormNotRead(std::vector<NodeId> members);
  /// The members not yet heard to read the form, in roster order.
  const std::vector<NodeId>& members() const noexcept { return _members; }

 private:
  std::vector<NodeId> _members;
};

/// The node advert saying which register forms this build reads: a u64 of flags.
inline constexpr const char* forms_advert = "dagda/forms";
/// The flag in forms_advert for the keep-both form.
inline constexpr uint64_t forms_keep_both = 1;
/// The flag in forms_advert for a node that holds no head space: it opened with heads off and its
/// state has none. It holds back no keep-both sweep.
inline constexpr uint64_t forms_no_heads = 2;

/// Whether a member's record shows it runs Dagda: an advert whose key starts "dagda".
DAGDA_EXPORT bool shows_dagda(const dannan::membership::NodeRecord& record);

/// The members of `roster` other than `self` that have not said they read the keep-both form:
/// one whose record shows a Dagda advert (a key starting "dagda") without the word, and one
/// never heard (no incarnation in its record). One heard that shows nothing of Dagda runs no
/// Dagda and is never counted. In roster order; waits on nothing.
DAGDA_EXPORT std::vector<NodeId> members_not_reading_keep_both(const std::vector<dannan::membership::NodeRecord>& roster, const NodeId& self);

/// A commit refused in an hlc space whose head carries a stamp further past this node's wall
/// time than the clock's max_ahead: every peer would refuse the head it made, so nothing is
/// written (TODO/2026-12-13-future-stamp.md, item 2). It clears when the wall passes the stamp,
/// or when dagda-restamp rewrites the space. Not a RegisterRefused, which is a form mismatch.
class DAGDA_EXPORT RegisterStampAhead final : public std::runtime_error {
 public:
  /// The refusal in `space`, its head `ahead` of the wall, past `bound`.
  RegisterStampAhead(std::string space, std::chrono::milliseconds ahead, std::chrono::milliseconds bound);
  /// The space's name.
  const std::string& space() const noexcept { return _space; }
  /// How far the head's highest stamp is past this node's wall time.
  std::chrono::milliseconds ahead() const noexcept { return _ahead; }

 private:
  std::string _space;
  std::chrono::milliseconds _ahead;
};

/// dagda-restamp refused a head: it is not an hlc space's, `--at` is ahead of the wall, or the
/// registers ahead need more stamps than fit between `--at` and the wall. Says the counts.
class DAGDA_EXPORT RegisterRestampRefused final : public std::runtime_error {
 public:
  /// Takes the reason as std::runtime_error does.
  using std::runtime_error::runtime_error;
};

/// What RegisterMap::restamp made of a head (TODO/2026-12-13-future-stamp.md, item 3).
struct DAGDA_EXPORT RegisterRestampOutcome {
  State state;                  ///< The rewritten head, to commit on the old one as its only parent.
  uint64_t kept = 0;            ///< Registers stamped at or below `--at`, left as they were.
  uint64_t restamped = 0;       ///< Registers stamped above it, each given a new stamp.
  uint64_t distinct = 0;        ///< The distinct stamps among them, each mapped to one new stamp.
  uint64_t highest_before = 0;  ///< The head's highest stamp before.
  uint64_t highest_after = 0;   ///< Its highest stamp after: the head's new lamport.
};

class StampWatch;

/// What each key a commit wrote now holds, for the next conditional write. Filled on
/// every attempt; the one that committed is what is left.
struct DAGDA_EXPORT RegisterWritten {
  std::map<std::string, RegisterVersion> versions;  ///< Each key written, and its new version.
};

/// What RegisterMap::commit came to.
struct DAGDA_EXPORT RegisterCommit {
  CommitOutcome outcome;  ///< The space's outcome.
  /// Each key written and its new version. For a covered outcome, the accepted attempt's,
  /// or none when no attempt was made.
  std::map<std::string, RegisterVersion> written;
};

/// The nodes the registers of one view name as their writers (RegisterVersion::node).
struct RegisterWriters {
  std::set<NodeId> all;     ///< Every register's writer.
  std::set<NodeId> newest;  ///< The writers of the registers stamped with the highest stamp the head has carried.
  /// The authors a register's dot names beside another node as its writer. The commit wrote both, so
  /// such an author is a space's own and no node's id. Keep-both registers alone bear a dot.
  std::set<NodeId> spaces_own;
};

/// One key a change touched, both sides as held: a tombstone or an expired register is a
/// register here.
struct DAGDA_EXPORT RegisterChange {
  std::string key;                 ///< The key.
  std::optional<Register> before;  ///< What the earlier head held; none when nothing.
  std::optional<Register> after;   ///< What the later head holds; none when nothing.
  /// Equal when every field is.
  bool operator==(const RegisterChange&) const = default;
};

class RegisterTree;

/// The owner of a register space. Immutable once made, so thread-safe; every read takes the
/// view it reads and the node store the space reads through (ControlTreeNodeStore::for_reading
/// on a node), as Space does not lend its own. A read whose tree node cannot be had throws
/// DecodeError, never reads as absent; a read of a view whose head records other options
/// throws RegisterRefused. Reads wait as Space::entries_waits; a commit as mutate_waits.
class DAGDA_EXPORT RegisterMap {
 public:
  /// Immutable, so thread-safe.
  static constexpr dannan::sched::ThreadSafety safety = dannan::sched::ThreadSafety::thread_safe;
  /// The bound on a register's value: 64 KiB. Anything larger is an object named in refs.
  static constexpr size_t value_max_bytes = 64 * 1024;
  /// The bound on the objects one register names.
  static constexpr size_t refs_max = 4096;
  /// The most answered marks one keep-both entry keeps; past it the least goes.
  static constexpr size_t answered_max = 8;

  /// Throws RegisterRefused for StampKind::hlc with no clock in the options, and
  /// std::invalid_argument for tombstone_wins without TombstonePolicy::never, a window not
  /// longer than zero, or a founding entry past the bounds. `wall` judges expiry
  /// (SpaceServices::wall on a node), `time` a read's budget deadline; both outlive this.
  RegisterMap(RegisterOptions options, const dannan::contract::WallClock& wall, const dannan::contract::TimeSource& time);
  /// The spec's codec, merge and founding keep the tree alive past it.
  ~RegisterMap();
  /// Not copyable.
  RegisterMap(const RegisterMap&) = delete;
  /// Not copyable.
  RegisterMap& operator=(const RegisterMap&) = delete;

  /// The codec, the merge, the tree and the founding, under `name`; for an hlc space also
  /// the admission of a peer's head by its highest stamp, and on_head and status for a head
  /// stamped past the bound (status: stamp_ahead_ms, stamp_ahead_refusals). A map serves one
  /// space: another name throws std::invalid_argument.
  SpaceSpec spec(std::string name) const;
  /// The same of a map made from `options`, `wall` and `time`, which need not outlive the
  /// spec; the clocks must outlive it when the options stamp from them. Throws as the
  /// constructor does.
  static SpaceSpec spec(std::string name, RegisterOptions options, const dannan::contract::WallClock& wall, const dannan::contract::TimeSource& time);

  /// The options the map was made with.
  const RegisterOptions& options() const noexcept { return _options; }
  /// The register tree, for Space::entries.
  const Tree<Register>& tree() const noexcept;
  /// The register codec.
  const std::shared_ptr<const Codec>& codec() const noexcept { return _codec; }
  /// The register merge: per key, the greater register, and nothing else.
  const std::shared_ptr<const Merge>& merge() const noexcept { return _merge; }

  /// The ops in one commit, all or nothing, each register stamped with one stamp. A
  /// conditional op whose parent register differs throws RegisterConflict from the edit; a
  /// head with other options throws RegisterRefused; an hlc space whose clock is out of
  /// bounds refuses the mutation with what HlcClock::now throws, and one whose head carries a
  /// stamp past the clock's max_ahead throws RegisterStampAhead, writing nothing. Throws
  /// std::invalid_argument at once for an op past the bounds or with no key. `written`, when
  /// given, is filled with each key's new version on every attempt.
  MutationFactory mutation(std::vector<RegisterOp> ops, std::shared_ptr<RegisterWritten> written = nullptr) const;
  /// The same through Space::mutate_delta with its default retries, with each key's new
  /// version. Throws what mutation() and Space::mutate_delta throw. mutate_waits.
  RegisterCommit commit(Space& space, std::vector<RegisterOp> ops, std::optional<ExternalIdentity> identity = {}) const;
  /// The reform (design section 9): one commit that makes a later-write-wins space keep-both,
  /// its own dot the head's `reform`, writing the head whole and no leaf. Refused
  /// (RegisterRefused) on genesis and on a head already keep-both. Asked for by a host by
  /// name, never by an option's default.
  MutationFactory reform(std::shared_ptr<RegisterWritten> written = nullptr) const;

  /// Nothing, or why this node may not read or write `view` with these options. Genesis
  /// records no options and is never refused. Waits on nothing.
  std::optional<std::string> refusal(const SpaceView& view) const;
  /// The register head of `view`, which must be a register space's.
  static const RegisterHead& head_of(const SpaceView& view);
  /// The register head of `state`, which must be a register space's.
  static const RegisterHead& head_of(const State& state);

  /// The live register at `key`: absent for a key never written, a tombstone or an expired
  /// register.
  std::optional<Register> get(const SpaceView& view, std::string_view key, const TreeNodeStore& nodes) const;
  /// The register with its tombstone flag; absent for none or an expired one.
  std::optional<Register> get_register(const SpaceView& view, std::string_view key, const TreeNodeStore& nodes) const;
  /// Live registers under `prefix` after the cursor, in key order, one budget operation per
  /// key visited, tombstones and expired ones passed over but paid for. A tombstone above a
  /// live sibling is listed, with its flag and its siblings: the key is unsettled, not absent.
  /// A page stopped by the budget carries the cursor to go on from; the last says Stop::end.
  dannan::sched::Page<std::pair<std::string, Register>, std::string> list(const SpaceView& view, std::string_view prefix,
                                                                          dannan::sched::Cursor<std::string> cursor, dannan::sched::Budget& budget,
                                                                          const TreeNodeStore& nodes) const;
  /// The keys under `prefix` whose registers differ between two views, in key order, both
  /// sides as held, one budget operation per key, over the tree's diff, so it costs the
  /// change; each page reads that difference again.
  dannan::sched::Page<RegisterChange, std::string> changed(const SpaceView& before, const SpaceView& after, std::string_view prefix,
                                                           dannan::sched::Cursor<std::string> cursor, dannan::sched::Budget& budget,
                                                           const TreeNodeStore& nodes) const;
  /// Every object a register in `view` names, sorted and unique: what the space's
  /// reachability answers, so the collector frees an object once no register names it. An
  /// expired register still names its objects until a mutation drops it. `writers`, when given,
  /// has every register's writer added to it, from the same walk.
  std::vector<ObjectId> named_objects(const SpaceView& view, const TreeNodeStore& nodes, const TreePause& pause = {}, RegisterWriters* writers = nullptr) const;
  /// The author whose commit of at least one register made `view` of `parent`, its parent's view:
  /// `view` has no merge parent, its clock raises that one author's entry and no other, and it
  /// has taken a stamp above any `parent` carried. None when any of this does not hold.
  std::optional<NodeId> sole_author(const SpaceView& parent, const SpaceView& view) const;

  /// dagda-restamp's rewrite of an hlc space's head `state`, whose record hash is `hash`.
  /// Every register stamped at or below `at_ms` keeps its stamp; the distinct stamps above it,
  /// in ascending order, map to consecutive stamps from just above the highest kept stamp in
  /// `at_ms`'s millisecond (logical 0 when none is kept there), so register order is kept. The
  /// new head's lamport is the highest mapped stamp, or when nothing was ahead `at_ms` or the highest
  /// kept stamp if above it; its clock
  /// raises restamp_author()'s entry by one; it has no merge parent and records the restamp.
  /// Throws RegisterRestampRefused for a Lamport space or genesis, an `at_ms` past `wall_ms`, or
  /// a last mapped stamp past `wall_ms`'s millisecond, with the counts. Deterministic in its
  /// inputs. Writes the new tree's nodes to `nodes`; reads the whole tree.
  RegisterRestampOutcome restamp(const State& state, const Hash256& hash, uint64_t at_ms, uint64_t wall_ms, TreeNodeStore& nodes) const;
  /// The fixed author of every restamp commit.
  static NodeId restamp_author() noexcept;
  /// What dagda-restamp --print shows of a head: how many registers are stamped past `wall_ms`'s
  /// millisecond, and the highest stamp the head or any register carries.
  struct StampsPast {
    uint64_t registers = 0;  ///< Registers stamped past the wall.
    uint64_t highest = 0;    ///< The highest stamp, the head's lamport included.
  };
  /// StampsPast of `state`, reading its whole tree from `nodes`; none past on genesis.
  StampsPast stamps_past(const State& state, uint64_t wall_ms, TreeNodeStore& nodes) const;

  /// The expiry clock, in wall nanoseconds: what an owner computes time left against.
  int64_t now() const noexcept;
  /// Whether `value` has expired by now().
  bool expired(const Register& value) const noexcept { return expired_at(value, now()); }
  /// Whether `value` has expired by `now_ns`: its expiry is at or before it.
  static bool expired_at(const Register& value, int64_t now_ns) noexcept { return value.expires_ns && *value.expires_ns <= now_ns; }

  /// The token of one register: SHA-256 over the domain "dagda/register/token/v1", the
  /// register as a later-write-wins delta carries it (flags, stamp, writing node, written
  /// wall time, expiry when it has one, value with its length, refs with their count), then
  /// its dot when it bears one. Not the key, not the adopted mark, nothing of its siblings.
  static RegisterToken token(const Register& value);
  /// The tokens of a register as a read answered it, its own first and then its siblings':
  /// what RegisterExpect::settling takes to settle the key.
  static std::vector<RegisterToken> tokens(const Register& read);
  /// The keys under `prefix` that hold more than one register, in key order, each with its
  /// value and siblings; RegisterHead::unsettled says how many without a walk. Costs one
  /// operation of the budget per key passed, held one or many.
  dannan::sched::Page<std::pair<std::string, Register>, std::string> unsettled(const SpaceView& view, std::string_view prefix,
                                                                               dannan::sched::Cursor<std::string> cursor, dannan::sched::Budget& budget,
                                                                               const TreeNodeStore& nodes) const;

 private:
  std::optional<Register> held(const SpaceView& view, std::string_view key, const TreeNodeStore& nodes) const;
  void check(const SpaceView& view) const;

  const RegisterOptions _options;
  const dannan::contract::WallClock& _wall;
  const dannan::contract::TimeSource& _time;
  std::shared_ptr<const RegisterTree> _tree;
  std::shared_ptr<const Codec> _codec;
  std::shared_ptr<const Merge> _merge;
  // How far an hlc space's head is past the wall; none for Lamport. A map serves one space.
  std::shared_ptr<StampWatch> _watch;
};

}  // namespace dagda::heads
