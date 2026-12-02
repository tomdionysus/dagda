# The nanny-code audit, 2026-11-29

The maintainer's ruling (2026-11-29), applied to Dannan first (`../dannan/TODO/2026-11-29-nanny-audit.md`): no
nanny code. A library refuses, restricts or decides policy for its caller only where a protocol or safety
invariant requires it; anything else that limits what a caller can do is an option the caller sets, with a
permissive default. "If it needs to be secure, give options for it to be secure."

Dannan's test, used here for every item:
1. Would anything break for anyone but this caller if it chose otherwise (correctness, consensus or merge
   safety, the wire, authentication, another node)? Then it is an invariant and stays. Only the caller's own
   node, by its own choice: policy, so an option.
2. A bound on untrusted input (a peer, a disk record) stays, as a decode bound, never applied to what the
   caller itself chose.
3. Silently changing what the caller asked for is always wrong: take it as given, or refuse loudly.

The whole tree was read by four reviewers (store/; heads/; ledger/ lease/ domain/ contract/ detail/; node,
context, migrate/, tools/ and the installed fixtures). Each item: where, what it does, the option that replaces
it, default in brackets. "(Macha)" marks what exists for Macha's behaviour, which Macha's port may still need.

## A. Refusals a caller cannot get past (worst first)

1. store/storage_server.cpp:238-239, distributed_store.cpp:3711-3715 and :2119: room is judged by a whole extent,
   not by the object's size, so a peer with less than 16 MiB free is never sent a 100-byte record. Small values
   are first-class (Lugh, Lir, Louhi). -> judge by the object's size [object size]; `room_by_extent` [false].
2. lease/lease_table.h:56, claimed_collection.h:229 and :237: the lease table holds at most 65536 records, every
   scope's leases and a week of tombstones in one space; past it every lease commit throws, so the cluster loses
   leases. -> a cluster-wide `max_records` recorded in the lease space, read by encoder and decoder [far higher].
3. context.cpp:28, :41: every blocking contract call throws "completion did not arrive" at deadline + 5 s of the
   real clock, while the deadline runs on the node's clock: on a stepped or slow node clock a call within its
   deadline is reported failed. -> wait for the completion, which the deadline already guarantees;
   `completion_margin` [none], or measured on the node's clock.
4. heads/register_map.h:246-248, .cpp:253-261: a register's value (64 KiB), refs (4096) and key (8192 bytes) are
   fixed; the tree always takes the default limits. -> `RegisterForm::value_max_bytes`, `refs_max`,
   `key_max_bytes`, recorded in the head so writers and decoders of a space read one value [as now].
5. heads/register_map.cpp:789-797: a node that opened the map with another `RegisterForm` cannot even read the
   space; only writes need the form to match (:567). -> reads use the form the head records.
6. store/distributed_store.cpp:3203-3205: the link estimate is silently capped at 10 Gbit/s, so repair's credit
   can never use a faster link. -> `max_link_bps` [none]; the fourfold step per sample stays the guard.
7. store/distributed_store.h:538, :543: `put_here` and `put_deferred_here` take no WriteOptions: always persisted,
   always this node's principal, no deadline. -> take WriteOptions [as now]. (Macha's forms)
8. lease/lease_space.cpp:296: a lease key (scope, NUL, name) is capped at 4096 bytes, the error naming only the
   name. -> a cluster-wide option read by setter and decoder [4096]; the message names the whole key.
9. lease/lease_table.h:57: lease tombstones kept a fixed 7 days. -> `retention` in the lease spec [7 days].
10. heads/register_map.cpp:725: a tombstone window of 0 refused. -> accept 0 and up.
11. node.cpp:1151: `gc_interval` silently raised to `interval` (rule 3). -> taken as given.
12. node.cpp:686, 857, 884, 917, 963, 974: GC, rebalance, claims compaction, truncation, packs and scrub never run
    while foreground or loader work is present; `busy_bandwidth_fraction` changes nothing for them. ->
    `MaintenanceOptions::yield_to_foreground` [true]. (Macha, law 2: whether the law binds every hosted system
    is the maintainer's question below.)
13. store/data_work.cpp:70 (through AdmissionOptions): a zero foreground reserve, or one equal to capacity,
    refused; a starvation preference, not a deadlock invariant (Dannan's A14). -> allowed [as configured].
    (Macha)
14. store/local_store.cpp:116: a backend limit of 0 refused, while `StorageBackendOptions::limit` defaults to 0,
    so a defaulted backend goes offline. -> 0 means unlimited, bounded by `reserve_free`.
15. store/distributed_store.cpp:1052: an ephemeral write always continues as `replicated` in the background. ->
    `ephemeral_background_level` [replicated].
16. node.cpp:216-223: with heads on, a node is refused while Macha's unmoved metadata or seed exists. ->
    `refuse_unmoved_metadata` [the maintainer's question below]. (Macha)
17. ledger/retention.cpp:305-307, :320-321: no way to accept lost retention claims short of deleting files;
    refusing by default is right (discipline 3). -> `accept_lost_claims` [false].
18. store/storage_pool.cpp:362-372: a backend directory holding files but no marker refused (data safety). ->
    `adopt_non_empty` [false].
19. migrate/heads_metadata.cpp:370-374: the metadata pass refused when free space cannot be read, and a 1 MiB
    margin demanded; a run that runs out of space is crash-safe and finished by a second. -> `check_space`
    [true], `space_margin` [1 MiB], `--no-space-check`; unreadable free space a warning.
20. migrate/migrate.cpp:48, :149: a key refused if the first 8 records to fail include none that opens, so a disk
    whose first 8 records are damaged refuses a good key. -> `probe_limit` [8], `--probe-limit`.
21. tools/dagda_migrate.cpp:125: an empty passphrase refused (Dannan's A15 accepts one). -> accepted.
22. The installed fixtures override what a test chose: cluster.h:534 (`exchange.dead_after`), :518
    (`store.admission_wait`), cluster.h:589-598 and sim_nodes.h:294-300 (custody, certificate and
    `use_cluster_key` always forced, after the test's own hook in SimStore, so no certificate-only node);
    cluster.h:565-583 builds NodeConfig with no hook. -> configure hooks for NodeConfig and NodeOptions that run
    last; `use_cluster_key` [true].
23. dagda-migrate has no flags for `progress_every` [4096], `batch_records` [256] or a key probe alone. -> flags.
24. Question for the maintainer, not judged: storage_key.cpp:29-32 refuses a store with no custody (ledgers are
    always sealed, the v19 decision), and wrap.cpp:154-156 refuses a wrap advert without a node certificate.
    Both are arguable invariants; sealing at rest could be an option under "give options for it to be secure".

Judged not nanny code: `Policy::replicas` refused at open (space.cpp:45-59) is an honest "not built yet"; opening
it would run as every-node under a replicas label. Its public constructor could be hidden until L2 lands.

## B. Hard-coded values (to options, current values as defaults)

- **An option the code ignores:** `DistributedStoreOptions::write_copies` (distributed_store.h:282) no longer sets
  the replicated floor, a majority of the set since 2026-11-15 (:1088-1091); it is only `retain_data`'s claim
  floor (:2781). Rename it to what it does, or honour it.
- **One `ExchangeOptions` for every space** (spaces.h:94, spaces.cpp:154, :165): a hosted system cannot set its
  own space's write copies, view TTL, call deadline, truncation or backoffs; Lugh's small records get Macha's
  tuning. -> `SpaceSpec::exchange` [the node's].
- heads/: owed claims bound 32 MiB (space.h:465); `RegisterMap::commit` always 8 retries (register_map.cpp:783),
  1 ms between attempts (space.cpp:473, Macha); `unacceptable_cooldown` 30 s and the history window 8
  (exchange.cpp:36, :39); the formation settle reusing `dead_after` (:1347); the replica's unreconstructable
  cooldown 30 s (replica.h:312), 64-entry materialization cache (replica.cpp:1163), full anchor every 256
  (Macha), journal checkpoint 128 records or 8 MiB (Macha); node-local compaction at a quarter (spaces.cpp:259);
  the majority's count fixed at active/2+1 (space.cpp:349, exchange.cpp:663) -> `confirm_copies {majority, all,
  n}` [majority].
- store/: repair retries (1 s first, 600 s cap, 4096 retries after which an object is silently not rescheduled,
  sample 32, skip budget 65536, distributed_store.cpp:701-706); prompt replication's two copies and 5 attempts
  (:2117-2126, :2076); the link estimate's sample floor and EWMA (:3199-3207); delete fan-out 16 (:3109);
  CONTROL probe batch 4096 and put window (:2895, :2917); `call_all`'s 5 s margin (:154); repair's five-second
  burst and the pool less four extents (repair.cpp:114-116); the claim walk charging a whole extent per restore
  whatever the size (repair.cpp:31, :38); pinned trie snapshots 4 for 2 min (storage_server.h:185, peer-facing:
  options, kept as bounds); ReplicaSelector's 100 ms, 500 ms penalty, alpha 0.2, 8 failures; the arbiter's
  25 ms and 100 ms polls; the disk monitor's 1/16 weight; the control store's 500 ms durability window, not
  settable (local_store.cpp:131); the presence walk's 1 s to 5 min backoff; file modes 0600; the pool's 8-record
  key probe; WriteBehind's 8 MiB window (constructor only); ClaimLocks' 64 stripes and 65536 ids (Macha).
- ledger/: sightings saved every 30 s (collector.cpp:66); retention's 64 MiB compaction, 65536 ids a frame,
  checkpoint at 8192 objects or 4 MiB (Macha), scan page 256, release scan max(budget x 128, 8192), the trie
  cache's fixed 3/4 DATA split, `checkpoint_bytes` and `rewrite_floor_bytes` never passed to the tries; the same
  split in reference counts; the claim walk's 16 claims a step; page sizes and pause cadences.
- node: the held ledgers' verify at 4 directories a second, 0.25 busy, banked to 256, 65536 forced, a day's rest
  (node.h:258, node.cpp:1005, :1023, Macha); claims compacted past 4096 (Macha); rebalance and scrub steps of 64;
  the local burst of 5 s of the link (Macha).
- fixtures and tools: the cluster's 4 io threads, 250 ms CoarseTime poll, 1 s connect timeout, version string,
  custody passphrase and costs; SimStore's fixed CA epoch and 10 min close bound; tools/ci.sh's fixed Dannan URL.

## D. Missing bounds and checks (the opposite of nanny code: bugs, fixed as bugs)

Status (2026-11-30): items 1 to 10 fixed on `feature/audit-bugs` for 0.5.1, each with a case; 11 noted, not fixed.
Found while fixing them, and left for later: a hostile tree whose branches share child nodes can still make the
unbounded `stats` and collector walks do exponential work; `encode_clock` does not refuse a zero sequence, which decode
does; dagda/store/availability.cpp and control_objects.cpp still wait in Dannan's `call_and_wait`, which a stop does not
cancel (the maintenance thread's survey, bounded by its call's no-progress window).

1. ledger/trie_diff.cpp:45-85 (used by store/availability.cpp:57-98): a peer controls a trie diff's work, no
   budget on prefixes or rounds (a peer reporting a distinct hash and a high count in every slot fans the descent
   out 256 ways a level to depth 31); and a peer's records are never checked to lie under the prefix asked, so a
   peer can claim to hold any id this node lacks, hiding objects that are really unavailable from repair. ->
   check each record against its prefix (invariant); a per-peer prefix budget (option).
2. ledger/sealed_journal.cpp:154-158: replay truncates at the first authenticated frame `apply` refuses, not only
   at torn ones; for retention (retention.cpp:262-299) a frame from a newer writer drops every later claim with a
   warning, and GC may then delete claimed objects. -> refuse to open, as the marker rule does.
3. heads/register_map.cpp:300-310 with tree.cpp:120-141: a register's child ref sequence is read whole before its
   count is checked, with no depth or byte bound, so a peer's tree node can exhaust memory or the stack. -> pass
   the expected count into the read, stop past it, check levels descend. And `RegisterValues::shape()` (:344)
   does not check the count against `refs_max`.
4. heads/record.cpp:207 and :218: `decode_clock` refuses past 65536 origins but `encode_clock` checks nothing, and
   ExternalIdentity origins stay in the clock for good, so a node can commit a head it and its peers then refuse;
   likewise `TreeLimits::key_max_bytes` is checked by the reader only (tree.h:74). -> check on encode.
5. store/: `extent_size` is never checked against the wire's 128 MiB `max_object_bytes` (messages.h:83), and is
   configured three times with nothing checking they agree; `pack_threshold` is never checked against the 128 MiB
   pack payload limit (local_format.h:70), so records past it are written and then read as damage at the next
   open: data loss. -> check at construction, one figure for the extent.
6. store/distributed_store.cpp:2763: a retention claim of more than 1,000,000 ids is sent whole and every peer
   refuses it (messages.h:86). -> split at `max_retain_batch`.
7. ledger/retention.cpp:405-413, :459-469: a release or prune budget above about 131k ids writes one journal frame
   past the 4 MiB limit and throws every pass. -> split by `retain_ids_per_frame`, as `retain_batch` does.
8. ledger/object_trie.cpp:466-477: trie writes split by count, not bytes; values near `value_max` could pass 4 MiB
   after earlier frames were synced. Not reachable today. -> split by bytes.
9. lease/fence.cpp:27-38: EpochFence keeps an entry for every name it is shown, unbounded if names come from
   peers. -> a bound or eviction.
10. node.cpp:486-488: `maintenance/scrub.next` read from disk unchecked; a corrupt far-future date stops scrubbing
    silently. -> cap at now + scrub_interval, with a warning.
11. heads/replica.cpp:1549-1551: orphan records from a scoped, authenticated peer stored with no bound before
    truncation. Low risk; noted.

## Kept: genuine invariants

- Wire and disk bounds on untrusted bytes: every message bound in store/messages, trie node and wire limits,
  retention's decode limits, the claimed-collection counts, wrap decode limits, record and clock decode limits,
  the journal and node-pack frame limits, the 128 MiB pack payload on replay.
- Merge purity (H8): a form mismatch fails the merge; a merge names exactly its secondary; a mutation may not
  change policy or floor (R2); writes under another form refused.
- Leases: the lease order and the epoch fence; a proposal below another holder's epoch not committed; majority
  commits; unconfirmed claims hidden; no NUL in a scope.
- Admission and authentication: HLC admission of a peer's head; Identity::verify before every store, claim and
  delete; scope checks (H29); a joiner never forms alone; the deterministic founder.
- Data integrity and durability: hash mismatches refused; replies checked against id and hash; epochs on
  tickets; barrier failures latched; the backend marker's node, domain, token and key; v18 disks refused with a
  pointer to dagda-migrate; duplicate backends refused.
- GC safety (L17-L22): no destructive use of an inventory rebuilt this pass; no incomplete release published; a
  behind generation shuts the gates; claims rechecked before a delete; the orphan floor; nothing collected
  without a reachability provider; the retention marker refusal by default (discipline 3).
- Laws 1, 3 and 4: control work never in the DATA arbiter; at least one device slot; background trickles under
  pressure; a positive no-progress window (no wait without a deadline).
- The contract: exact Dannan contract match; the frozen-to-current version range; positive deadlines; the executor
  rule; custody and the node-local key; one dagda::Node per Dannan node, registered before it starts.
- The migration: every refusal before the first write; part-way markers refused; node ids never minted; only
  domain v1 goes back; the 64 MiB frame bound on disk input.
- Node-local anti-rollback (spaces.cpp:222-225), as Dannan's counter; a blind node never opens objects.
