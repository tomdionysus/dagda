# Dagda - Active Work

Last updated: 2026-12-02. `COMPLETED.md` is the record.

## Resume here (handoff, 2026-12-03 evening, for a fresh session after /clear)

**Branch `feature/owed-copies` (pushed, 476ff9b; worktree `build/wt-conv`)** = develop c98b1da + the convergence
work (rebased; `feature/convergence-bound` on the remote is a stale pre-rebase copy, and a force-push was refused,
so leave it and land from `feature/owed-copies`) + bae5868 (finding 1: put_history_entry, put_commit and
accept_commit bound with `bind_deferred` and run on `Spaces`' `dagda.heads.handle` thread; the SimNodes fixture's
`answered_on_world` posts a late answer to the world's io) + 476ff9b (owed copies: `ledger::OwedCopies`,
`DistributedStore::note_owed/settle_owed/owed_loop/copies`, `Stores::owed`, `owed_retry`; `Context::Objects::copies`,
contract version 7; `docs/guide/objects.md`; CHANGELOG). Ilmarinen has the commit and tests it on its cluster.
- Gates so far: bae5868 on build node B: cut case 5 of 5 alone (about 6 s), heal case 5 s, full suite 1288 ran, 1216
  passed, 71 skipped, 1 failed (the cut case: finding 1d below). 476ff9b on build node A (`/root/dagda-health`):
  LedgerOwedCopies 5 of 5, the two SimStore owed cases, Context and StoreDistributed suites green; **the full suite
  was running at handoff** (`/root/dagda-health/build-ci/owed-suite.log`; build node A claim "main" held: release it
  once read).
- Next, in order: (1) read the build node A suite, release the claim; (2) finding 1d (below), test first; (3) land
  `feature/owed-copies` squashed onto develop once 1d is fixed and a Pi suite is green, then tell Ilmarinen and the
  coordinator, and Lir that it may cite the convergence bound; (4) the lease-bound secret: **its interface header
  on a branch by 2026-12-05** (promised to Manannan: put by any member, open by the writer-lease holder only,
  rotation on a custodian's revocation, per `TODO/2026-12-01-lease-secret.md`), the implementation by 2026-12-10,
  each commit sent to Manannan; (5) the 0.6.0 version bump and release matrix, ready for the maintainer's tag
  2026-12-11 (told to the coordinator; Manannan tags one day later).
- **Superseded (the maintainer via the coordinator, 2026-12-03 evening): the lease-bound secret is OUT of 0.6.0**
  and goes in the next release. 0.6.0 = finding 1 (with 1d), owed copies with the copy count, caught-up; tag as soon
  as they are in. Revised date given: ready for the maintainer's tag 2026-12-06. Manannan told the secret follows
  0.6.0 (the 2026-12-05 header promise is withdrawn; a new date once 0.6.0 is tagged). So step (4) moves after (5). Dannan stays 0.13.x for 0.6.0 (told to
  Dannan, Ilmarinen and the coordinator).
- Working arrangement (the coordinator, 2026-12-03): talk to Ilmarinen and Manannan directly; message the
  coordinator only for a milestone, a blocker, a slipped date, or something the maintainer must do. Ilmarinen's
  findings come first in 0.6.0.

## Earlier handoff (2026-12-03 afternoon)

**Finding 1, where it stands (2026-12-03).** On `feature/convergence-bound` (worktree `build/wt-conv`, rebased on
develop 3009dfc, two commits on top: 25d92dc and 667c0a6, **local only**: the remote branch holds the pre-rebase
copy and a force-push was refused by the auto-mode check, so ask the maintainer before replacing it):
- `ControlObjectFetch::pull_within` (every peer at once, the whole wait bounded, first valid copy kept, the rest
  cancelled) behind `DistributedStore::ensure_control_local_within`; `heads::BoundedTreeNodeSource` in `Spaces`
  feeds every tree store a space makes (replay, commit, read) at `ExchangeOptions::tree_node_call` (2.5 s).
- `Exchange::read_group`: a head this node lacks is probed at once at its holders and witnesses
  (`history_holders`, survey_call) and imported only from those that answered, each walk call within survey_call.
- `push_history_to_peer`'s presence probe within survey_call; a silent peer ends the push and is set aside for
  `dead_after` (the maintainer, 2026-12-03, who also chose to rewrite the Macha-port case:
  `HeadsExchange.AProbeToASilentPeerEndsAtTheSurveyBound`, was `...EndsAtTheNoProgressWindow`).
- Tests: `StoreControlFetch.ABoundedPull...` (two cases), a `TakesUnder` wall bound (120 s, teardown included) on
  the two SimStore cases. CHANGELOG under Fixed.
- build node B (`/root/dagda-060`, built with all of it): heads/store/sim suites 39 of 40 pass; the full suite before the
  last step was 1215 passed. The heal case 299 s -> 4-5 s. **The cut case still fails** (2 of 5 runs at about 19 s,
  1 at 307 s): a commit's majority offer, or its peer's push, lacks a base tree node, and the peer applies the
  pushed delta *in its message handler*; it fetches from the committer, whose reply needs the SimNodes world's one
  delivery thread, which is the one in the handler. So the bounded fetch can only time out there (on a real cluster
  another io thread answers). Proven by reading and the earlier backtraces, not yet by a log line.
- **Decided (the maintainer, 2026-12-03): defer them; and the next session may force-push the rebased
  `feature/convergence-bound` over the remote's pre-rebase copy.** Defer the history-applying handlers (put_history_entry, the
  commit store and accept handlers) with Dannan's `bind_deferred` onto a dedicated `dagda.heads.handle` thread (not
  the Spaces worker, which runs commits), answering through `Answer` when the import ends; the 2.5 s fetch bound
  stays. That frees the io thread on a real cluster too. Then rerun the cut case 5 times on a Pi, the full
  suite, land the branch squashed onto develop, tell Ilmarinen (it keeps its case skipped until then) and Lir (it
  may cite the convergence bound).
- **1c (owed copies) is decided for 0.6.0** (below); not started.

Context budget (the maintainer, 2026-12-01): before a session's context passes about 200k tokens, write this
handoff again and ask the maintainer for a /clear with an interactive question.

The main checkout is on `develop` (fc97bdc, pushed). Worktrees: `build/wt-conv` (on `feature/convergence-bound`,
to rebase on develop next) and `build/wt-survey` (on `feature/bounded-survey`, landed, safe to remove). Nothing runs on
the Pis; no claim is held.

**Landed on develop today (2026-12-02), each gated on a Pi:**
- 34271b4 every test's Gate outlives its Cluster; 7290eb0 no-polls, 3c3c109 no advert loop, 2e1263a lease release
  and take-over (contract 6): build node A, 1278 ran, 1207 passed, 71 skipped;
- b2d6ca3 the majority offer (all at once, each bounded by `ExchangeOptions::majority_offer_call`, 2.5 s): build node B,
  1280 ran, 1209 passed, 71 skipped;
- 006c4e2 **finding 1 fixed: every survey bounded** (the maintainer's decision). `read_group` asks every peer at once,
  each bounded by `ExchangeOptions::survey_call` (2.5 s), for every caller. `heads_survey_test.cpp`: a converged
  read, maintenance holding a commit under the mutation lock (and the node's stop), and a lease acquire, each with a
  peer that takes get_heads and never answers. Red first on build node B (30 s, 30 s, and the acquire failing at its 10 s
  deadline), green at about 3 s each;
- fc97bdc **Ilmarinen's second note fixed: a caught-up true moves the current view** (the maintainer's decision).
  `Space::follow(at)`; the tracker posts every answer and notice through its strand (order kept), a true moving the
  view first. `HeadsCaughtUp.AFreshTrueMovesTheCurrentViewToWhatItCovered`, red first (view at generation 3, answer
  at 4 and 5). The executor-rule case now holds a work guard (an answer crosses the strand before it is posted).
  Both commits gated together on build node B: 1284 ran, 1213 passed, 71 skipped; develop's tree equals the gated one.

**1. Finding, proven 2026-12-02 evening, waiting on the maintainer's choice: a message handler waits on the network.**
Ilmarinen's `ServeTest.APushIsAcknowledgedWithAnyOneNodeCutOff` still fails on fc97bdc (cut=2: commit on node 0 runs
to the 300 s call deadline; cut 0 and 1 pass; Ilmarinen's suite otherwise 431 ran, 429 passed). Dagda reproduces it:
`SimStore.AMajorityCommitLandsWithAnyOneNodeCutOffInTurn` (on `feature/convergence-bound`, c-commit after c6ed759;
seed 23, 3 SimNodes, keeps_backend, maintenance on, cut 0/1/2 in turn on one world). Backtraces on build node B
(`/root/dagda-060/build-ci/conv-bt.txt`, and a second one minutes later, identical): the SimNodes world's only
delivery thread is inside a peer's handler, `Spaces::handle` (an incoming history push) -> `Replica::import_history`
-> `apply_delta` -> `TreeShape::read_spine_node` -> `ControlTreeNodeStore::get` -> `ensure_control_local` ->
`ControlObjectFetch::pull` -> `call_and_wait`: applying a pushed delta lacks a tree node and fetches it from a peer
synchronously, in the handler. Under SimNodes nothing is delivered while it waits, so it waits its deadline; on a
real cluster it holds an io thread, and a cut peer holds it the call deadline. Everything else waits behind it: the
commit in `confirm`, its offers in `push_history_to_peer`. The heal case
(`ASplitsTwoWritesConvergeByMaintenance...`) passes but takes 307 s, the same wait. Second, smaller, same law:
maintenance's `read_group` imports history from every certificate witness (`import_history_from_peer` through the
unbounded `call()`, `heads/exchange.cpp` read_group's history_sources loop) under the mutation lock; a cut witness
holds it. Both break `docs/principles-and-laws.md:233` ("no function called from bounded work may hide an unbounded
subordinate operation"). **The maintainer's decision (2026-12-02 evening): bound the fetch at 2.5 s** (not
refuse-and-fall-back): the handler's tree-node fetch waits at most 2.5 s. The witness imports to be bounded the same
way, asked at once (the survey's decision covers them). Test first: the SimStore case above, and the heal case's
307 s must drop. Ilmarinen keeps its case skipped until a commit comes.

**1b. Finding (Ilmarinen's live cluster on fc97bdc, 2026-12-02; confirmed by reading, not yet by test): a node
that hears none of its peers answers caught up once they leave the roster.** `CaughtUpTracker::roster()`
(`heads/caught_up.cpp:126`) erases a peer on `RosterChange::left` from `_peers` and from every pending query's
holders, so after `dead_after` the holders are counted from the live roster, not the space's holders: with both
peers gone, `decide(0, 0, ...)` is true (majority: 2*(0+1) > 0+1). Ilmarinen's design 4.5 rests on the opposite: a
node cut off from the majority must not serve a fetch that could miss an acknowledged push. **ON HOLD (the maintainer,
2026-12-02 evening):** the maintainer told Ilmarinen every write is accepted even on a lone node, which may reverse
Ilmarinen's need; wait for Ilmarinen to confirm the shape, then check with the maintainer before building. The
candidate: holders counted from the space's own record of who holds it (the certificate witnesses, or the members
that ever answered), a holder that left counting as unheard. Test first in SimNodes: three nodes, a space on all,
stop two, step past dead_after, fresh caught_up on the third must be false. Ilmarinen adds a skipped test of the
same shape on feature/repo-store. **Dropped (Ilmarinen, 2026-12-02 night):** its shards serve their own view when
alone, so a departed holder dropping out of the comparison is fine; nothing to build unless it asks again.

**1c. Owed copies (Ilmarinen's live cluster, 2026-12-02 night; confirmed by reading). The maintainer's decision
(2026-12-03): fill it in 0.6.0, durably.** A DATA object written at `persisted` while its replica targets are down
is never copied to them when they return: the write's target is min(replication, active nodes)
(`store/distributed_store.cpp` ~1129), prompt replication queues only when 0 < success < target (:1396) and is
in memory, 2 copies, 5 tries; a dead member's ticket replica is `Awaiting::none` below `durable` (:1370-1375), and
`on_roster` (:2036-2061) catches up only `Awaiting::dead` from an in-memory ticket (4096 kept); repair covers only
the owner's inventory. The design: a durable per-node record of owed copies, written with the object, drained on a
peer's return (roster event) and by repair's pass, cleared when the count is met; a per-object copy-count query on
`Context::Objects`. Every hosted system and every level. Ilmarinen told (it must not register a
ReachabilityProvider: one per domain, the node owner's, and it drives GC). Test first in SimNodes: three nodes, two
stopped, a persisted write on the third, the two restarted, the third stopped; a read on either answers the bytes.

**Finding 1d (2026-12-03, build node B, on bae5868 with the deferred handlers): an accepted head whose tree a holder
lacks.** The cut case passed 5 of 5 alone (about 6 s each; the heal case 5 s), but failed once in the full suite
(1288 ran, 1216 passed, 71 skipped, this 1 failed): cut=2, the commit on node 0 ended at 3.3 s "tree node
unavailable: 4b63560a...". Node 0 held a head from node 2's previous commit (cut=1, accepted by {2, 0}) without one
of its tree nodes, and with node 2 cut off no peer had it. To find out: does node 0 adopt that head without having
applied its delta (the accept path, or `Space::follow` on a caught-up true), or did the import fail its 2.5 s fetch
and the head still move? Whatever the path, a head a majority accepted must have its tree on that majority before
any of them counts it (Ilmarinen's goal: survive any one node going down). Test: the cut case itself, repeated, or
narrower once the path is known. Log at `/root/dagda-060/build-ci/defer-suite.log` on build node B. **How (the
maintainer's order, via the coordinator):** find the deterministic cause (injected time, a forced ordering of the
race); at most 10 repeats while hunting, none to confirm; the fix is proven by a test that fails every time without
it.

**Cluster focus (the maintainer via the Lir Development Cluster, 2026-12-03):** an operational Ilmarinen cluster on
the three external nodes; Dagda 0.6.0 is its hard blocker. 0.6.0's critical path is what Ilmarinen needs: owed
copies (1c, durable, drained on a peer's return), the per-object copy-count query, and caught-up (contract 5,
already on develop, df94647), plus finding 1 (its cut-off case). Anything else that would delay the tag goes after
it. **Revised (the maintainer via the coordinator, 2026-12-03): a version is only a label; work something waits on
moves into the unreleased one.** 0.6.0 carries, in priority order: finding 1, owed copies with the copy count,
caught-up (done), and the lease-bound secret (`TODO/2026-12-01-lease-secret.md`); Manannan 0.5.0 ships right after
the tag. Expected ready for the maintainer's tag: 2026-12-11.

**Lir's two questions of 2026-12-02 (they never arrived; answered here, 2026-12-03, for Lir to pick up):**
- (1) Does a node's head watch fire on a peer's commit and after a heal with nothing on that node reading, and
  within what limit? Yes, with maintenance on (`MaintenanceOptions::automatic`; `SimStoreOptions::maintenance` is
  off by default, which is why 0.5.1's SimNodes reads stayed stale). A peer's advert (sent when its committed head
  moves) or a heal's roster event leaves demand; the next maintenance pass (`MaintenanceOptions::interval`, 1 s)
  merges and the watch fires. A failed run is retried within `convergence_settle` (1 s) of the next event and at
  most `convergence_max_delay` (10 s) after the first; with no new event it waits `retry_backoff` (30 s doubling to
  300 s). That is the background exchange per open space Lir recommends; no polling. Documented in
  `docs/guide/registers.md` ("How soon the nodes converge") on `feature/convergence-bound`, landing with finding 1.
- (2) A conditional remove of the owner entry on a clean disconnect: yes. A register remove takes a
  `RegisterExpect`; `RegisterExpect::at(version)` with the version this node wrote removes it only if the key still
  holds that version. It is checked against this node's view only (two nodes can each pass, the merge then decides
  by order), so keep the per-key expiry tied to the session expiry as the backstop, as Lir's client-id design
  already does.

**2. Lir's convergence bound** is written (`docs/guide/registers.md`, "How soon the nodes converge", and CHANGELOG)
on `feature/convergence-bound` with the SimNodes heal case; it lands once finding 1 is fixed and the case passes.
Then tell Lir it may cite the bound.

**3. SimStore: a tree-shaped majority space's first commit never answered** (the test text in
`build/sim_store_majority_split.cpp.txt`). Likely finding 1 or the majority offer, both seen under a split: rerun it
once 1 is fixed, before Ilmarinen relies on it.

**4. (Done, fc97bdc.) Ilmarinen's second note:** after a majority commit, a fresh `caught_up` on another node answers true while that
node's current view (Heads::lookup at none) does not yet hold the commit; a read at `answer.at` does. To judge: the
view should follow a fresh true, or the caught-up guide says to read at `at`. **The maintainer's decision
(2026-12-02 evening): the view follows a true.** Before `caught_up` answers true, the node adopts the head it confirmed
into its current view, so a read at none right after sees the commit. Test first, for 0.6.0; Ilmarinen told.

**Pi trees** (scratch, safe to overwrite): build node A `/root/dagda-health` (develop plus the convergence branch, built);
build node B `/root/dagda-060` (Dannan 0.13.0 installed in `build-ci/dannan`, fc97bdc plus `feature/convergence-bound` built). Both on Dannan
0.13.0. Shipping with `git archive | tar x` stamps the commit's time: touch the files that changed since the tree's
last build, or extract with `tar xm`, or ninja skips them.

**0.5.1 tagged 2026-12-02** (annotated, on main 9f72886, the maintainer's word for this session to cut it). Lir
and Ilmarinen told; Lir asked to pass it on to Manannan and Macha. Its debs on `libdannan0.13` are the maintainer's.

**0.6.0 on develop so far** (Dannan 0.13.0, contract version 6): store health readiness checks (7dc0883), the
caught-up signal (df94647), the docs backfill (6eb7da2), the lease-release chain, the majority offer, every survey
bounded and the caught-up view (above).

**Still to do for 0.6.0** (before its tag; sanitizers once, as part of cutting it):
1. Rebase `feature/convergence-bound` on develop, run its SimNodes heal case and the majority split case (item 3),
   and land it; tell Lir it may cite the bound.
2. A guide section for the store's readiness checks (the docs gate: no release without docs for all it adds).
3. The version: CMake `project(VERSION 0.6.0)`, `debian/control` (`libdagda0.6.0`), CHANGELOG heading, the version
   case; then the full local matrix once (minor release), main on the maintainer's word, and the tag is the maintainer's.

**Owed:**
- Lir (2026-12-02, client ids on D6 registers; written on `feature/convergence-bound`, lands after finding 1): state
  the background convergence bound in `docs/guide/registers.md`, and add a SimNodes case with maintenance on: a two-node heal whose loser's watch fires and whose `changed()` shows
  the winner. The bound: a peer's advert or a heal's roster event leaves demand, and the next maintenance pass
  (`MaintenanceOptions::interval`, 1 s) merges. A failed run is retried within `convergence_settle` (1 s) of the next
  event, and at most `convergence_max_delay` (10 s) after the first; with no new event it waits `retry_backoff`,
  30 s doubling to 300 s. Lir cites it only once it is documented. Lir's "only its own writes" finding came from
  `SimStoreOptions::maintenance` being off, which is the fixture's default; Lir now turns it on. Lir's client-id
  design: a conditional put with `RegisterExpect::absent()` when a live connection's key reads absent, an expiry
  tied to the session expiry with batched refreshes, and no remove on DISCONNECT.
- Lir: tell it when 0.6.0 has a date (it merges wills only at the tag).
- Ilmarinen and Lugh: they write against caught-up; tell them when 0.6.0 is tagged.
- Kvasir (offline, via the coordinator): answers to the acceptor store's four questions
  (`TODO/2026-12-01-acceptor-store.md`); build it once they come.
- Manannan: the lease-bound secret (`TODO/2026-12-01-lease-secret.md`) builds on Dannan 0.13.0's revocation watch;
  tell Manannan when it is on a branch.
- Dannan's Boost 1.92.0 package comes with Dannan 0.14.0 (mid-December), and Dagda moves in its minor on 0.14.0.

**Pi trees** (scratch, safe to overwrite): build node E `/root/dagda-cu2` and `/root/dagda-051`; build node A
`/root/dagda-health`. Each has `build-ci/dannan`, Dannan 0.13.0 installed, and an incremental `build-ci/dagda`.
To ship a tree: `git archive HEAD | ssh ... tar x` into the tree, keeping `build-ci`. Build: cmake with
`-DCMAKE_PREFIX_PATH=build-ci/dannan`, Release, testing on, warnings as errors, `-j` no more than the cores claimed,
nice 19. Filter the suite's output to gtest's summary lines, so the counts survive.

**Rules in force** (the maintainer, 2026-12-01; CLAUDE.md and memory carry them): sanitizers only as part of
cutting a release, once (reruns only to fix what that run finds, or a bug hunt); CI runs sanitizers only on main;
no test repeated more than 10 times, flakes made deterministic; never re-gate on a Dannan patch; long jobs in the
background with one wake-up; release claims at once; work continuously down the plan, asking the maintainer only
with interactive questions.

## Start here (a fresh session)

1. Read "Resume here", then "Next".
2. A failure the Macha session reports in a Dagda release still comes first: test first, gated on a Pi, and the
   commit sent back.
3. Then "Next" in order.

Work goes on `develop` or a feature branch from it, squashed onto `develop` as one commit when gated. Merge and push
as needed; releases (tags, main) are the maintainer's. Nothing is running on the Pis unless the board says so
(`claims_list`).

Gates (the maintainer, 2026-12-01, `CLAUDE-STYLE-2026.md` under Tests):
- The full local matrix (ASan, UBSan, TSan, fuzz, coverage, tidy, package) runs only for a minor release (x.y.0), and
  once. A finding is checked by the one configuration that found it, never by rerunning the matrix.
- A patch release (x.y.z) or a branch gets a release build and the suite on the cluster.
- **Sanitizers: releases only, once per release.** Only as part of cutting a release; reruns only to fix what that
  run shows, and a bug hunt. Hosted CI runs them only on the push to main that cuts a release, read when it ends,
  never watched.
- Move to a new Dannan only at a minor release, or for a fix it carries. A Dannan patch release never re-gates Dagda.
- Long jobs run in the background with one wake-up at the end; the claim is released the moment the step ends.

## Where it stands

- **0.4.0, tagged 2026-11-23** (main `e90b0ba`, on Dannan 0.11.1). Debs published. Macha keys on it by version.
- **0.5.0, tagged 2026-11-29** (main `13ae9ff`, on Dannan 0.12.2): D6 registers, D5 head-backed leases, majority
  commits, reads at a named head, SimNodes, the docs gate. Debs published 2026-12-01. Macha 0.97.0 and Lugh 0.7.0
  build against them.
- **0.5.1, tagged 2026-12-02** (main 9f72886) (Dannan 0.13.0): the audit's bounds, Ilmarinen's
  findings, owner reads (contract 4), the TimeWait fix through Dannan 0.13.0. Gated on build node E (1257 ran, 1185 passed,
  71 skipped) and hosted CI green on main. Record: `COMPLETED.md`, 2026-12-02.
- **0.6.0 accumulating on develop** (see "Resume here").
- build node E cannot run clang-19 TSan (47-bit VMA); use another Pi for a TSan bug hunt.

## Next (in order)

1. **Any failure Macha's suite or its rehearsals find in Dagda**, first.
2. **0.6.0** ("Still to do" under "Resume here").
3. **After 0.6.0, in order:**
   - **the durable AcceptorStore**, beside Dannan's `agree::MemoryStore` under its interface; waiting on Kvasir's
     answers (`TODO/2026-12-01-acceptor-store.md`). Kvasir's step 4 also waits on Dannan 0.14.0;
   - **the lease-bound secret** for Manannan (`TODO/2026-12-01-lease-secret.md`; the maintainer confirmed it
     2026-11-30, Manannan's Decision 19). The secret is sealed by AES-GCM under a fresh data key; that key is wrapped
     to the holder's X25519 key at the lease epoch, and split k-of-n by Shamir to custodians, each checking the lease
     before it returns its share. Too few shares leaves a parked "needs re-entry" floor. On revocation the key is
     rotated and re-split. Defaults n = min(members, 5), k = n/2 + 1. The secret is never printed or logged, every
     listed property is tested, and no RSA is used anywhere;
   - the rest of the docs backfill, most-used first: `Context` and the contract versions, heads, durability and
     AckLevel, then repair;
   - the notifying TimeSource for the TSan stalls (Dannan 0.12.0), and `dagda.spaces` readiness;
   - D9 logs (Lir QoS 1/2, Lugh P8.7, AthenaSIP's call records, a log keyed by time, newest first; Lir's offline
     queue: a log's identity is (stream key, dot)), D1/D2 placement, per space (Lir, Lugh, Kvasir; Ilmarinen's shard
     spaces are its unit of placement), and contract v2 (Mimir stage 5). AthenaSIP's requirements
     (`../athenasip/TODO/2026-11-23-dagda-requirements.md`) add a second user to TTL, sum-merged counters and the
     time-scanned log;
   - **Boost 1.92.0** in Dagda's minor on Dannan 0.14.0, never alone (Asio types cross the boundary): Build-Depends,
     `tools/ci.sh`, the workflows and the Pis take Dannan's stack package. No code change expected;
   - Dagda's own threads and disk onto the SimNodes world's schedule and `test::sim::Disk`, so a seed replays exactly;
   - FetchContent consumability beside a FetchContent'd Dannan;
   - config: YAML is the source of truth; flags and environment variables override any key through
     `dannan::config`. For `dagda-tools`, when their config is next touched;
   - then D-5 (parallel head replication) and D-2's interim (tombstone maturity on Dannan's hybrid clock).
4. **Kept from earlier plans, not yet scheduled:**
   - Coverage (the maintainer, 2026-11-20: about 100%). The first figure was 93.7% of lines and 96.3% of functions
     (GitHub CI, 9300f62); the gaps are a backlog, and each feature lands covered.
   - The stack's converged plan (the coordinator's `TODO/2026-11-20-cluster-stack-placement.md`, "Dagda", items
     1-13): retire and drain; the catalogue's admitted readers; a set-aside head never dropped silently; Space taking
     Macha's short-file fix (below) and a heads migration for Macha; `DataWorkContext` co-owning its counters; group
     commit generalised; raw syncs through `storage::FileSystem`; keep owning what Macha aliases.
   - Dannan reuse not yet checked off (from the 0.10.0 read): `RetryPolicy::unbounded` for the hand-built policies
     (`heads/exchange.cpp`, `store/availability.cpp`); Dannan's durable directory syncs for Dagda's own;
     `test::RecordingSink` for `test/fixtures/ledger.h`; `encoding::hex`; fuzz targets for Dagda's decoders;
     `test::SteppedTime(poll)` for the cluster fixture's `CoarseTime`. Verify each against the code before doing it.
   - Outcome/Fault and AckLevel mapping agreed with Dannan for 0.11.0 (`COMPLETED.md` archive of 2026-12-02 has the
     whole mapping): Dagda's public results become `Outcome<T>` in a minor of their own.
   - **Space follows Macha's short-file rules** (b0b037c), test first, after `test_a_set_aside_head_leaves_the_view`:
     `cache_record` never moves the view off a record covering this node's latest commit; the sole usable head
     displaces a cached record not in its past; a view-ordering contract in clocks for `watch()` and
     `current_generation()`. Then tell Lugh and Lir that `covers()` compares a view with what they wrote.
   - **Power-cut cases for `dagda-migrate`**: raw syncs through Dannan's `storage::FileSystem`, directory syncs into
     parents, then cases on Dannan's simulated disk that drop unsynced writes at each step.
   - The rest of harness phase 2; the slow-disk run (device-mapper delay over a loop file on one Pi, a note on the
     board); the pool's TimedLock; slices 2 to 5 and the follower's lag (Lugh P8.5), paused.
   - Open in D5's design (`TODO/2026-11-23-head-backed-leases.md`, case 5): a release names no epoch yet. Check it
     against lease-release when that lands.

## Waiting on the maintainer

- The annotated tag `0.5.1` on main 9f72886, then its debs.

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
