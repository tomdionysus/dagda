//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "dagda/domain/storage_key.h"
#include "dagda/export.h"
#include "dagda/heads/codec.h"
#include "dagda/heads/own_files.h"
#include "dagda/heads/put_numbers.h"
#include "dagda/heads/record.h"
#include "dagda/heads/sealed_file.h"
#include "dagda/heads/tree.h"
#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_source.h"
#include "dannan/sched/work.h"
#include "dannan/status/log.h"

namespace dagda::heads {

// A record with its decoded state, shared: a reader keeps it past any eviction.
struct DAGDA_EXPORT Materialization {
  Record record;
  State state;
  HeadFields fields;
  // Conservative deep weight of the record and state, computed off the lock.
  uint64_t resident_bytes = 0;
};

struct DAGDA_EXPORT ReplicaDiagnostics {
  uint64_t historical_requests = 0;
  uint64_t historical_reconstructions = 0;
  uint64_t historical_deltas_applied = 0;
  uint64_t materialization_cache_hits = 0;
  uint64_t materialization_cache_misses = 0;
  uint64_t materialization_cache_evictions = 0;
  size_t materialization_cache_entries = 0;
  uint64_t materialization_cache_bytes = 0;
  uint64_t materialization_cache_limit_bytes = 0;
  uint64_t history_records = 0;
  uint64_t history_file_bytes = 0;
  uint64_t history_resident_payload_bytes = 0;
  uint64_t accepted_head_persistence_writes = 0;
  uint64_t accepted_head_persistence_bytes = 0;
  uint64_t accepted_head_persistence_failures = 0;
  /// Records refused as a form this build does not know (UnknownForm), not as corrupt.
  uint64_t unknown_form_refused = 0;
};

// One node's replica of one head space on disk: Macha's MetadataReplica at
// 9a08846, its owner's bytes behind a Codec and its files under v19's split (the
// plan's section 4.1). The behaviour is Macha's, including what looks odd (section
// 7): this is what "unchanged" is measured against.
//
// Files, in `directory`: history.log, checkpoint.meta and journal.log are the
// domain's content, under its key; heads.meta, author.meta and set-aside.meta are
// this node's standing, under its node-local key, as is author-proofs.meta, what the
// collector has learnt of the clock's authors, and facts.meta, which puts are
// closed; recovery.required and
// author-chain-broken are text markers, whose authority is their existence. A
// quarantine is `<name>.corrupt.<n>`, the first n free.
//
// History holds ancestry and frame offsets in memory and payloads on disk. Heads
// are a set, kept to what nothing else in the set descends from; the preferred
// head is the highest generation, then the higher hash; nothing but a certificate
// gives a record authority. Opening reads frames lazily: a whole body is hashed and
// not decoded, a delta is checked and not applied, and a head is only materialised
// when it can become authority.
//
// The journal has a reader and no writer: Macha's last version wrote none, and a
// state may still hold frames from an older one (the plan's Q3).
//
// A long walk calls `pause` between its steps (`ReplicaOptions::pause`). Only the
// walks that change nothing if abandoned do: opening, materialise() and the two
// public ancestry questions. A pause under a head-set change would leave memory
// behind the disk. contract::MaintenanceStopping goes through every catch here; in
// particular it never turns into a recovery from the seed.
//
// Thread-safe. Lock order: the durable mutation mutex or the materialisation
// mutex, then the replica's mutex. See the mutexes for what is held across what.
struct DAGDA_EXPORT ReplicaOptions {
  std::filesystem::path directory;
  // The domain's key, for content, and the node's own, for its standing.
  std::shared_ptr<const domain::StorageKey> content_key;
  std::shared_ptr<const domain::StorageKey> local_key;
  ReplicaMagics magics;
  AadRule aad;
  std::shared_ptr<const Codec> codec;
  // The last committed record from the cache: read only if the primary state
  // fails or a recovery marker stands, and never authority.
  std::optional<Record> recovery_seed;
  // A founder holds genesis as an accepted head; a joiner (bootstrap peers
  // configured) never does.
  bool accept_pristine_genesis_authority = true;
  uint64_t materialization_cache_limit_bytes = 128ULL * 1024 * 1024;
  // Makes the node store a delta's replay writes to and reads from, one per apply.
  // None: a delta that needs a tree is refused by the codec.
  std::function<std::unique_ptr<TreeNodeStore>()> tree_store;
  // Required: the steady clock behind a replay's budget. Outlives the replica.
  const dannan::contract::TimeSource* time = nullptr;
  std::optional<dannan::status::ScopedLogger> logger;
  // A long walk's stop: may throw contract::MaintenanceStopping.
  TreePause pause;
  CostCounters* costs = nullptr;
  // Required: the file system the replica's files are written and synced through. Outlives it.
  dannan::storage::FileSystem* files = nullptr;
  // Replaces a whole file durably; dannan::identity::durable_replace_file through `files`
  // unless a test holds one. Called with no reader-visible lock held for a checkpoint.
  std::function<void(const std::filesystem::path&, std::string_view)> replace_file;
  // Opens history.log to read at open, once per stream wanted; a plain file unless a
  // test holds a disk that stops answering.
  std::function<std::unique_ptr<std::istream>(const std::filesystem::path&)> history_reader;
  // How a file tells itself from a copy of it (own_files.h); none: whether the directory is a
  // restored copy is not known.
  FileIdentityReader file_identity;
  const dannan::contract::WallClock* wall = nullptr;  // Dates a restore found; none: undated.
};

class DAGDA_EXPORT Replica {
 public:
  static constexpr dannan::sched::ThreadSafety safety = dannan::sched::ThreadSafety::thread_safe;
  // Replaying a tree-backed delta writes nodes and fetches what it reads.
  static constexpr dannan::sched::Waits open_waits = dannan::sched::local_waits | dannan::sched::Waits::network;
  static constexpr dannan::sched::Waits read_waits = dannan::sched::Waits::locks;
  static constexpr dannan::sched::Waits history_waits = dannan::sched::local_waits;
  static constexpr dannan::sched::Waits materialize_waits = dannan::sched::local_waits | dannan::sched::Waits::network;
  static constexpr dannan::sched::Waits commit_waits = dannan::sched::local_waits | dannan::sched::Waits::network;
  static constexpr dannan::sched::Waits author_waits = dannan::sched::local_waits;
  static constexpr dannan::sched::Waits truncate_waits = dannan::sched::local_waits;
  static constexpr dannan::sched::Waits atomic_waits = dannan::sched::Waits::none;

  // Throws, naming the file, when the primary state fails and there is no valid
  // seed. Waits as open_waits.
  explicit Replica(ReplicaOptions options);
  Replica(const Replica&) = delete;
  Replica& operator=(const Replica&) = delete;

  Record current() const DANNAN_EXCLUDES(_mutex);
  Record committed() const DANNAN_EXCLUDES(_mutex);
  HeadIdentity current_identity() const DANNAN_EXCLUDES(_mutex);
  HeadIdentity committed_identity() const DANNAN_EXCLUDES(_mutex);
  uint64_t generation() const DANNAN_EXCLUDES(_mutex);
  // atomic_waits.
  uint64_t committed_generation() const noexcept { return _committed_generation.load(std::memory_order_acquire); }
  bool recovery_required() const DANNAN_EXCLUDES(_mutex);
  // Clears the recovery marker; a caller who has recovered from peers says so.
  void mark_recovered() DANNAN_EXCLUDES(_mutex);

  // The dot for this node's next mutation on a head with `head_clock`, durable
  // before it returns. One author's commits form a chain: when that cannot be
  // shown the node takes a new author id and starts again at 1, so a clock entry
  // always means "every mutation of that author up to here". A corrupt author.meta
  // throws: Macha has no recovery for it (its D3).
  Dot reserve_mutation_dot(const NodeId& node, const HeadClock& head_clock) DANNAN_EXCLUDES(_mutex);
  // A commit carrying this dot was accepted here. Memory only until the next
  // reservation (R9).
  void note_author_accepted(const Dot& dot) DANNAN_EXCLUDES(_mutex);
  // How many put numbers one write of the author's file reserves; a restart leaves out what is left of them.
  static constexpr uint64_t put_numbers_block = 1024;
  // The number one hold's puts are claimed under, open until the answer goes; never given again, after a
  // restart either. `standing` and `closed` are the clock and the closed puts of the head that stands now:
  // the number is above what `closed` shows, and an author either shows to be a restored store's is left
  // first. A head that lacks an accepted mutation leaves the author to the next mutation: these numbers are
  // the file's, and no head's. Waits as reserve_mutation_dot, once in a block.
  std::unique_ptr<OpenPut> open_put(const NodeId& node, const HeadClock& standing, const HeadClock& closed) DANNAN_EXCLUDES(_mutex);
  // What this node's authors have closed, as a holder that asks is told: read it before the head.
  HeadClock own_closed_puts() DANNAN_EXCLUDES(_mutex);
  // The closed puts that go beside a commit made here: `parent`'s, raised to what this node's authors have
  // closed, for those `clock` lists alone. `closing` is the number of the hold this commit alone has.
  HeadClock closed_puts_after(const HeadClock& parent, const HeadClock& clock, const std::optional<PutNumber>& closing) DANNAN_EXCLUDES(_mutex);
  // Where this node still authors under a node id, as every space with no author record did
  // up to 0.5.0, it takes an author of its own, the node id kept among the past ones; true when
  // it did. That id is every such space's, so no clock can tell their claims apart. The id may be
  // an earlier one of this node's: an author made at random always has the id it replaced among
  // the past ones, so a record with none past is under a node id. Called before the first
  // mutation; any other record, or none, is left unread.
  bool leave_node_author(const NodeId& node) DANNAN_EXCLUDES(_mutex);
  // Whether this directory's files are this node's own or an older copy put back, looked at once by
  // the constructor: a copy has a new author before the replica is anyone's to use.
  const OwnFiles& own_files() const noexcept { return _own_files; }
  // For clearing a mark.
  OwnFiles& own_files() noexcept { return _own_files; }
  // This node's author ids, the current one first.
  std::vector<NodeId> author_ids(const NodeId& node, const HeadClock& head_clock) DANNAN_EXCLUDES(_mutex);
  // Whose the ids in this node's author record are, making no record where there is none.
  struct OwnAuthors {
    std::vector<NodeId> own;     // Made at random for this space, so nothing else wrote under them.
    std::optional<NodeId> node;  // The node id the first of them replaced, or still authored under.
  };
  // Neither with no record, or one that cannot be read: the first mutation reports that.
  OwnAuthors own_authors() DANNAN_EXCLUDES(_mutex);

  // What the collector has learnt of the authors in this space's clock (register_reachability.h). One file, so
  // the two are lost together: a proof without what contradicts it would release what it must not.
  struct AuthorProofs {
    std::set<NodeId> own;    // Shown to be a space's own.
    std::set<NodeId> nodes;  // Known to be a node's id, whatever `own` says.
    bool operator==(const AuthorProofs&) const = default;
  };
  // As last kept. Nothing where nothing was, where the file cannot be read, and in a directory found at the open
  // to be a copy put back, whose proofs may be older than what contradicts them. Waits as author_waits.
  AuthorProofs author_proofs() DANNAN_EXCLUDES(_proofs_mutex);
  // Keeps `proofs` durably in place of what was kept; nothing is written where they are the same. Where they
  // cannot be written a warning says so and what was kept before goes too; the next call writes them again.
  // Waits as author_waits.
  void keep_author_proofs(const AuthorProofs& proofs) DANNAN_EXCLUDES(_proofs_mutex);

  // Which puts are closed, as far as this node knows (facts.meta). The released builds neither read nor write the
  // file, and no head's record or hash holds any of it. One statement for the space: a number once closed stays
  // closed, so what was true beside earlier heads is true beside those made from them, and what speaks of a head not
  // known here is refused whole. Not known is never "closes none": what waits on it keeps its claims. It is learnt
  // again from this node's author's file, from commits as they come and from the members' answers.
  struct Facts {
    HeadClock closed;                  // Per author, the highest put number at or below which every one is closed.
    std::vector<HeadIdentity> beside;  // The heads it is true beside: those accepted here, whenever it is read.
    bool operator==(const Facts&) const = default;
  };
  // Nothing where it is not known.
  std::optional<Facts> facts() const DANNAN_EXCLUDES(_mutex);
  // The numbers alone, where they are true beside `head`: each head they were learnt beside is it or behind it.
  std::optional<HeadClock> closed_facts(const Hash256& head) const DANNAN_EXCLUDES(_mutex);
  // Takes what is said to be closed beside the heads `beside`; false, and nothing taken, where it names none or one
  // that is neither accepted here nor behind one that is. In memory until keep_facts().
  bool learn_closed(const HeadClock& closed, const std::vector<HeadIdentity>& beside) DANNAN_EXCLUDES(_mutex);
  // What the commit `commit` closes, taken when it is accepted here. A bounded number wait, the oldest let go.
  void await_closed(const Hash256& commit, HeadClock closed) DANNAN_EXCLUDES(_mutex);
  // Lets go of every author that is neither in `wanted` nor in an accepted head's clock; of none while a head
  // cannot be read.
  void trim_facts(const HeadClock& wanted) DANNAN_EXCLUDES(_mutex);
  // Writes the statement durably where it has changed since it was last written: at a collector's pass and at a
  // clean stop, never by a commit. A failure is logged and tried again at the next call. Waits as author_waits.
  void keep_facts() DANNAN_EXCLUDES(_facts_file_mutex, _mutex);

  std::optional<HistoryEntry> history_entry(const Hash256& hash) const DANNAN_EXCLUDES(_mutex);
  std::optional<HistoryLinks> history_links(const Hash256& hash) const DANNAN_EXCLUDES(_mutex);
  bool history_contains(const Hash256& hash) const DANNAN_EXCLUDES(_mutex);
  // `hash` as a whole body, for a peer to re-anchor a head it cannot reconstruct;
  // nothing if this replica cannot materialise it either.
  std::optional<HistoryEntry> full_history_record(const Hash256& hash) const DANNAN_EXCLUDES(_mutex);
  // Live repair: appends a whole `entry` as a new anchor, indexed over a frame that
  // will not replay (opening prefers the whole frame). False if `entry` is not a
  // valid whole record.
  bool reanchor_history(const HistoryEntry& entry) DANNAN_EXCLUDES(_mutex);
  // Accepted heads flagged as not reconstructable, for the live-repair driver.
  std::vector<Hash256> unreconstructable_heads() const DANNAN_EXCLUDES(_mutex);

  // Sets an accepted head aside; false when it is the only head not set aside, as
  // a node always keeps a head to work on. A set-aside is this run's alone (R8);
  // only when it first happened persists.
  bool set_aside(const Hash256& hash, uint64_t now_unix_ms) DANNAN_EXCLUDES(_mutex, _durable_mutex);
  // Drops every head set aside for `horizon`, and returns how many went.
  size_t expire_set_aside(uint64_t now_unix_ms, std::chrono::milliseconds horizon) DANNAN_EXCLUDES(_mutex, _durable_mutex);
  void clear_set_aside() DANNAN_EXCLUDES(_mutex, _durable_mutex);
  // The highest generation among heads set aside, zero when none. atomic_waits.
  uint64_t set_aside_generation() const noexcept { return _set_aside_generation.load(std::memory_order_acquire); }
  // accepted_heads() without those set aside.
  std::vector<Record> usable_heads() const DANNAN_EXCLUDES(_mutex);
  std::vector<HeadIdentity> usable_head_identities() const DANNAN_EXCLUDES(_mutex);
  // Moves whenever the head set or what is set aside may have changed: a reader
  // that sees it unchanged holds a current answer. atomic_waits.
  uint64_t heads_revision() const noexcept { return _heads_revision.load(std::memory_order_acquire); }

  // Takes a peer's history entry, checked against its hash; idempotent. False for
  // one that does not hold, and for more than merge_parents_limit parents.
  bool import_history(const HistoryEntry& entry) DANNAN_EXCLUDES(_mutex, _durable_mutex);
  // Stores a commit, as a delta when one is given and its parent is here. A stored
  // commit is not yet a head.
  bool store_commit(const Record& record, std::span<const uint8_t> delta = {}) DANNAN_EXCLUDES(_mutex, _durable_mutex);
  // Accepts a stored commit under a certificate, and moves the heads as it says.
  // `heads_changed` is decided under the lock, so announce from it rather than by
  // comparing copies. A held head under a certificate adding nothing costs a lookup.
  // `behind_by_clock`: the head offered was let go because a held head's clock covers its, and no held head's history
  // reaches it. True is still returned, but this replica cannot say it holds that commit.
  // A head whose clock shows this node's author above the last number it reserved was made after a backup this
  // directory was put back from: where restores are looked for, the mark and a new author come before the head is taken.
  bool accept_commit(const Acceptance& acceptance, bool* heads_changed = nullptr, bool* behind_by_clock = nullptr) DANNAN_EXCLUDES(_mutex, _durable_mutex);
  // What became of a commit this node made.
  enum class Own : uint8_t {
    taken,          // As accept_commit's true.
    refused,        // As its false.
    author_left,    // Not taken: the number it bears is another commit's, or may be. Make it again under the next number.
    parent_passed,  // Not taken: another held head has its parent behind it. Make it again on that one, under the same number.
  };
  // As accept_commit, for a commit made here under `dot` and not yet taken. Nobody else has had that number from this
  // node, so a head whose clock alone covers it shows a restore too. Without a look for restores, as accept_commit.
  // The parent is judged under the same lock that takes the commit, so no head read here meanwhile is left beside it.
  Own accept_own_commit(const Acceptance& acceptance, const Dot& dot, bool* heads_changed = nullptr) DANNAN_EXCLUDES(_mutex, _durable_mutex);
  // Whether this node no longer writes as `author`.
  bool has_left(const NodeId& author) const DANNAN_EXCLUDES(_mutex);
  // A head here covers `dot`, which this node reserved and no commit of its own has used: that shows a restore. Takes
  // a new author if `dot`'s is still the current one; false, and nothing done, where restores are not looked for.
  bool leave_author_of(const Dot& dot) DANNAN_EXCLUDES(_mutex);

  std::vector<Acceptance> accepted_head_certificates() const DANNAN_EXCLUDES(_mutex);
  // A head that cannot be reconstructed is excluded for its cooldown, not thrown.
  std::vector<Record> accepted_heads() const DANNAN_EXCLUDES(_mutex);
  std::optional<Acceptance> acceptance(const Hash256& hash) const DANNAN_EXCLUDES(_mutex);
  bool history_is_ancestor(const Hash256& ancestor, const Hash256& descendant) const DANNAN_EXCLUDES(_mutex);
  std::optional<Hash256> history_common_ancestor(const Hash256& left, const Hash256& right) const DANNAN_EXCLUDES(_mutex);
  // Whether `left` and `right` show one dot issued twice, a snapshot reverted (keep-both design
  // section 12): a commit that is not a merge, in either's history and not an ancestor of the other
  // by its links, raised an entry the other's clock covers. A commit whose place this node cannot
  // tell, its parent's state gone or the other's ancestry cut above it, proves nothing. Where the
  // entry is this node's own author's, the author is turned, as accept() does for its own commit.
  bool forked(const Hash256& left, const Hash256& right) DANNAN_EXCLUDES(_mutex);
  std::optional<Record> historical(const Hash256& hash) const DANNAN_EXCLUDES(_mutex);
  // The record and state at `hash`, one reconstruction at a time; a miss holds one
  // state and one delta body at a time, and caches only the result.
  std::shared_ptr<const Materialization> materialized(const Hash256& hash) const DANNAN_EXCLUDES(_mutex, _compute_mutex);
  ReplicaDiagnostics diagnostics() const DANNAN_EXCLUDES(_mutex);

  // Checkpoints and empties the journal past 128 records or 8 MiB.
  void compact() DANNAN_EXCLUDES(_mutex, _durable_mutex);
  // How long a cut keeps a commit stored here and never accepted, by default: the exchange passes its own.
  static constexpr std::chrono::milliseconds default_unaccepted_kept{std::chrono::minutes(31)};
  // Re-roots history at the sole accepted head once it is the committed record and
  // a threshold is met. Never with two heads. Each node does so alone. A commit stored and not
  // in the committed head's ancestry (an offer whose accept has not come, a second writer's
  // sibling) is carried past the root as a whole entry until it has been stored longer than
  // `keep_unaccepted` on the steady clock; then it goes, and is logged. A cut that would leave the
  // history no shorter is not made.
  bool compact_history_if_safe(size_t record_threshold = 256, uint64_t byte_threshold = 64ULL * 1024 * 1024,
                               std::chrono::milliseconds keep_unaccepted = default_unaccepted_kept) DANNAN_EXCLUDES(_mutex, _durable_mutex);

 private:
  struct HistoryIndexEntry {
    uint64_t generation = 0;
    Hash256 previous{};
    Hash256 hash{};
    bool previous_known = false;
    std::vector<Hash256> merge_parents;
    HistoryEntry::Body body = HistoryEntry::Body::full;
    uint64_t file_offset = 0;
    uint64_t frame_bytes = 0;
    // When this node stored it, on the steady clock; what retires one never accepted.
    dannan::contract::TimePoint stored_at{};
  };
  struct MaterializedEntry {
    std::shared_ptr<const Materialization> value;
    uint64_t last_used = 0;
    uint64_t bytes = 0;
  };
  struct Author {
    NodeId id{};
    // Highest sequence handed out, and highest this node has had accepted.
    uint64_t reserved = 0;
    uint64_t accepted = 0;
    // Earlier ids of this node, newest first.
    std::vector<NodeId> past;
    // The last put number that may have been given under `id`, and those of `past` that gave any.
    uint64_t put_end = 0;
    std::set<NodeId> past_putters;
  };
  // Declared first in a function that may change the head set, so the revision
  // moves once the change is in place and any lock released.
  struct RevisionBump {
    std::atomic_uint64_t& revision;
    explicit RevisionBump(std::atomic_uint64_t& to) : revision(to) {}
    ~RevisionBump() { revision.fetch_add(1, std::memory_order_release); }
  };

  void open(std::optional<Record> seed) DANNAN_REQUIRES(_mutex);
  std::optional<Record> valid_seed(const std::optional<Record>& seed) const;
  void set_committed_locked(Record record) DANNAN_REQUIRES(_mutex);
  void pause_walk() const;
  void replace_file(const std::filesystem::path& path, std::span<const uint8_t> bytes) const;
  bool valid_record_counted(const Record& record) const;
  State decode_counted(std::span<const uint8_t> payload) const;
  Bytes encode_after_counted(std::span<const uint8_t> delta, const State& state) const;
  State apply_delta(const State& parent, std::span<const uint8_t> delta) const;
  std::shared_ptr<const Materialization> make_materialization(Record record, State state) const;
  std::vector<Hash256> record_parents(const Record& record) const;

  void persist_checkpoint(const Record& record);
  std::optional<Record> load_checkpoint() const;
  void load_journal() DANNAN_REQUIRES(_mutex);
  Bytes encode_history_frame(const HistoryEntry& entry) const;
  HistoryEntry read_history_entry(const HistoryIndexEntry& index) const;
  // Stamped as stored now, on the steady clock: a reopen stamps every entry again.
  HistoryIndexEntry index_history_entry(const HistoryEntry& entry, uint64_t file_offset, uint64_t frame_bytes) const;
  // Writes a frame at `at`, where the history's good bytes end: what a write that failed left past it
  // is cut off first. One that fails leaves nothing, if the disk lets it be cut, and the next write
  // cuts it otherwise. Logged once when writes begin to fail, and once when one is good again.
  void write_history_frame(std::span<const uint8_t> bytes, uint64_t at) const;
  void append_history(const HistoryEntry& entry) DANNAN_REQUIRES(_mutex);
  void load_history() DANNAN_REQUIRES(_mutex);
  void load_heads() DANNAN_REQUIRES(_mutex);
  void persist_heads_locked() DANNAN_REQUIRES(_mutex);
  void ensure_history_root(const Record& record) DANNAN_REQUIRES(_mutex);
  void adopt_committed_head_locked() DANNAN_REQUIRES(_mutex);
  bool prune_accepted_heads_locked() DANNAN_REQUIRES(_mutex);
  // How one accepted head was found to be behind another: by the links between them, or by their
  // clocks alone, where the links that would say are cut. Only the first is proof.
  enum class Behind : uint8_t { no, by_history, by_clock };
  Behind accepted_head_is_ancestor_locked(const Hash256& ancestor, const Hash256& descendant) const DANNAN_REQUIRES(_mutex);
  bool acceptance_matches_record_policy_locked(const Acceptance& acceptance, const Materialization& materialization) const DANNAN_REQUIRES(_mutex);
  void refresh_materialized_head_locked() DANNAN_REQUIRES(_mutex);
  // The head refreshed in memory; when the committed head moved, the journal is
  // emptied and the record returned for the caller to write as the checkpoint
  // after releasing the replica's mutex, so no reader waits on a checkpoint write.
  std::optional<Record> refresh_materialized_head_deferred_locked() DANNAN_REQUIRES(_mutex);
  bool refresh_materialized_head_in_memory_locked() DANNAN_REQUIRES(_mutex);
  void note_set_aside_locked() DANNAN_REQUIRES(_mutex);
  void load_set_aside_since_locked() DANNAN_REQUIRES(_mutex);
  void persist_set_aside_since_locked() DANNAN_REQUIRES(_mutex);
  void load_author_proofs_locked() DANNAN_REQUIRES(_proofs_mutex);
  void drop_author_proofs() const;
  void load_facts() DANNAN_EXCLUDES(_facts_file_mutex, _mutex);
  void drop_facts() const;
  // Accepted here, or behind an accepted head by the links between them.
  bool known_here_locked(const Hash256& head) const DANNAN_REQUIRES(_mutex);
  std::vector<HeadIdentity> accepted_identities_locked() const DANNAN_REQUIRES(_mutex);
  // After any change of the head set: the facts are said beside the heads that stand now, or forgotten where one
  // they were learnt beside is no longer known.
  void restate_facts_locked() DANNAN_REQUIRES(_mutex);
  // `closed` is true beside heads known here.
  void raise_facts_locked(const HeadClock& closed) DANNAN_REQUIRES(_mutex);
  // `commit` is known here now: what waits for it is taken.
  void take_waiting_closed_locked(const Hash256& commit) DANNAN_REQUIRES(_mutex);
  HistoryEntry history_for_current(std::span<const uint8_t> delta = {}) DANNAN_REQUIRES(_mutex);
  // The cached value for `record`, decoded and cached if it has none.
  std::shared_ptr<const Materialization> cache_materialization_locked(const Record& record) const DANNAN_REQUIRES(_mutex);
  // The cached value for `value`'s record, else `value`, cached if it fits: only
  // current and committed are pinned; over budget and unpinned it is returned uncached.
  std::shared_ptr<const Materialization> cache_materialization_locked(std::shared_ptr<const Materialization> value) const DANNAN_REQUIRES(_mutex);
  std::shared_ptr<const Materialization> materialized_locked(const Hash256& target) const DANNAN_REQUIRES(_mutex);
  std::optional<Record> historical_locked(const Hash256& target) const DANNAN_REQUIRES(_mutex);
  // `cut`, where the answer is no, says that a link this replica does not hold could still lead to
  // `ancestor`: an entry above it names a parent that is not here.
  bool history_is_ancestor_locked(const Hash256& ancestor, const Hash256& descendant, bool may_pause, bool* cut = nullptr) const DANNAN_REQUIRES(_mutex);
  std::optional<Hash256> history_common_ancestor_locked(const Hash256& left, const Hash256& right) const DANNAN_REQUIRES(_mutex);
  void reset_checkpoint(const Record& record) DANNAN_REQUIRES(_mutex);
  void reset_checkpoint_journal_locked() DANNAN_REQUIRES(_mutex);
  void recover_from_seed(const Record& seed, const std::string& reason) DANNAN_REQUIRES(_mutex);
  void load_author_locked(const NodeId& node, const HeadClock& head_clock) DANNAN_REQUIRES(_mutex);
  void persist_author_locked() DANNAN_REQUIRES(_mutex);
  // Reads the author's record where there is one that can be read; false otherwise, and none is made.
  bool read_author_locked() DANNAN_REQUIRES(_mutex);
  void take_author_locked(const NodeId& next) DANNAN_REQUIRES(_mutex);
  void rotate_author_locked(std::string_view why) DANNAN_REQUIRES(_mutex);
  // The constructor's look at whether this directory is a copy put back, before anything else in it.
  void settle_own_files(bool fresh) DANNAN_EXCLUDES(_mutex);
  std::optional<NodeId> recorded_author_locked() DANNAN_REQUIRES(_mutex);
  void follow_author_locked(const NodeId& next) DANNAN_REQUIRES(_mutex);
  // The mark of a restore that a peer's head showed, and the new author, both durable. Throws where they cannot be kept.
  void leave_restored_author_locked() DANNAN_REQUIRES(_mutex);
  // accept_commit and accept_own_commit; `own` is the number of a commit made here and not yet taken.
  Own accept(const Acceptance& input, const Dot* own, bool* heads_changed, bool* behind_by_clock) DANNAN_EXCLUDES(_mutex, _durable_mutex);
  // Arms the cooldown, logs once per episode, and returns the diagnosis.
  std::string flag_unreconstructable_locked(const Hash256& hash, dannan::contract::TimePoint now, std::string_view context) const DANNAN_REQUIRES(_mutex);
  // Walks the delta chain and names the first break.
  std::string diagnose_unreconstructable_locked(const Hash256& hash) const DANNAN_REQUIRES(_mutex);

  static constexpr std::chrono::seconds unreconstructable_retry_cooldown{30};

  const std::filesystem::path _checkpoint_path;
  const std::filesystem::path _journal_path;
  const std::filesystem::path _history_path;
  const std::filesystem::path _heads_path;
  const std::filesystem::path _author_path;
  // Present from the moment the head set is replaced until the next mutation takes
  // a new author id.
  const std::filesystem::path _author_chain_broken_path;
  const std::filesystem::path _set_aside_path;
  const std::filesystem::path _author_proofs_path;
  const std::filesystem::path _facts_path;
  const std::filesystem::path _recovery_path;
  const std::shared_ptr<const domain::StorageKey> _content_key;
  const std::shared_ptr<const domain::StorageKey> _local_key;
  const ReplicaMagics _magics;
  const Bytes _checkpoint_aad;
  const Bytes _journal_aad;
  const Bytes _history_aad;
  const Bytes _heads_aad;
  const Bytes _author_aad;
  const Bytes _set_aside_aad;
  const Bytes _author_proofs_aad;
  const Bytes _facts_aad;
  const std::shared_ptr<const Codec> _codec;
  const Record _genesis;
  const bool _accept_pristine_genesis_authority;
  const uint64_t _materialized_limit_bytes;
  const std::function<std::unique_ptr<TreeNodeStore>()> _tree_store;
  const dannan::contract::TimeSource& _time;
  dannan::storage::FileSystem& _files;
  const dannan::status::ScopedLogger _logger;
  const TreePause _pause;
  CostCounters* const _costs;
  const std::function<void(const std::filesystem::path&, std::string_view)> _replace_file;
  const std::function<std::unique_ptr<std::istream>(const std::filesystem::path&)> _history_reader;
  // Its lock is taken inside _mutex.
  OwnFiles _own_files;

  // Serialises durable mutations whose history append and fsync run without
  // _mutex; held across them.
  mutable dannan::contract::IoMutex _durable_mutex DANNAN_ACQUIRED_BEFORE(_mutex);
  // Serialises cache-miss computation without blocking _mutex; held across history
  // reads and a replay's tree work.
  mutable dannan::contract::IoMutex _compute_mutex DANNAN_ACQUIRED_BEFORE(_mutex);
  // Held across journal resets, heads writes and their syncs, and history reads.
  mutable dannan::contract::IoMutex _mutex;
  // Held across the proofs' file; taken alone.
  mutable dannan::contract::IoMutex _proofs_mutex;
  // As the file holds them, once it has been read.
  std::optional<AuthorProofs> _author_proofs DANNAN_GUARDED_BY(_proofs_mutex);
  // Held across the facts' file.
  mutable dannan::contract::IoMutex _facts_file_mutex DANNAN_ACQUIRED_BEFORE(_mutex);
  // As the file holds them.
  std::optional<Facts> _facts_kept DANNAN_GUARDED_BY(_facts_file_mutex);
  std::optional<Facts> _facts DANNAN_GUARDED_BY(_mutex);
  // What commits not accepted here yet would close, the oldest first.
  std::deque<std::pair<Hash256, HeadClock>> _waiting_closed DANNAN_GUARDED_BY(_mutex);

  Record _current DANNAN_GUARDED_BY(_mutex);
  Record _committed DANNAN_GUARDED_BY(_mutex);
  // _committed.generation, readable without the mutex.
  std::atomic_uint64_t _committed_generation{0};
  std::map<Hash256, HistoryIndexEntry> _history DANNAN_GUARDED_BY(_mutex);
  std::map<Hash256, Acceptance> _accepted_heads DANNAN_GUARDED_BY(_mutex);
  // Accepted heads this node cannot merge with its own now, with their generations.
  // They stay accepted and are still offered to peers, but never become committed.
  std::map<Hash256, uint64_t> _set_aside DANNAN_GUARDED_BY(_mutex);
  // When each head was first set aside, on this node's wall clock; kept across
  // restarts, so a head whose content never arrives is dropped after the horizon.
  std::map<Hash256, uint64_t> _set_aside_since DANNAN_GUARDED_BY(_mutex);
  bool _set_aside_since_loaded DANNAN_GUARDED_BY(_mutex) = false;
  std::atomic_uint64_t _set_aside_generation{0};
  mutable std::atomic_uint64_t _heads_revision{1};
  // Per head, when a broken head may be tried again, so callers that catch and
  // retry cannot spin. Meanwhile the head is treated as absent.
  mutable std::map<Hash256, dannan::contract::TimePoint> _unreconstructable_retry_at DANNAN_GUARDED_BY(_mutex);
  std::optional<HistoryEntry> _pending_history DANNAN_GUARDED_BY(_mutex);
  bool _author_loaded DANNAN_GUARDED_BY(_mutex) = false;
  Author _author DANNAN_GUARDED_BY(_mutex);
  // Shared with each number given: a hold may outlive this. Its lock nests inside _mutex.
  const std::shared_ptr<PutNumbers> _puts = std::make_shared<PutNumbers>();
  size_t _journal_records DANNAN_GUARDED_BY(_mutex) = 0;
  uint64_t _journal_bytes DANNAN_GUARDED_BY(_mutex) = 0;
  size_t _history_records DANNAN_GUARDED_BY(_mutex) = 0;
  uint64_t _history_bytes DANNAN_GUARDED_BY(_mutex) = 0;
  // A history write failed and none has been good since.
  mutable std::atomic_bool _history_failing{false};
  bool _recovery_required DANNAN_GUARDED_BY(_mutex) = false;
  // True only inside the constructor, where a pause under the mutex abandons
  // nothing: the replica never existed.
  bool _opening DANNAN_GUARDED_BY(_mutex) = true;
  mutable std::map<Hash256, MaterializedEntry> _materialized DANNAN_GUARDED_BY(_mutex);
  mutable uint64_t _materialized_clock DANNAN_GUARDED_BY(_mutex) = 0;
  mutable uint64_t _materialized_bytes DANNAN_GUARDED_BY(_mutex) = 0;
  mutable std::atomic_uint64_t _historical_requests{0};
  mutable std::atomic_uint64_t _historical_reconstructions{0};
  mutable std::atomic_uint64_t _historical_deltas_applied{0};
  mutable std::atomic_uint64_t _cache_hits{0};
  mutable std::atomic_uint64_t _cache_misses{0};
  mutable std::atomic_uint64_t _cache_evictions{0};
  std::atomic_uint64_t _persistence_writes{0};
  std::atomic_uint64_t _persistence_bytes{0};
  std::atomic_uint64_t _persistence_failures{0};
  std::atomic_uint64_t _unknown_forms{0};
  std::atomic_uint64_t _unheld_accepts{0};
};

}  // namespace dagda::heads
