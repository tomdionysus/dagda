# Dagda - Active Work

Last updated: 2026-12-01. `COMPLETED.md` is the record.

## Resume here (handoff, 2026-12-01 evening, for a fresh session after /clear)

Context budget (the maintainer, 2026-12-01): before a session's context passes about 200k tokens, write this
handoff again and ask the maintainer for a /clear with an interactive question.

Nothing of Dagda's runs on the cluster; no claims held. The main checkout is on `feature/caught-up`; worktrees under
`build/`: `wt-develop` (on `feature/docs-backfill`), `wt-health` (on `feature/store-health`). Every branch below is
pushed.

**The branches, in the order they land** (each squashed onto develop when gated; tags are the maintainer's):
0. **0.5.1 gated and squashed onto develop (a152140, 2026-12-02)** on Dannan 0.13.0 (tagged by Dannan 2026-12-02):
   build node E, 1257 ran, 1185 passed, 71 skipped; the version case moved to minor 13 (3 of 3); a test double took 0.13.0's
   `Nodes::advertise` with a PeerBound. main brought to it on the maintainer's word; CI needed zlib1g-dev for Dannan
   0.13.0 (9f72886); hosted CI on main 9f72886 green (run 46795064296: asan, tsan, docs, check, coverage, release
   arm64 and x86-64, tidy). **Waits on the maintainer's annotated tag 0.5.1 on 9f72886**, then debs. Then
   tell Lir (its feature/retained waits; its list() finding is 0.5.1's 7e6bf4b), Manannan (wants debs on
   libdannan0.13), Ilmarinen, Macha. The branches below were made from 0.5.1 on 0.12.x: each repins to 0.13.0 (the
   version case and RosterNodes too) as it lands. Dannan's Boost 1.92.0 package comes with Dannan 0.14.0, not before.
   The caught-up storm case was corrected (0b0bdc2: answers held, bound two per round trip) and is not yet rerun.
1. (was) `feature/audit-bugs` = **0.5.1**, HELD for Dannan 0.13.0 (its TimeWait race). Dannan's 0.13.0 release gate was
   running at 20:30Z (ASan, TSan, fuzz on 5abc44a); Dannan will message when it is tagged. Then: repin to 0.13.0
   (CMake `DAGDA_DANNAN_MINIMUM`, debian/control `libdannan-dev (>= 0.13.0)`/`(<< 0.14~)`, `tools/ci.sh` DANNAN_TAG,
   CONTRIBUTING, README, CHANGELOG), release build and the suite on a Pi, squash onto develop, ask the maintainer
   about the tag; sanitizers run once as part of cutting it (hosted CI on the push to main), not before. Tell
   Ilmarinen and Macha when tagged.
2. `feature/caught-up` (0.6.0, contract 5): built and gated (suite 1197 passed, then HeadsCaughtUp 12 of 12 after
   the flake fix); merged with 0.5.1. Design `TODO/2026-12-01-caught-up.md`.
3. `feature/no-polls` (from caught-up): calls to peers waited on one condition; suite 1198 passed, 71 skipped.
4. `feature/no-advert-loop` (from no-polls): generation advertised on head moves, no thread; suite 1198, 71.
5. `feature/lease-release` (from no-advert-loop, contract 6, c538d89): release, take_over, absence per acquire,
   for Lir's wills; suite 1202 passed, 71 skipped; LeaseHeads 6 of 6; docs clean. Lir builds against it.
6. `feature/docs-backfill` (from develop, 4c4a94e): object_id, durability_ticket, remove, spaces, record, codec and
   distributed_store headers documented, on the docs gate, docs clean on build node B. Not yet compiled as a whole
   (comment-only, plus ClaimScope's enum laid out with docs): build it once before squashing. Next headers: repair.
7. `feature/store-health` (from develop): the pool's `health_changed` signal, `durability_failed()`, Dannan
   readiness checks `dagda.data`, `dagda.durability` and (32dca94) `dagda.control`, degraded while the CONTROL
   store's last put was refused for room (`LocalStore::space_refused()`, told on both edges). c63a06d passed on
   build node B (1235 ran, 1164 passed, 71 skipped) but carried a race: a pool report posted while the pool was still being
   made read `_data`; 32dca94 fixes it (the health hold names which store is open). 32dca94's release build and
   suite run on build node E (`/root/dagda-health`). Tests `Node.TheStoresHealthIsADannanReadinessCheckPushedAsThePoolChanges`,
   `StoreControlStore.AFullControlStoreTellsItsHealthOnBothEdges`.
8. `feature/caught-up` 9196cca (Lir's three points, answered 2026-12-02): `HeadsCaughtUp.AStormOfFreshQueriesAsksAPeerAtMostTwice`
   and `ANodeThatDoesNotHoldTheSpaceAnswersNotFinishedWithAWhy`, stated in `Context::Heads::caught_up`'s doc and the
   design. Not yet run: build caught-up on a Pi and run `HeadsCaughtUp.*`; the branches after it take it by merge.

**Owed:**
- Lir: tell it when 0.6.0 has a date (it merges wills only at the tag).
- Lir (2026-12-02, client ids on D6 registers): state the background convergence bound in
  `docs/guide/registers.md` (a peer's advert or a heal's roster event leaves demand, the next maintenance pass,
  `MaintenanceOptions::interval` 1 s, merges; a failed run is retried within `convergence_settle`/`convergence_max_delay`
  of the next event, else `retry_backoff` 30 s doubling to 300 s), and add a SimNodes case with maintenance on: a
  two-node heal whose loser's watch fires and `changed()` shows the winner. For 0.6.0's docs; Lir cites the bound only
  once it is documented. Lir's sims had `SimStoreOptions::maintenance` off (the fixture's default), the cause of its
  "only own writes" finding.
- Kvasir (offline, via the coordinator): answers to the acceptor store's four questions
  (`TODO/2026-12-01-acceptor-store.md`, on develop); build it once they come.
- Manannan: the lease-bound secret (`TODO/2026-12-01-lease-secret.md`, develop) builds on Dannan 0.13.0's
  revocation watch (f716151 on Dannan's develop); tell Manannan when it is on a branch.
- Ilmarinen and Lugh: they write against `feature/caught-up`; tell them when 0.6.0 is tagged.

**Rules in force today** (the maintainer, 2026-12-01; CLAUDE.md and memory carry them): sanitizers only as part of
cutting a release, once (reruns only to fix what that run finds, or a bug hunt); CI runs sanitizers only on main;
no test repeated more than 10 times, flakes made deterministic; never re-gate on a Dannan patch; long jobs in the
background with one wake-up; release claims at once; work continuously down the plan, asking the maintainer only
with interactive questions.

## Start here (a fresh session)

1. Read "Where it stands" and "Next" here.
2. A failure the Macha session reports in a Dagda release still comes first, test-first, gated on a Pi, the commit
   sent back.
3. Then "Next" in order. **0.5.0 is the most-blocking item in the group** (the coordinator's critical-path pass, the
   maintainer's reprioritisation, 2026-11-24): seven projects wait on it.

Work goes on `develop` or a feature branch from it, squashed onto `develop` as one commit when gated. `main`,
`develop` and every tag to `0.5.0` are pushed. Merge and push as needed; releases (tags, main) are the maintainer's.
Nothing is running on the Pis unless the board says so (`claims_list`).

Gates (the maintainer, 2026-12-01, `CLAUDE-STYLE-2026.md` under Tests):
- The full local matrix (ASan, UBSan, TSan, fuzz, coverage, tidy, package) runs only for a minor release (x.y.0), and
  once. A finding is checked by the one configuration that found it, never by rerunning the matrix.
- A patch release (x.y.z) or a branch gets a release build and the suite on the cluster.
- **Sanitizers: releases only, once per release** (the maintainer's order, 2026-12-01, corrected the same day). Only
  as part of cutting a release; reruns only to fix what that run shows, and a bug hunt. Never a branch run, a
  confirmation or a check. Hosted CI runs its sanitizers job only on the push to main that cuts a release (develop
  5c48661), read when it ends, never watched.
- Move to a new Dannan only at a minor release, or for a fix it carries. A Dannan patch release never re-gates Dagda.
- Long jobs run in the background with one wake-up at the end; the claim is released the moment the step ends.

## Where it stands

- **0.4.0, tagged 2026-11-23** (main `e90b0ba`, on Dannan 0.11.1): the glibc retention fixed through Dannan's buffer
  pool, repair's window under the pool's bound. Debs for arm64 and amd64 published by the maintainer. Macha keys on it
  by version; the cutover is the Macha session's and not Dagda's concern (the maintainer, 2026-11-20).
- **0.5.0, tagged 2026-11-29** (main `13ae9ff`, on Dannan 0.12.2): D6 public, D5 head-backed leases in one space every
  node opens, majority commits, reads at a named head, the SimNodes fixture, the docs gate, the version and
  CHANGELOG. Gated plain, ASan and TSan (`COMPLETED.md`, 2026-11-29). Debs as plain 0.5.0 (the maintainer,
  2026-12-01: no `+git` version in apt) from `deb/0.5.0`, the tag plus packaging only (`debian/control` naming
  `libdagda0.5.0`, the shlibs minimum `>= 0.5.0`, `DAGDA_RELEASE` in `tools/build-deb.sh`): arm64 on build node A against
  Dannan 0.12.2, amd64 from the deb workflow against 0.12.3, each 1163 passed and 71 skipped of 1234, lintian clean;
  published by the maintainer to tomcully.com apt (2026-12-01). Macha 0.97.0 and Lugh 0.7.0 build against them.
- **0.5.1 on `feature/audit-bugs`**, gating:
  - the audit's bugs (`TODO/2026-11-29-nanny-audit.md`, section D): a peer's trie diff bounded and checked; journal
    frames this version cannot read refuse the open; release and prune split into frames; trie frames split by bytes;
    a register's child sequence read no further than its count; clocks and keys checked when written; store
    configuration the format cannot read back refused; claims in batches; the epoch fence bounded; scrub.next capped;
  - Ilmarinen's findings (2026-11-30), each judged a general hole and approved by the maintainer: a register map reads on
    the node's clock (Dannan agrees: every clock from context.time()); a founder's survey bounded per peer
    (`ExchangeOptions::founding_survey_call`, 2.5 s), so a split does not stall the first commit into a new space; a
    stopping store cancels its calls, so a node stops promptly in a split (it waited up to five minutes);
  - also: the dot fix (no author record: a fresh author id, never the node id) and a register's version naming its
    writing node (`MutationContext::node`); owner reads, `Heads::lookup` and `Heads::list`, contract version 4
    (Ilmarinen's ask, the maintainer's yes for 0.5.1); Dannan 0.12.3's floor; the version and package say 0.5.1;
  - **HELD for Dannan 0.13.0 (the maintainer, 2026-12-01: "Hold 0.5.1 for 0.13.0", then "Stop us all and wait for
    Dannan").** Plain passed on Dannan 0.12.3 (build node E, 1253 passed, 3 skipped, then the migration version case fixed:
    163 of 163). TSan (build node C) halts on Dannan's TimeWait race, `TimeWait::poll` against `TimeWait::cancel`'s posted
    handler on a multi-threaded io_context, from a call watchdog's stop, in
    `StoreDistributedStore.PromptReplicationKeepsAtMost4096Retries`; Dannan's own, fixed by its self-strand in 0.13.0,
    no 0.12.x patch (ruled). The fix is on Dannan's develop (16094de). Hosted CI's tsan on develop shows the same race
    (run 46560268123). On 0.13.0 (a fix Dagda needs, so the move is allowed): repin, a release build and the suite on
    the cluster, the CHANGELOG, the tag on the maintainer's word, and its sanitizers once as part of cutting it (hosted
    CI on the push to main). No suppression and no test excluded.
  - build node E (build node E) cannot run clang-19 TSan (47-bit VMA), for a bug hunt that needs it locally.
- Open in D5's design (`TODO/2026-11-23-head-backed-leases.md`, case 5): a release names no epoch yet; unreachable
  until a release call is offered.

## Next (in order)

1. **Any failure Macha's suite or its rehearsals find in Dagda**, first.
2. **0.5.0** (the maintainer's scope, 2026-11-24, through the coordinator), on **Dannan 0.12.1** (same ABI as 0.12.0;
   0.12.1 fixes a call's watchdog to count from the call). Nothing else goes in. Waiting: Lir 0.3.0 (and through it
   Louhi's events and AthenaSIP's liveness test), Louhi's real-node run and its Dannan 0.12 move, Lugh P8.2-P8.4,
   Macha's repin, Mimir stage 5, AthenaSIP's in-process drivers, Manannan step 1.
   - D6, public: on develop. Its loose end: confirm a register space opened through `registers()` names its objects
     to the collector (Lir's retained payloads over 64 KiB as objects in `refs`).
   - D5, head-backed leases: on its branch, plain gate green; ASan and TSan, then onto develop. Closes the
     special-roles audit's D-1.
   - The SimNodes fixture (the maintainer's ruling via Lir, 2026-11-23: functional runs now, exact replay later): a
     `dagda::Node` opened in `SimNodes::host(i, node, lost)`, its state under the node's `state_path`, cleared on a
     store-lost restart, closed in `SimNodes::stopping`, its types registered in `prepare`. Lir's tests wait on it;
     tell Lir when it is on develop. With it, prove a pool with no backends opens (Louhi drops its 64 MiB backend
     then).
   - Get and list at a named head (Louhi, 2026-11-23: a host loads at the head it then chains notices from).
   - **The docs gate** (the maintainer's ruling, 2026-11-23): no release without docs for all it adds or changes.
     (a) the machinery: Doxyfile and a `docs` target, the CI job with warnings as errors, `examples/` built and run
     in CI; (b) 0.5.0's own: a doc comment on every public declaration D6 and D5 add, `docs/registers.md` and
     `docs/leases.md` with the why, and examples (a register map with get, commit, list and changed; taking and
     fencing a lease; a register write fenced by the writer's lease epoch). No identifying data in any.
   - The gate (plain, ASan, TSan on 0.12.1), the CHANGELOG, the tag on the maintainer's word, debs; report the tag to
     the coordinator and every waiting project.
3. **After 0.5.0, in order** (changed 2026-11-24: caught-up before the AcceptorStore):
   - **the caught-up signal**, on `feature/caught-up`, design in `TODO/2026-12-01-caught-up.md` (sent to the group
     2026-12-01): per space, a query and a watch on both edges, `{caught_up, peers_compared, behind, unheard}` (no
     `alone`: the 2026-11-20 reshape); a majority space needs a majority of its holders covered, any other all of them
     (the maintainer, 2026-12-01); incremental from a per-peer table refreshed only on events, no busy waits; a fresh
     query for read after write across nodes (Ilmarinen's finding, the maintainer's yes). **Built** (contract version
     5, `dagda/heads/caught_up.{h,cpp}`, the guide, `examples/caught_up.cpp`): release build and suite on build node B on
     Dannan 0.12.3, 1197 passed, 71 skipped, one failure that was the executor-rule case racing its own flag (fixed to
     post to an io_context not yet run, then HeadsCaughtUp 12 of 12). Sanitizers with its release only. Squashed onto develop
     after 0.5.1, which it builds on. `feature/no-polls` (from it): calls to peers waited on without polling, suite
     1198 passed, 71 skipped; squashed after it. `feature/no-advert-loop` (from no-polls): the generation advertised
     on each head move, no advert thread per space; suite 1198 passed, 71 skipped; squashed after no-polls.
     `feature/lease-release` (from no-advert-loop; contract version 6; the maintainer's yes, 2026-12-01, for Lir's
     client ids and wills): `Leases::release` (no holder at epoch + 1), `Leases::take_over` (a present holder, the
     keeper's vacant()), an absence window per acquire; Lir's split case answered by registers, not leases (ruled).
     Suite 1202 passed, 71 skipped; LeaseHeads 6 of 6; docs gate clean. Lir told. Squashed after no-advert-loop.
   - **The docs backfill**, `feature/docs-backfill` from develop: store/object_id.h, durability_ticket.h, remove.h,
     heads/spaces.h, record.h and codec.h documented and on the docs gate (clean on build node B). Next: the rest of the
     store's contract types (distributed_store.h's WriteOptions and evidence), then repair. Unblocks Lugh P8.1's health check (the head of its P8 chain), Lir's
     sessions (CONNACK, retained reads) and Louhi. **Ilmarinen requires it before it releases fetch** (the maintainer,
     2026-11-29), and depends on it staying **per space**: its repositories live in K tree-shaped shard spaces
     (`ilmarinen.repos.<n>`, K fixed at init, default 16, majority commits), and a fetch is gated on its shard alone.
     Likewise the replicas policy (D1/D2) must place per space: a shard is Ilmarinen's unit of placement;
   - **the durable AcceptorStore**, beside Dannan's `agree::MemoryStore` under its interface. It has slack (Kvasir has
     weeks of ready work, and its step 4 also waits on Dannan 0.14.0). **Send Kvasir the design early**, before it is
     built;
   - **the lease-bound secret** for Manannan (its owner's choice, 2026-11-24: no interim per-node registrar
     credential): a secret openable only by a lease's current holder, wrapped to the holder's certificate on takeover
     and from the last holder away, the domain catalogue's key wrapping; the shape proposed to Manannan first. Its
     registrar plugins and its 0.5.0 release depend on it. Per-node secrets are covered today by node-local spaces.
     **Design confirmed by the maintainer (2026-11-30, relayed by Manannan; its Decision 19), Manannan waiting:**
     the secret sealed by AES-GCM under a fresh data key; that key wrapped to the holder's X25519 key at the lease
     epoch, and split k-of-n by Shamir to custodians, each checking the lease before it returns its share; a parked
     "needs re-entry" floor when too few shares can be had; rotate and re-split on revocation; defaults
     n = min(members, 5), k = n/2 + 1; the secret never printed or logged; every listed property tested. No RSA
     anywhere: X25519 and AES-GCM only, in the Dannan wrap/unwrap and Shamir pieces settled with Dannan;
   - the notifying TimeSource for the TSan stalls (Dannan 0.12.0), and the store's health into Dannan's readiness
     (`dagda.spaces`);
   - D9 logs (Lir QoS 1/2, Lugh P8.7, AthenaSIP's call records, a log keyed by time, newest first), D1/D2 placement
     (Lir, Lugh, Kvasir) and contract v2 (Mimir stage 5). AthenaSIP's requirements per shape
     (`../athenasip/TODO/2026-11-23-dagda-requirements.md`) add a second user to TTL, sum-merged counters and the
     time-scanned log;
   - the docs backfill, most-used first: `Context` and the contract versions, objects and spaces, heads, durability
     and AckLevel, repair;
   - **Boost 1.92.0** (the maintainer's yes, 2026-11-24, proposed by AthenaSIP, settled with Dannan): Dannan builds
     and packages it (headers only, from the release tarball checked against its SHA-256; one stack package beside
     Debian's libboost-dev under its own prefix, with Boost's CMake config) and moves in Dannan 0.14.0 (mid-December,
     with atomic commit). Dagda follows in its minor on 0.14.0, never alone, since Asio types cross the Dannan
     boundary: Build-Depends, `tools/ci.sh`, the workflows and the Pis take the stack package. No code change
     expected; a build against the package Dannan stages early proves it;
   - Dagda's own threads and disk onto the SimNodes world's schedule and `test::sim::Disk`, so a seed replays exactly;
   - reads and listings; FetchContent;
   - config (the maintainer, 2026-11-20): YAML is the source of truth; flags and environment variables override any
     key through `dannan::config`, YAML key `a.b` as `--a-b` and `<PREFIX>_A_B` (Dannan's `docs/config.md`). For
     `dagda-tools` when their config is next touched;
   - then D-5 (parallel head replication, a durable write's bound past the slowest member) and D-2's interim
     (tombstone maturity on Dannan's hybrid clock), both released by the group.

   Background for the items above, kept from earlier plans:

   **Coverage** (the maintainer, 2026-11-20, to the stack: "You will maintain ~100% code coverage on all code").
   - First figure, GitHub CI at 9300f62, library only: **93.7% of lines (20,110 of 21,451), 96.3% of functions
     (2,431 of 2,525)**. Uploaded to Codecov.
   - Backlog: the 1,341 uncovered lines, by file from Codecov, closed with cases written from the design. Each new
     feature lands with its own code covered.

   **The stack's converged plan** (2026-11-20, agreed by Dagda): Dagda's full list is "The converged plan" ->
   "Dagda" in the coordinating session's `TODO/2026-11-20-cluster-stack-placement.md`, items 1-13. Besides the above,
   it holds:
   - retire and drain (evacuate objects and claims; the joiner's survey over the peers that answered);
   - the catalogue's admitted readers (slice 5);
   - store health into Dannan's readiness;
   - a set-aside head never dropped silently;
   - Space taking Macha's short-file fix, and a heads migration for Macha;
   - `DataWorkContext` co-owning its counters;
   - group commit generalised;
   - raw syncs through `storage::FileSystem`, the RecordingSink copy gone, Dannan's callback vocabulary;
   - keep owning what Macha aliases.

   The maintainer, 2026-11-20 (relayed from Dannan's session):
   - **Q2:** D6 orders by (hlc stamp, node id).
   - **Q4:** no automatic removal of absent nodes; retirement is one operator command, cluster-wide.
   - **Dannan 0.10.0 has started** (the maintainer's word, 2026-11-20).
     - Order: 13 (contract vocabulary, the Fault enum, ack levels), 28 (logging for injection), 1 (in-memory
       AcceptorStore), 17 (dannan::testing, with Dagda's nodes in the same world), then 6 (the clock rules and
       `HlcClock::admit`, which D6's HLC form needs). Small items go in between, including
       `RetryPolicy::unbounded`.
     - Dagda pins 0.10.0 when it is tagged. The plan is `../dannan/TODO/2026-11-20-stack-plan.md`.
     - Superseded: 0.4.0 shipped on Dannan 0.11.1 (in-place AES-GCM, exact-size reassembly, the transfer pool,
       dropped payloads given back, the pool's bound). Still to take from 0.10.2 on: `test::SteppedTime(poll)` for
       the cluster fixture's `CoarseTime`.
     - **Adopting 0.10.0 (Dagda 0.4.0), read against Dannan's CHANGELOG** (the maintainer, 2026-11-20: on a new
       dependency version, re-examine our own code for what it now replaces). Source compiles unchanged by the
       header diff; the pin (`DAGDA_DANNAN_MINIMUM`, the installed config, `debian/control`) is the one forced
       change. In the repin, as no-duplication:
       - `RetryPolicy::unbounded` replaces the hand-built never-parking policy in `heads/exchange.cpp:94-101`;
         check `store/availability.cpp:245` for the same.
       - `identity::durable_sync_directory` and `durable_create_directories` replace Dagda's own directory syncs:
         `heads/replica.cpp:53`, `heads/node_pack.cpp:38`, `migrate/heads_metadata.cpp:64`,
         `store/local_store.cpp:288`, `migrate/manifest.cpp:1554`; `store/durability_domain.cpp:153-183` keeps its
         batching and calls Dannan's sync.
       - `test::RecordingSink` (now with scopes, `lines()`, `text()`) replaces `test/fixtures/ledger.h:43`.
       - `encoding::hex`/`unhex` for `identity::hex`/`unhex` at every call site; the forwarders last one minor.
       - Fuzz targets for Dagda's decoders on `dannan::testing` (the store's messages, ledger and head records,
         sealed files, the migration manifest), in the release's gate.
       Not in 0.4.0, to the group with a recommendation:
       - `contract::AckLevel` is {ephemeral, persisted, decided, replicated}; Dagda's `Durability`
         (`store/distributed_store.h:65`) is {ephemeral, persisted, replicated, durable}. The shared names mean
         the same (replicated: a majority of the replication set on disk); Dagda adds durable and has no
         decided. **Agreed with Dannan for 0.11.0** (2026-11-20): Durability carries AckLevel for the four
         shared names, parsed and printed through `ack_level_name`/`parse_ack_level`; durable is Dagda's own,
         never under an AckLevel name; decided only on writes through agreement (heads, registers), never for
         objects. Kvasir (2026-11-20): a store may offer a subset; a name offered keeps its meaning exactly; a
         level not offered is refused naming it (Fault::invalid), never served as another; a structural reason
         is said in the refusal and the docs ("objects have no agreement step: ask for replicated").
       - `Completion<T>`/`Outcome<T>`/`Fault` against Dagda's completions and evidence: Dagda's matching minor.
         **Agreed with Dannan for 0.11.0:** `Outcome::failure(Fault, message, T evidence)` keeps the evidence
         beside the fault (a failure's value is evidence, never a result); Fault gains `cancelled` (last, the
         caller or the owner stopped it); timed_out reads "the outcome is unknown, and a write may yet land".
         Dagda's public results become Outcome<T> by the mapping sent to Dannan: ReadEnd and FetchAnswer one
         to one (cancelled to cancelled, try_later to unavailable); WriteEvidence, RemoveEvidence and
         BarrierLoss stay inside T; the evidence structs' `why` becomes a Fault (deadline timed_out, scope
         refused, space not open not_found, a lost commit conflict, a stopping store unavailable); exceptions
         StorageUnavailable unavailable, ContextVersionMismatch and MigrationRefused refused, NodeRefused and a
         corrupt read failed.
       - `agree::MemoryStore`: with the AcceptorStore item (Next, 2), Dagda's durable store beside it.
       Nothing to do: `RandomId` (no hand-rolled random ids in `dagda/`), `sha1`, base64/32, `SwappableSink`,
       `listen::Prefix` (not used, so its stricter parse changes nothing here).
   - **Q6, settled:** where two projects need something and one already depends on the other, the lower one keeps
     it. So write_behind, convergence demand, replica selection, dots and clocks, and group commit stay in Dagda, and
     Macha uses Dagda's.

   D6's stamp kind was the one open choice; for hlc, Dannan's `HlcClock::admit` (a stamp
   with `merged=false` is refused, never applied). D6 was built against Dannan 0.9.2 with the stamp behind one seam
   (Lamport stands in, and no space is opened on it in a release). `HlcClock::admit` shipped in Dannan 0.10.0
   (with the clock probes and `clock_in_bounds`), and 0.4.0 is on 0.11.1, so the hlc form is unblocked: it is the
   first step of 0.5.0 (Next, 3).

   Audits: `TODO/2026-11-20-duplication-audit.md`, `TODO/2026-11-20-special-roles-audit.md`.
   `feature/dannan-reuse` (`97a079e`): Dannan's CPU pacing and RetryState replace Dagda's copies.

   The shapes and every system's answers are in `TODO/2026-11-20-louhi-reads.md`:
   - The durable AcceptorStore: a node-local log per agreement space, whole or delta records, group commit (section
     4).
   - The register map (D6), and its two additions only if Lir or Lugh needs one.
   - Context v2: read one key; list by key prefix with paging, over a head space.
   - The caught-up signal: per space, a query and a notice. It is three-valued: caught up, behind and alone, with
     the count compared. Peers' heads come from a survey of the peers holding the space.
   - Dagda consumable by FetchContent beside a FetchContent'd Dannan 0.9.2 (today `find_package(dannan)` at
     `CMakeLists.txt:32` needs Dannan's `OVERRIDE_FIND_PACKAGE`; `install(EXPORT)` as a subproject untested).
4. **Lir's two needs**, answered 2026-11-20:
   - **The offline queue** is served by D9 as designed: the publisher matches the filters and appends under its own
     dot, any node may append, and a second append of a dot is the same entry. One change: a log's identity is
     (stream key, dot), so one message lands once in each matching session's stream, and acks and retire name
     (stream, dot). It is folded into D9 when D9 is built. Lir agreed 2026-11-20 (the converged plan's 12a,
     fallback included).
   - Lir's working figures for slice 0's measurement of the filter index (the maintainer has set no target):
     - 10,000 sessions per node on 4 nodes (40,000), a third offline at any time;
     - about 5 filters per session, a quarter of them wildcards;
     - 10,000 messages a second cluster-wide.
   - **The will** is Lir's own, on Dagda's head-backed leases (D5): no second project needs it.
5. No longer held for the cutover (the maintainer, 2026-11-20):
   - **Space follows Macha's short-file rules** (b0b037c), test first, with its
     `test_a_set_aside_head_leaves_the_view` as the model:
     - `cache_record` never moves the view off a record covering this node's latest commit onto one that does not;
     - the sole usable head displaces a cached record not in its past, set aside or dropped;
     - a view-ordering contract in clocks for `watch()` and `current_generation()`.
     Then tell Lugh and Lir that `covers()` is how to compare a view with what they wrote.
   - **Power-cut cases for `dagda-migrate`** (the maintainer, 2026-11-19: after the cutover): route Dagda's raw syncs through
     Dannan's `storage::FileSystem` (`ledger/sealed_journal.cpp`, the durability domain and pool barriers,
     `heads/replica.cpp`, `heads/node_pack.cpp`, `store/local_store.cpp`, `migrate/migrate.cpp`,
     `migrate/manifest.cpp` and its flock, its loose journal, the progress record; `LocalStoreFiles` an adapter), and
     sync directories made before a durable write into their parents (`node.cpp:769`, `storage_pool.cpp:217`,
     `unreferenced_since.cpp:129`, the tries', retention's and the node pack's at open); then cases on Dannan's
     simulated disk (`dannan/test/fixtures/sim/disk.h`) that drop unsynced writes at each step.
   - The rest of harness phase 2, both stores rerun; the slow-disk run (approved 2026-11-16: device-mapper delay over
     a loop file on one Pi, a note on the board).
   - The store map's gaps: the pool's TimedLock (Dannan), and 8c's loop items.
   - Paused with the slices: `0.2.0`'s release steps (`COMPLETED.md`, "Archived from ACTIVE.md, 2026-11-15"), the
     follower's lag (Lugh's P8.5), slice 0's last two figures, slices 2 to 5.

## Waiting on the maintainer

- The tag of 0.5.0 when its gate is green; pushing develop and `feature/d5-leases`.

In Macha's list, and Dagda follows: the remaining design defects there (the torrent merge, the fence on actions
under a claim, the local barrier's deadline, wall versus steady ages, the policy disagreement loop, O(state) per
delta, wire-sized allocations, reload ignoring `write_copies`, the I/O and control reserves).

**Written down so it is not lost (the maintainer, 2026-11-05):** two metadata behaviours heads keeps as Macha's for now,
to change later as a deliberate step, in Macha first: a mutation that changes nothing still commits its clock
(`metadata_manager.cpp:1919` unreachable); a policy commit carries no dot (`:1376`), so after truncation only a
merge can collapse it.

## How work runs

- **No builds, tests or benches on the Mac.** Linux gates run on the shared Pis over ssh:
  - Claim on the board first (`claims_list`, then `claim_take` with only the cores the job's `-j` uses and an honest
    end). No claim is held without a live process (the maintainer): release the moment a job ends or fails.
  - nice 19 and ionice idle.
  - **No preferred node** (the maintainer, 2026-11-23): take whichever Pi has the cores free now. Never queue for
    one because it holds a warm tree or an earlier build: copy the tree there and build from scratch, installing
    any missing tool or -dev package (1 core, `nice -n 19 apt-get install -y`, a board note naming it and the Pi).
    Only a job that must run on one machine (a service there, or TSan with clang 19 on build node A) names it, in the
    claim's job text.
  - Read a claim's outcome before starting its job; a take can be refused (the queue, a reservation).
  - When no machine has the cores, `claim-board wait --any --cores N --job ... --for 90m` as a background command;
    never poll.
- **Where things are on the Pis** (wiped to bare OS 2026-11-18; toolchains back: GCC 14, clang 19, cmake, ninja,
  Boost 1.83, OpenSSL, GoogleTest 1.16):
  - `/root/dagda-031` on node-d (plain and ASan) and node-a (TSan): 0.3.1's gate, each with its Dannan 0.9.2 prefix
    and `macha-fixtures`. `/root/dagda-030` (0.3.0's) on node-c and node-a; `/root/dagda-idle` (node-a) and
    `/root/dagda-stream` (node-d) built trees with Dannan prefixes, reusable for incremental builds.
  - The harness on node-b and node-a (and node-c): `/root/harness/build-tip` and `build-030`, links into
    `/root/dagda-*`.
  - **Macha's fixtures:** on those Pis, and the only copy off them in `build/pi-logs/macha-fixtures`.
  - **node-b and node-a `~/deps`:** the Macha session's builds; not Dagda's to touch.
  - **node-d:** 4 GB, builds at `-j2`; left out of benchmarks until the maintainer says.
  - All on WiFi, kernel 6.18.62-v8-va48+, 4K pages; all report past under-voltage.
- **Shipping a commit:** `git archive --format=tar.gz -o build/<name>.tar.gz <commit>` (Dannan's tag the same way
  from `../dannan`), copied with rsync; a gate script like `build/pi-release031.sh` writes `status.txt` (and stops
  with no runs if the build fails: a failed build leaves the old binary). Start it detached in a subshell so the ssh
  returns: `ssh -n host 'cd dir && (setsid nohup sh x.sh > x.out 2>&1 < /dev/null &)'`. Wait on a marker line with a
  background `until ssh -n ... grep -q marker; do sleep 120; done`. Extract a later archive over a built tree with
  `tar -m`, or make sees nothing newer.
- **Test-first is shown on the Pi:** build at the commit that adds the cases and see them fail, then build the fix
  and run the whole suite once. No rerun without a named reason. Sanitizers only for a release or to hunt one named
  bug.
- **Measurements are like for like:** old binaries against new in one session, the link recorded each round.
  `TRACE=1` runs find mechanisms and are never figures (`build/harness/holder_align.py` lines up a trace by wall).
- **Local tools:** the hook blocks grep, sed, awk, head, tail and cat over local files. Use basemind (`code` mode
  grep, outline, find) and the Read tool; a remote grep over ssh is fine.
- **The other sessions:**
  - **Macha Server:** the port; it receives every gated commit and sends Dagda-caused failures with their mechanism.
  - **Dannan:** the network layer; Dagda never edits `../dannan`, `../macha`, `../lugh` or `../lir`.
  - The maintainer's relayed words come through them, but a commit, tag or push waits for the maintainer's own word in this session. A
    Macha defect is sent to the Macha session before Dagda deviates from Macha's behaviour.

## Open

- The heap aborts in the opt-in delete stress case (no mechanism found; no stress runs, the maintainer 2026-11-09).
- The `mutex lock failed` abort of one 2026-11-05 macOS TSan run.
- Dagda's four-reader local reads come out in two clusters (about 344 MB/s twice in six runs, else 363-407), where
  Macha's sit at 379-388 bar one outlier; the off-CPU profile shows no wait of Dagda's own.
- The pool's `get` stopping at the first backend's empty answer: Macha's, kept.
- The trie pins aged on the node's time source where Macha reads the real clock (the same on live nodes).
- The Pis' under-voltage under heavy builds: their supplies are the maintainer's to look at.
- The store's journal lines: what still differs from Macha's is in `2026-11-12-journal-mapping.md`, section 8.
- Everything only the port can show: Macha's merge hash for hash, delta replay through Macha's codec, end to end,
  performance against the baselines, a real state started, reliability over time.

## The goal

The maintainer, 2026-11-13: "It needs to support Macha, Lir, and Lugh and not as afterthoughts", and to the stack: Dannan and
Dagda "support Macha, Lugh and Lir as first class citizens. This was the purpose of splitting out the technologies."
Macha's port still loses nothing: the question for Macha stays the maintainer's of 2026-11-06, "does Macha move onto Dagda with
no change in data, functionality, reliability and performance?", answered Yes with nothing attached, proven on its
nodes; the Macha session reviews, builds the port, and pauses it for a defect Dagda must fix with tests.

## Decisions

**The maintainer, 2026-11-20, on the short file** (relayed by Macha, "this is a Dagda problem. Assist Dagda to diagnose and fix
it"; then in this session): Dagda leads the diagnosis, and designs the fix and its failing tests. The Macha session
makes every change in its own tree, and Dagda reviews the diff. `../macha` stays read-only here.
- R1 reproduced it on a single fresh 0.94.2 node: r1/big/f0.bin at 95,420,416 of 100,663,296 bytes, a linear
  history, no peer.
- Hypothesis, unproven: a stale snapshot is adopted after a mid-write commit.
- The decisive run, asked of Macha: R1's load on a fresh 0.95.1 node (b0b037c).
- **Result: a second mechanism.** Round 8 on 0.95.1 committed r1/big/f18.bin short (99,090,432 of 100,663,296), and
  b0b037c's no-path line fired.
  - Reading (Macha's, agreed here): the reverse race. `replay_data_quantum`'s commit moves the view to G2, and the
    refresh adopts it during `journal_data_published`'s fsync, before `base = G2`. `adopt_entry` sees the content
    differ on a dirty inode and detaches it. The view covers `published_dot`, so b0b037c lets it through.
  - Fix shape (Dagda's choice): an inode with a data publication in flight is never replaced by an adoption; it is
    deferred to the next refresh. b0b037c's guard is kept.
  - Asked of Macha: a second seam between `commit()` and `base` for a deterministic failing case, the f18 frame trace
    from r8's evidence, then nine single-node rounds on the fix.

**The maintainer, 2026-11-20, in this repository's session:** the cutover is no longer Dagda's concern: "Macha keys on version
for cutover, it's no longer your problem"; "Cutover has ceased to be your concern." This supersedes 2026-11-18's
"work on nothing else": Macha builds on 0.3.2 by version, and Dagda's queue and the hosted systems' asks are open
again. On Louhi's asks (a new hosted system: its records in an every-node head space under `louhi/`, on 0.3.2):
**a node is caught up when its view's clock covers the clocks its active peers advertise for the space**, not a
timer or a flag. Context v2 reads and prefix listings, and FetchContent beside a fetched Dannan, are ordinary work.
Then, the same day, three answers:
- **The durable AcceptorStore** for `dannan::agree` goes in Dagda's next release, as relayed by Louhi.
- **Peers' heads for caught up come from a survey** of the peers holding the space, not an advert. The ruling of
  2026-11-13 stands: adverts carry slow facts only.
- **A feature is built if Louhi and at least one other project need it.** In Louhi's session: "Dagda only does
  this if other projects that use Dagda can use this feature."
  - So the ruled register map (D6) comes into the next release: Lir's retained, Lugh's JWKS, the catalogue and the
    leases use it.
  - Its two possible additions, an owner's ordering stamp and a per-record value-merge hook, go in only if Lir or
    Lugh needs one (asked).

The rulings of 2026-11-13 and 2026-11-14 are in the design's "Ruled" section; those below stand where it does not
supersede them.

**The maintainer, 2026-11-18 and 19, in this repository's session:** a read whose ranked owners and fallbacks are spent asks
the active peers without the extents advert (chosen over a test-only fix in Macha); then "yes, go": commit the fix,
run the release sanitizers, merge, cut `0.3.0` for Macha's deploy, tell the Macha session. Nothing pushed. On the
large rejoin, the fix where a reply that leaves ids sends the next fetch at once ("yes"), and "clean things up":
the merged local branches deleted (`feature/bench`, `feature/dannan-070`, `feature/macha-store-gaps`,
`feature/read-memory`, `feature/slice1`, `release/0.2.0`, which the tag keeps), `build/` cut from 10.2 GB to 0.76 GB
(the Mac build and sanitizer trees, bundles, the bench's stores; every log, script and note kept). Then, (b) having
measured no faster because the joiner kept to `idle_bandwidth_fraction` 0.5: **"Let idle repair use the link"**:
with nothing of a higher class present, repair's credit accrues at the whole link estimate; the fraction applies
only while one is, and the duty share still holds repair's turns. The option keeps its name for Macha's mapping.
Asked after: 0.3.1 "Wait"; the migration's power-cut cases (syncs through Dannan's `storage::FileSystem`, cases on
its simulated disk) "after the cutover as planned".

**The maintainer, 2026-11-18:** the Macha move to Dagda only, until ready for the cutover on live-a and live-b (above). Agreed
among the three sessions the same day: the cutover deploys on Dannan 0.9.2. The Macha session agreed that Dagda fixes
the arbiter's lost wake in Dagda (Macha's arbiter goes at the cutover) and chose its shape: wake when the refusal can
end, never poll.

**The maintainer, 2026-11-16, directly: repair is redesigned, not patched.** On a reserved share of the 16-call budget and on
push and pull taking turns: "We're not building a toy or playing least-effort whack a mole here. What's the
correct, performant way to do it?" To the design (one queue of transfers ordered by copies left, the survey keeping
who holds what, each copy moved once, a window of transfers against the byte credit, the call count gone, a
benchmark first): "yes, I think we can do that." The design and its stages: `TODO/2026-11-16-repair-redesign.md`.
Macha's live nodes keep today's repair until the cutover; the rule below that a Macha defect is fixed in Macha
first is set aside for this, as Macha's store is deleted on its port branch.
Asked the same day, two answers. **The offer is allowed**: a holder may ask an owner which ids it wants before
sending bytes, as a handshake at the moment of transfer; the diff stays the only way repair finds what to do
("repair is diff only" otherwise stands). **The benchmark's link is the real one between two Pis**, both claimed
whole and their interface shaped, as the harness plan first said, not one Pi's loopback.
Then, the link measured (WiFi, 0.78 MB/s): **the two Pis on the WiFi as it is, unshaped**, with the sizes cut
about tenfold so a run takes minutes; the link's rate and round trip recorded before each round.
Asked again that evening, four answers. **`0.2.0` stays held**: Lugh waits; nothing changes in "Macha first".
**The slow-disk run is wanted**: set up the device-mapper delay target on one Pi when one is free, over a loop
file, with a note on the board. **The benchmark's controller goes in the repository**, under `tools/harness`.
**The instant delete on a node with no inventory: ask Lugh and Lir first**, then it comes back to him.
Both answered (Lugh: it does not arise, it writes no DATA objects; Lir: keep the copy, it needs no space back at
once), and the maintainer ruled: **a node with no inventory published keeps the copy**, as one with an incomplete inventory
does; a test-first fix ahead of repair's stage 3. Raised by Lir on the way and closed in Lir by the maintainer the same
evening: two messages never share a large payload's object (each object begins with its message's dot), so the
instant delete releasing every claim its clock dominates costs Lir nothing, and Dagda's contract is unchanged.

**The maintainer, 2026-11-17.** To stage 3's regression under a viewer and the fix recommended (a holder offers only what
the step will send; a promised pull is looked at each second), before stage 4: "Yes." Built and measured.
Relayed by the Macha session the night before: `offer_bytes` and `in_flight` join Macha's /status repair section
at the cutover, announced to Core and every client with the other cutover API changes.

**The maintainer, 2026-11-15:** acknowledgement levels are the stack's standard: ephemeral, persisted, decided (Dannan's
agreement), replicated (a majority of the replication set); the setting is `ack_level`; Dagda's durable stays beside
them until the maintainer says otherwise. Agreement waits for Dannan: Dagda builds no consensus or stand-in. The header tagline is
"Dagda - The Distributed Object Store".

**The maintainer, 2026-11-05, later, to the Macha session and relayed by it; where it differs from the list below,
this is the later word:**
- The real migration on a second copy, the there-and-back and the live-b rehearsal are dropped for now: "No drop
  that, I'll decide later." Nothing in the plan may wait on them. **Decided later:** The maintainer had a rehearsal run on a copy
  of live-a's state on 2026-11-12 (COMPLETED.md), and on 2026-11-14 made "the migration rehearsal on copies of real
  state" one of the gates before the flag day (Macha's `TODO/2026-11-14-port-rewrites.md`, "The gates").
- Old-code removal in Macha comes first, "right now, before anything else": found as a tree, `mutate()` and the
  migration tool out, genesis no longer decoded inline, inline encoders and decoders out, legacy authority out.
  Then 0.92.6 (the four exceptions, the `followed` table fix, predicates retired), then baselines, then Dagda's work
  on that, then an independent review by fresh agents, which is the gate. So Macha's code is not frozen at
  `cac5998` or `808fa0f`, and Dagda's baseline moves with each commit Macha sends.
- Dagda builds nothing on legacy forms: SM5 to SM13, SM15, SM18, `required == 0` and the inline map are going.
- Dannan's generic class admission is required before stage one.

**The maintainer, 2026-11-05, directly, in answer to the outstanding questions:**
- **The cutover is in stages, as many stops as needed.** "Honestly we don't need to be so worried about a Flag
  Day. We've control over the entire cluster, its availability isn't critical." First stage: the store, the
  reachability provider and the lease template, with Macha's loop still running. Later stage: heads, the metadata
  migration and Dagda's loop together. Two disk events are fine. Each stage moves on as soon as its tests pass;
  there is no calendar soak. This supersedes "one flag day".
- **The loop:** Macha's pass runs a Macha node until heads move at 8c, calling Dagda's stages as steps; then
  Dagda's. Dagda's own loop serves a Dagda-only node meanwhile, off through `automatic = false`.
- **`<state>/metadata/` is migrated on disk at 8c**, so everything meets the one layout then.
- **The cluster key may be copied to this machine for tests**, "but keep it out of the repo, obviously".
- **The rehearsal:** the Macha session, in place on live-b. Custody from a systemd credential. One state
  directory, Macha's `state_path`.
- **Macha 0.92.6, a freeze exception:** the three stop and delete findings, and the inventory walk's stop check.
- **Read errors, fixed in both now:** a read failing on I/O keeps the object; only a record that reads and fails
  to open is removed.
- **No storage online:** ready, but degraded, in both, so a node does not crash-loop on its startup timeout.
- **Predicates:** retired in Macha after the freeze, not moved.
- **Heads keeps Macha's commit behaviours for now**, written down under "Waiting on the maintainer".
- **Pushed** `develop` and `main`, and the real run on a second copy of live-a's state is to go ahead.

(the maintainer, 2026-11-05) live-a runs Dagda's Linux tests, under one scratch directory at lowest
priority. Relayed by the Macha session: replan from Macha's `00861dd`, as above.

(the maintainer, 2026-11-04 night, relayed by the Macha session) Macha's tests keep pinning
the torrent bytes and are the port gate; Dagda pins only the template on its
neutral record and holds no torrent code. The reverse migration is kept but gates
nothing: a node may be migrated before there-and-back is proven. A migration keeps
its per-record open, so rot is listed; skipping it was not ruled on. The port is
two cutovers: Macha on Dannan's transport with its own store, a soak, then the disk
migration. A Macha case whose subject becomes Dagda's may be retired against a named
`dagda_tests` case, mapped case by case; everything Macha-visible stays. Macha
0.92.3 has the defect fixes; the tree-native merge and the fixtures follow its two
open P0s.

(the maintainer, 2026-11-04 night, relayed by the Macha session) **A genuine Macha
defect is fixed in Macha first, and the libraries match Macha's fixed
behaviour.** Dagda's fixes to the five LocalStore races, the claim
check-then-delete windows and the repair list identity stand, and Macha
adopts them. No further deviation on the grounds of a Macha defect without
sending it to the Macha session first. Where a fix changes a format or an
answer, the maintainer rules on it in Macha and Dagda takes the result.

The maintainer's, to the Dagda session, 2026-11-03 night:

- **Dagda replaces Macha's DHT** by extracting how Macha's store works and
  generalising it. ~~Macha's needs come first; Lugh's and Lir's are
  generalisations.~~ Superseded 2026-11-13: the three are first-class.
- **Move the store code** from Macha into Dagda and generalise it in
  place, bearing in mind it runs on Dannan: Macha's transport, crypto,
  durable files, logging and time give way to Dannan's as it arrives.
- ~~**Formats stay compatible**, "because they work": layout v18 and the
  store encodings, byte for byte.~~ Superseded 2026-11-04 night (below:
  one layout, v18 migrated in place). Small values must be handled well.
- **Every write carries a durability level** (superseded 2026-11-15 by the stack's acknowledgement
  standard, above) chosen by the caller
  (2026-11-03, refined 2026-11-04): Ephemeral (in memory, queued, best
  effort), Persisted (on disk on at least one node), Replicated (on disk
  on at least k nodes, k per space, default 2), Durable (on disk on all
  available nodes of the replication set; known-dead nodes are not
  waited on; never undone; evidence names who is pending). Every write
  takes it: objects, head commits, claims, node-local spaces.
- (2026-11-04) Merges get the common ancestor when held; lease records
  keep per-field-group clocks; repair is diff only; legacy checkpoint
  readers are dropped; the GC provider is `ReachabilityProvider`. Full
  text: requirements document, section 8, head.
- (2026-11-04) **Ingest is Macha's**: "Dagda doesn't need ingest, that
  will be handled by macha. Remove all code from dagda that handles
  ingest." Dagda holds no ingest, torrent or import code, in the library
  or its tests; `ContractIncludeDirection.TheLibraryNamesNoIngest`
  keeps the library clear. The general machinery Macha's ingest drives
  stays: the `loader` work class (Dannan's), deferred writes and their
  tickets, the DATA credit arbiter and the device reserve.
- (the maintainer, 2026-11-04 evening, the seven open items) Merge the step
  branches to `develop` first, then repin to Dannan 0.3.0 with the
  stand-ins replaced, then step 6 without waiting on Macha. The control
  store's free-space reserve is configurable with a 256 MiB default. A
  missing retention marker over non-empty claims refuses to open and says
  why. The device reserve is configurable, defaults as they are (one per
  node, 8 slots, 2 for control) until measured. A tombstone stamped by a
  clock ahead counts as fresh; a delta carrying a record with no key is
  refused; both in Dagda now and in Macha at the port.
- (the maintainer, 2026-11-04 evening, step 6) **Key wrap**: a node certificate's
  key is a signing key, so each node derives an X25519 wrap key from its
  custody (`derive_local("dagda/wrap/1")`), publishes the public half as
  a Dagda advert signed with its certificate key, and a domain key is
  sealed to each member under HKDF of the X25519 shared secret with
  AES-GCM, the domain and member bound in the AAD. **Step 6 now builds
  everything that needs no head**; the catalogue is a head space at step
  4. **New domains are layout v19**, a new version with its own readers
  and the domain in the AAD (v18 was to stay; superseded the same night,
  next bullet). **The scope check**: `WriteOptions` carry the principal
  (default this node) and the prefix (default the domain's name); the
  put message carries the principal; every storing replica checks
  through `Identity::verify` before storing and refuses with evidence.
- (the maintainer, 2026-11-04 night) **"We don't need backward compatibility":
  drop v18 entirely.** One layout, v19, for every domain, Macha's
  included: the domain in every AAD, the node-local key over every node's
  own ledgers, the v18 readers out of the store (they live only in the
  migration tool) and their known-answer tests with them (the maintainer's
  instruction, not a regression: the count is recorded). **There MUST be
  a working migration tool that does not need 2x the storage**: Macha's
  disks are migrated in place, resumable after a crash, and the Macha
  session's real v18 state directory is its gate. The CONTROL offer check
  under the node principal stays. A member probes its key at activate
  before trusting a blind-adopted backend. **The migration is manual
  only** (the maintainer, the same night, on the Macha session's flag that nothing
  on a live node is repaired by hand): a node that finds a v18 disk
  refuses to start and names `dagda-migrate`; nothing migrates unbidden.
  The store encodings (packs,
  the tree forms, the Merkle tree) are free to change where a step has
  reason; Macha's bytes bind nothing any more.
- (the maintainer, 2026-11-04 night) **Claims and space.** Claims stay released by
  the collector against the owner's head (safe across a partition: a
  release covers only writes the head has seen). Added: **an instant
  delete**, safe because a replica releases only the claims the caller's
  observed clock dominates and keeps any other; and **the collector's
  wait settable per domain**. **Maintenance moves into the node now**
  (the collector and the GC and repair loop), not left to each owner.
- **Do not modify `../macha` until told to.**

From `../dannan/TODO/ACTIVE.md`, binding Dagda, not reopened without
asking:

- (2026-11-02, design) Dagda is a separate library and a peer, one hosted
  system among the others; it links Dannan; a node may run Dannan alone.
- (2026-11-02, design) Head stays in the core: Dagda knows what divergence
  is and calls the owner's merge; it never merges itself.
- (2026-11-03, the maintainer) The store is Dagda: target `dagda`, namespace `dagda`.
- (2026-11-03, the maintainer) Head spaces carry a replica policy from the start:
  `replicas: N` at `open()`.
- (2026-11-03, the maintainer) Scope is looked up in the Lugh head at write time.
- (2026-11-03 night) Ordered execution is a property of a type's
  registration (`Registration.ordered`).
- (2026-11-03 night) Store figures travel as Dannan adverts (wire v1).
- (2026-11-03 night, the maintainer) Dagda is its own project, with its own agent.
