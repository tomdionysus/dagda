# Dagda - Active Work

Last updated: 2026-12-30 (UTC). `COMPLETED.md` is the record; `README.md` says what each dated design file is and its state.
The maintainer: complete the TODO autonomously, flag him for the apt upload. Every hosted system gets up to date on Dannan and
Dagda; nothing outside the 0.8.1-to-0.9.0 line starts (2026-12-07).

## Resume here

Rationalised 30 December, 10:50Z. The resume notes before this (the audit, the review rounds, the collection rule's red tests, the cross-version harness, who waits on what to 29 December) are archived word for word in `COMPLETED.md`, "29 December: the plan's resume notes, archived".

**The mission (the maintainer through the coordinator, 29 December, 19:14Z):** finish the Dannan and Dagda work so that Ilmarinen is useful again. Ilmarinen builds on 0.9.0. Each fix goes to the coordinator as it lands.

**The order of work (Decisions, 2026-12-29: every major review finding rides 0.9.0):**
1. **Fix 4 and the docs change: landed on the branch, 30 December** (78c6a764 fix 4 with M4/M5; 2860535c docs; ee2eb1ea develop merged in; all local). Record in COMPLETED.md, "30 December: fix 4". Whole suite after M4/M5: 2503 ran, 2442 passed, 9 skipped, 52 failed = the 51 by name (`build/scratch/before51.txt`) + `SimStore.ASplitHeldPastTheBackoffConvergesPromptlyOnceHealed`, which passes alone both ways in an A/B. **LDC (MINE):** no rerun for a pass; force it once: 2 cores, the case and a CPU hog pinned to one core, same nice (`/srv/dagda-fix4/split-hog.sh`, queued on build-host-1). Fails: a real-clock dependence, and item 6 steps (i) and (ii) move ahead of G8. Passes: an open finding, read the heal path further before G8. Fix 4 counts as committed; it lands with the branch. **Forced 30 December, 10:55Z: passed under the hog (241 s), so outcome (b): an open finding, cause unknown.** Read so far (exchange.cpp on the branch): after a heal, `repair_turn` (:2259) absorbs the event and requests demand; a retry trigger is noted only when the turn is dirty (:2268, :2284) or a request finds demand already pending (absorb_events :2219); `retry_trigger_due` (:2231) clears a failed run's backoff within min(first + convergence_max_delay, last + settle). No ordering that skips the trigger found yet. Next, before G8: a probe in the case (as M5's) printing `_retry_due`, the trigger and catch-up counts after the heal; run it in the suite's own order (the SimStore suite in one process, since alone it passes), forced under the hog; then read on from what it shows. **LDC (30 December, accepted (b)):** once, not repeated; the probe also prints the live thread count and pending timers at the case's start. If it fails only after other cases in one process, the lead is state carried between cases (a static, a thread or timer left running, a pool not stopped): an IoC finding in its own right. The probe is not committed; the mend and its red are. **Run 30 December, 11:05Z: passes in SimStore order too** (23 cases, one process, under the hog; 2 threads at the case's start, 39 at the heal; agreed within 1 s of world time after the heal). Not reproduced alone, under the hog, or in SimStore order; the suite had 1644 other cases before it (whole.log's RUN lines; "about 2160" was a log line count). Asked LDC: (i) the whole prefix once with the probe, or (ii) carry it open and diff at the next gate (recommended). **LDC ruled (i), MINE, not blocking G8:** the suite's whole prefix once, with the probe (`/srv/dagda-fix4/split-prefix.sh`, fix 4 source); more than 2 threads at the case's start is carried state and a finding even if it passes; a pass with 2 threads makes it an open finding with that evidence, diffed by name at every gate. G8's reds start meanwhile. **Run 30 December, 13:00Z: passed (241 s); 1 thread at the case's start, 39 at the heal; agreed within 1 s after it.** Same 1645 cases in the same order as the whole suite (RUN lines byte-identical), pinned to one core with no hog; 34 failed, all among the 51. **An open finding** (LDC accepted): failed once, in the whole suite after M4/M5, on 2 cores; diffed by name at every gate.
   - **Next on the branch, first:** ee2eb1ea compiled clean (30 December, 11:14Z). The split prefix run is running on build-host-1 (1 core, `split-prefix.sh`, `dagda_tests.probe`; result to LDC). G8 (1)'s red, 539c95a6 `DistributedStore.ACopyAFullMemberRefusesIsOwedToItAndPaidOnceItHasRoom`, was seen failing (1 ran: owed_count 0, the member never paid). **G8 (1) landed, mend ca294b3d:** a 507 (peer or local) can pass and stays owed to that member; a write that landed nowhere owes nothing, so its refusals stay `refused`; `WriteCopiesTwoUsesAFallbackWhenAPreferredOwnerIsFull` now expects the full owner `pending`, 507 named (asked LDC to confirm that reading of (1)). Affected suites: 615 ran, 594 passed, 3 skipped, 18 failed, all among the 51. Told LDC and the coordinator. Next: G8 (2), red first.
   - **Landing rule (LDC, MINE, 30 December):** 0.9.0's items go on feature/space-references, each red first with its named cases green; the branch reaches develop whole when the 51 are green and the whole suite is. At every gate diff failures by name against the 51; a new name is mended before the next item. CrossLine's six (released 0.7.0/0.8.6 binaries on the host) are in the release gate.
   - **Unbacked until the user answers the push question:** bundle `build/bundles/space-references.bundle` (the branch, feature/upgrade-check, develop), refreshed at each gate.
3. **G8 with R2-1, red first.** **Read 30 December (ee2eb1ea):** a write's debt is `note_owed` (distributed_store.cpp:2008, :2832), taken only when a member's replica is `pending` and not awaiting a barrier (:1985). A call's `refused` is Dannan's `!try_later` (:78-82; message.cpp:36-48: 0, 429, 500, 502, 503, 504 pass), so 507 is `refused` on a peer (:526) and on this node (:1787, busy false), and a 507 member is owed by nobody: the ruling's (1) hole, the first red. 503 and 429 are already `owed to repair`. The red's fixture: `Cluster` with `interpose` returning `Handled::failed(507, ...)` (store_distributed_store_test.cpp:2673-2678, the `refuse` helper) and `owed_count()` (distributed_store.h:919), as `AnOwedCopyIsNotSentToAMemberThatDoesNotSayItLacksIt` (:1716) does. Then (2): a 501 or wrong-domain refusal owed to the next holder by the placement walk, its evidence naming both. The coordinator's ruling is under Decisions (2026-12-29, no copy short of R is owed by nobody): cases (a) to (e). With it go the claims ledger's recorded bit, the stopping member's 503, and the three compaction mends (below), plus a ClaimDebts case that nothing held compacts with no warning (its guard, claim_debts.cpp:327, has no case; LedgerOwedCopies.AJournalWithNothingOwedDoesNotGrow covers the owed-copies side). Forge3's 130 "compaction failed" warnings (Dagda 0.7.0) were the empty-set rename fault mended in 0.8.5: no debt was lost by them (told the coordinator, 29 December). The leading inferred cause of the forge fault (the coordinator, 29 December) is 0.7.0's CONTROL offer, which reached only the nodes present and recorded no debt (mended in 0.8.0), with Ilmarinen's skipped offer; R2-1 comes after. Tell Ilmarinen when G8 lands.
4. **G12 (R2-5 to R2-7) with M2 and G11.**
5. **M1, R2-2, R2-3, R2-4 and the rest of the G cases** (G1 to G10; the survey found no multi-node case with N > R). For R2-2 (`write_copies`): choose to honour it, validate it or remove it, and tell the coordinator why.
   - **G9, the head offer is dropped when it fails (by reading, 30 December, sent to LDC).** `Exchange::replication_loop` (exchange.cpp:1651) offers a commit's head once to every active node; `take_owed()` empties the debt and a failed offer is logged "deferred" (:1686, :1690) and never owed again, so only repair (on demand, 30 s backoff) delivers it. Ilmarinen's node-away case saw a shard commit reach no node in 60 s of world time. Red: five simulated nodes, every_node(), one commit, 60 s advanced, no read; assert each peer's committed generation (the offer) and `current()`/`local()` (an accepted offer only notifies watchers, space.cpp:723-731). Mend: a failed offer stays owed per node, retried on the injected clock with backoff, until held or the node leaves; away members not waited for. **LDC (30 December): in G9, in the plan's order, not sooner** (Ilmarinen's reinstall waits on 0.9.0 whole); asking Ilmarinen for the "deferred" line. Ilmarinen's `Repositories::ref` (repo/repositories.cpp:164) reads `Heads::lookup` with no `at`, i.e. `Space::current()`, the installed view: assert (ii) through that read.
   - **G9, Ilmarinen's evidence (30 December):** at 0.8.6 its case (`RuleReplicationTest.DISABLED_EveryNodeAnswersTheRefOfAPushMadeWhileOneWasAway`, 5 nodes, R 3, write_copies 2, node 3 away during the push) logs no "metadata head offer deferred"; only the writer answers. So the cause is one of: (a) offers accepted, `current()` not refreshed; (b) `acceptance(head)` empty, skipped silently; (c) no head owed. The zero is not yet a reading: LDC asked Ilmarinen to show that dagda.heads debug reaches its sink. The red case mirrors that world; its counts of empty acceptances and headless owed sets are assertions (zero), not printed numbers. Whichever of (a), (b), (c) is found is mended under G8's principle (no head owed by nobody), not logged.
   - **G10, a read settled by this node alone says so (LDC, 30 December).** A peer cut off for a whole survey_call goes in `missed`, not `read->left` (read_group), and with one head the view is installed `converged` with no why (settle_heads :1402); `SpaceView::unheard` names the peer. Red across reads, two and five nodes: unheard names the refusing member, `from` is not converged, the why names it. Placed in G10, after G8 and G12 (LDC accepted, 30 December).
6. **The IoC findings**, with the check widened red first; then the minor findings, in batches by file.
   - **Dagda's threads off the real clock (LDC's ask, Ilmarinen's finding, 29 December).** `run_paced` (test/fixtures/sim_nodes.h:46-72) paces every simulated world to real time, because Dagda's own threads run in it. The check's thread exemption (contract_ioc_check_test.cpp:68-85) lists 14 files: Exchange, Spaces, the migration pipeline, Node, DistributedStore, DurabilityDomain, LocalStore and StorageServer. Shape (Dannan's answer, under Decisions): Dagda's work runs on a `sched::WorkerPool` with `schedule` set, each task a world event, no new runner and no parked count. Parts, red first, the red a SimStore case whose simulated hour passes in a stated number of wall seconds:
     (1) every thread and pool comes from that pool, wired at the root, and the exemption list goes. **Placed by LDC: in this item, after the narrow IoC findings.**
     (2) every wait is on the injected time source, woken on advance (`DistributedStore::time_advanced` is the pattern); the survey list is under item 8. Includes `space.cpp:668`'s 1 ms sleep (LDC's ruling). **Placed with (1).**
     (3) blocking waits (synchronous peer calls on store workers and in Exchange) become callbacks, so the world steps freely and seeds replay. **In 0.9.0 (the maintainer, 2026-12-30, through LDC):** with Dannan's answer, (1) and (3) are one piece. LDC placed the survey: groups A and B are part (2), except peer_call.h and control_objects.cpp, which go with group C in (1)/(3). Step order sent to LDC: the red SimStore case, then (2), then (1)/(3) with the exemption list removed.
7. **Fix 5** (the stall case, `build/wt-stall`, staged at build-host-2 `/srv/dagda-stall/run.sh`): run, commit, ask before the push, tell the coordinator. **Fixes 6 and 7** (`305dd116`'s red with `bad_copies_held`; the cross-version cases into a gate).
8. **The re-gate** (suite, ASan+UBSan, TSan, hosted CI), then the tag question to the maintainer.
   - **Owed to LDC before the re-gate (29 December).** Ilmarinen's R1a red on 0.8.6 (1366 s, about 4 x 330 s) is the serial CONTROL offer, mended on develop on 14 December (e9fb923a, red ec9395e7); it is in no tag. (a) A case: five nodes, node 0 cut both ways from all four; `offer(ids, deadline)` answers by its deadline, `given_up` names all four, and there is **a ControlDebt per peer** (the existing case has three nodes, one-way, and asserts only `control_owed_count() > 0`). **Asked back (30 December):** a ControlDebt is per object by the maintainer's design (ledger/owed_copies.h:32-59; an offer debt is owed to every node not holding it, and names no peer). Recommended to LDC: assert exactly one debt for the object, then heal and see it paid to all four. **Agreed by LDC (30 December):** assert `control_owed_count() == 1`, then 0 after the heal, with each of the four holding the object. (b) The real-clock survey: **done 30 December**, `2026-12-30-real-clock-waits.md`, sent to LDC. No product code reads the real clock; every condition-variable and future wait counts real time: ten sites re-read the injected time after a real slice (A), seven wait in real time (B; `peer_call.h:27`, every synchronous peer call, is part (3)'s root), and four raw `std::async` sites are part (1)'s.

**Review outputs, untracked:** `build/scratch/review-2026-12-29.md` (round one, M1 to M9), `build/scratch/review-round2-2026-12-29.md` (round two, R2-1 to R2-16 major). Unfixed security findings live only in `build/security-notes.md`.

**G8 and G9: Ilmarinen's five claims, answered by reading and accepted by the coordinator (29 December, late; lines from feature/cluster-base 8b4922e1).** What they add to step 3:
- A head is not lost by a restart: it is stored before its acceptance, and `Exchange::attach` advertises the generation (exchange.cpp:189-191). `_owed_head` is only the prompt offer. Claims are durable in `ClaimDebts` (space.cpp:996-997, distributed_store.cpp:2356), and `queue_owed`'s drop (space.cpp:1019-1034) bounds only the prompt queue. **The hole:** `owe_claims` returns 0 without `_claim_debts` (:2357). The debt-recorded bit and the Status fault of the G8 ruling cover the claims ledger too.
- **The stopping member (the coordinator's ruling):** a write to a member that is stopping gets 501, because `~StorageServer` unbinds its routes (storage_server.cpp:89) while the extents advert stands. The mend goes at the cause: withdraw the extents advert and answer 503 "stopping" before unbinding. A write during a stop is then passing and owed to that member, and 501 stays a lasting refusal, owed to the next holder under (2). Red first: a write to a member mid-stop, asserting 503 and a recorded debt. Of Dannan's router refusals, only 501 (no route, scheduler.cpp:357; no handler, session.cpp:257) is not `try_later`.
- The fallback copy of (2) comes from the same placement walk. Its evidence and record name the member it stands in for, and it counts as that set's copy, not as a stray (M1 and case (b) assert it).
- **Compaction** (owed_copies.cpp:250-284, claim_debts.cpp:324-351) loses no debt. Three mends, red first through a fake files port that fails the rename: (a) a failed reopen leaves `_journal` null; (b) a persistent failure rewrites and replays on every operation, and the journal grows without bound; (c) `std::filesystem::remove` and `rename` bypass the files port, which also goes in the IoC findings. The coordinator is asking Ilmarinen for forge3's error text.

**After 0.9.0, agreed with the coordinator:** a live, consistent, local snapshot of a running node's stores (asked by Macha for the maintainer's daily backups). It is general, not shaped for one project. Its release is a version number, so the coordinator puts it to the maintainer when 0.9.0 is near. Macha is told so.

**Open questions for the maintainer, not ruled** (carried): what "strict" means for a read; that merged data needs no founding; that one place decides whether a node may vote; the law text; Ilmarinen's held-token question; `durable` after a clean stop.

**Due reds on feature/space-references until their steps:** LedgerShadowClaims, NodeSpaceCollection, ShadowOrigin, StoreUnkept (the freeing round), `NodeDeclaredSpaces.WhatAMergeBringsStaysWithThePeersHeadThePrimary` (the arrival walk), cross_line_test's four (the v20 marker at open).

**Local commits on feature/upgrade-check, none pushed:** the plan commits from `c8a832e4` to the last. Every push waits for the user's own yes in this console.

**Older working notes** (to 26 December): `2026-12-26-working-notes.md`.


## Later work and open items

The sections "Later work, in order" and "Open items" (mostly of 7 to 13 December, before 0.9.0 became the one release) are archived word for word in `COMPLETED.md`, "29 December: later work and open items, archived for triage". Anything still live in them comes back here when its turn comes in the order above; until then the order above is the whole plan.

## Decisions

- **2026-12-29, LDC (MINE), with Dannan's design answer: Dagda's threads come off the real clock.** Parts (1) and (2) of the threads item ride 0.9.0's IoC batch; part (3) waits on the maintainer. The runner is Dannan's `sched::WorkerPool` with `schedule` set (dannan/sched/worker_pool.h:59-64), not a parked count in the World. Reason: under the simulation it runs each task as a world event, so seeds replay. A count would make stepping safe but leave thread order free, and it carries two hazards, a thread busy for ever and the wake race.

- **2026-12-29, LDC (MINE): the undeadlined `Control::offer(ids)` goes at the first contract change after 0.9.0,** and 0.9.0's CHANGELOG says so. Its 330 s default holds callers, and Ilmarinen moves to `offer(ids, deadline)` at its pin. The 1 ms real-clock sleep between mutation retries (`space.cpp:668`) is an IoC finding.

- **2026-12-29, the coordinator: no copy short of R is owed by nobody (G8).** (1) A refusal that can pass (507, 503, 429) is owed to that member. (2) One that will not pass for that member (wrong domain, version, quota, 501) is owed to the next holder placement chooses, and the evidence names the refusal and the new holder; a bad frame is our fault, owed and logged as an error. (3) A typed "debt recorded" bit: false when there is no node-local key, owed_copies is off, or the ledger write throws; a write asked at replicated or higher then fails with that evidence, and a persisted write stands but says the debt is unrecorded. (4) A node in service with no node-local key, or owed_copies off, is a fault in Status; owed_copies off is for tests only, as its options doc says. (e) After a restart every debt from (1) and (2) is still paid. Reason: the maintainer's rule that a short write is owed and paid back; the reading found 507 and every 4xx owed by nobody, and evidence saying "owed" with no record.

- **Every major review finding rides 0.9.0 (the coordinator, 2026-12-29, MINE; both rounds accepted).** Reason: they are the point of the release under the milestone rule. Order: (1) M4 and M5 in fix 4, which lands once its whole suite is in; (2) G8 red first with R2-1 (a write that owes copies records the debt durably before it answers; the likely cause of Ilmarinen's forge fault, so Ilmarinen is told when it lands); (3) G12 (R2-5 to R2-7), with M2 and G11; (4) M1, R2-2, R2-3, R2-4 and the other G cases; (5) the IoC findings, the check widened red first, then the minor ones by file. R2-2: `write_copies` is honoured, validated against replication, or removed with a CHANGELOG note, the choice and its reason told to the coordinator. The false doc claims (M3, M7, R2-16, the README's Dannan version, LLMS.yaml) are corrected in one docs change right after the next commit lands: a doc claims only what a test proves.

- **Every milestone runs the distribution gate (the maintainer, 2026-12-29: "At each milestone, I need an automated, stated check that makes sure that these rules are obeyed. They are the literal point of the system.").** Dagda is a replicated distributed store: each object on its chosen copies, on distinct nodes and failure domains, never on every node; no node holds everything; a short write is owed and paid back; repair restores the copy count after a loss; heads replicate and converge on every member; a read where no copy is held fetches from a holder; a one-node answer never passes as the cluster's. The gate is a named multi-node suite with exact assertions, its rules stated in `docs/`. It runs at each step's landing and each release, with its counts in `COMPLETED.md`. A skip, or a filter that matches 0 tests, fails the gate, and no assertion is weakened to pass. Cases with one node or `write_copies = 1` prove mechanisms, never these rules. The coordinator's additions (2026-12-29): each rule in the doc names the cases that prove it, and a rule with no case shows as a gap, never as passed. Every rule about nodes holding copies also runs on real separate processes or nodes, not only in-process. Syncs to a build host use `rsync -a --checksum --no-times`, so a stale object is never counted: `--checksum` sends only what changed, and `--no-times` gives those files the host's time, so ninja rebuilds exactly them (`--checksum` alone keeps the old times and ninja skips the file; `--no-times` alone resends every file and forces a full rebuild).

### A catch-up that moved nothing and did not hear a member that is not away is a failure (the maintainer, 2026-12-30)
M5's case had a peer refuse the whole read: the read cut it off and settled on this node alone, with no why, so catch-up counted itself done. That held on develop too, set-aside or not. Now `Exchange::catch_up` counts such a read as failed and retries it with the usual backoff; members marked away are not waited for. Why: the notice named a peer ahead, and a read that did not hear it has not fetched. Chosen over proving only the set-aside mend with a test hook.

### A stopping member answers 503, never 501 (the coordinator, 2026-12-29, MINE)

A member that is stopping withdraws its extents advert and answers 503 "stopping" before it unbinds its routes. A write during a stop is then passing, and owed to that member by the ordinary rule. 501 stays a lasting refusal everywhere, owed to the next holder under the G8 ruling's (2). Reason: guessing on the client side whether a 501 was really a stop would hide the order fault, so the cause is mended instead. Dagda had proposed reading a 501 from a member that advertises extents as passing; the coordinator rejected it.

### A view says where its answer came from, by a typed field (the coordinator, 2026-12-29, MINE)

"Answer says so" is met only when no caller need match text: `SpaceView` gains a typed field naming where the answer came from (in 0.9.0, a contract change inside the planned minor), `short_why` kept for people. Every public read path hands back its view or evidence, or refuses. Names and values accepted as proposed (29 December, MINE): `held` the default, the label kept on the cached view until it changes, and a test that it does not stick past its cause. Reason: a caller that matches words in `short_why` breaks when the words change, and a read that hands back a value without its view hides that it was local.

### After the audit: fixes first, main back to 0.8.6, the own-head read says so (the maintainer through the coordinator, 2026-12-29)

"Resume, fixes first." Main gets a new commit undoing what followed 0.8.6, so it matches 0.8.6; no force push; candidate/0.8.7 kept. A read answered from this node's own head after a failed merge carries that fact to the caller through the API, its test first. Reason: 0.8.7 was not released, main is the last stable state, and a caller must not take a local answer for a converged one.

- **29 December, LDC's answers (MINE unless marked):** d, HIS: "Treat as disclosed": no rewrite, no force push; `feature/upgrade-check` may be pushed again; unfixed findings still only in untracked notes. c: pin Dannan `a83ecb30` (not `ef3a4732` until Dannan's run is green); what changes: wire 5, `Ports::boot_time`, `cluster::Reason::settings_unfit`, `ClassWaits::Outcome::gave_up` gone, the call returns `contract::Cancel`, `Answer::arrived()`; and `Agreement::serve()` refuses a store that does not keep the stamp floors: ours must keep `SlotState::stamp_floor` and `forget_floor` and answer `keeps_stamp_floor()` yes. **Checked: today `dagda/agree/durable_store.cpp:187-209` writes both as zero and refuses a record holding either, so the pin move adds them.** a: the late no-hold case takes the same replacement (committed `57c59125`). b: the freeing round's shape agreed, on these terms: its own deadline, a void or timed-out round frees nothing; the round number bound to the asker's incarnation; the watched-id bound reached refuses the round by name; holds for a message of any age, with three late-delivery red tests; one mechanism, a test for each use. Also accepted: a shadow never travels (three wire forms change, old ones refused by name); the operator check's own non-removing question; test 14 to the later rule; `dagda.gc.named_unclaimed`. The DATA leak (a copy never claimed on a node with no owner is kept for ever) goes in the guide and changelog as a known fault before 0.9.0. Open: LDC asks which parts of Dagda's step 5 need sets that move by the list (Dannan moves placement-moved sets to its step 5).

- *Decided (Dagda, 29 December): the check asks a question of its own, for either class, answered intact, absent or cannot say by a read that removes nothing; `have_valid_objects` stays repair's.* Why: the check must change nothing on any node, and repair's question may tidy away an empty file as it reads. An older node refuses the new name, which counts as cannot say.
- *Decided (Dagda, 29 December): a bad copy no peer can replace is one WARN line per object, however often it is asked for, and a figure of those held now (`bad_copies_held`) that falls as they are mended.* Why: the ledger lists the object as held, so no other count shows it, and a line for each ask would flood the log.
- *Decided (Dagda, 29 December): the operator check's `spaces` and `heads` count the lease space.* Why: it is a head space like any other, every node opens it, and leaving it out would be a space passed over in silence. The guide says so.
- *Decided (Dagda, 29 December): the operator check is a call on the running node, `Node::check_heads`, and its report lists only what is not known to be held; what is held is counted.* Why: a clean cluster's report stays small whatever the store's size, and "not known" can never read as lost, as it is its own state with the members waited for. A stopped run says it did not finish and is never clean.
- *Decided (Dagda, 29 December, to be told to the coordinator): a copy takes its holder's named claims by name, and the node that keeps it writes its own shadow; a shadow never travels.* Why: a shadow made on another node by a message stands for no named claim there, so no release would ever end it. It changes three wire forms, which 0.9.0 allows; an old form is refused by name.
- *Decided (Dagda, 29 December): the shadow claims' reserved origin is the 16 bytes `dagda.shadow.v1` and a zero.* Why: a fixed, readable value is found at once in a dump of the ledger, and a random draw meets it no more often than any other id.
- **29 December (the coordinator): the late claimer and the end time, as written.** The six changes to the accepted judgement and to the delete's record stand. No safety rests on the end time; the freeing round must hold for a message of any age, with the three late-delivery red tests. The put with no claim, and the debt it can lose over a restart, go in the API text and the guide. The repair's DATA push mend is agreed, once seen red. The whole suite runs on the tip before any landing.

- **29 December (the coordinator): a node-local space refuses a CONTROL object a value or the head names, by name, as it does DATA.** Its commits make no claim in the shared ledger, so nothing would keep the object or release it.

- **29 December (Dagda): the member looks at a message's end once, under the object's claim guard, not twice.** The guard is taken after admission, so that look covers both waits; one more straight after admission could not be shown to matter by any break. The count starts when the handler starts. No safety rests on it.

- **29 December (Dagda): a member that says a copy's claims are over there keeps its place among the planned copies until the next survey, and is never a keeper.** So it is not sent the copy again, no node past the owners is sent one instead, and no copy here is dropped on its word. Until the next survey only, because its heads may move on. `1bd78049`.

- **28 December, going back to v18 keeps the record of deletes.** It is re-sealed with the other ledgers and not a cause to refuse, unlike claims that name their space: v18 never reads it, so nothing is lost by it, and a delete it records is still true when the state comes forward again.

- **The seal's new envelope and the way back** (the coordinator, 28 December). In 0.9.0: both forms are read, and the new one is written only after every member runs 0.9.0 and the operator closes the way back by a recorded step, since an older build cannot read the new form.
- **A read's wait for memory** (28 December, Dagda's own, on the coordinator's order: refused at once when it can never fit, woken and not polled, a deadline on every background read).
  - What a class may ever hold is worked out from the budget's stats: capacity, less control's reserve, then foreground's, then the loader's. Not from Dannan's `Budget::declare`, which takes the reassembly reserve off too and throws when the numbers cannot be told apart. The next Dannan pin adds floors for the loader and for speculative work: they go into this sum with the pin.
  - One wait for each read, in place of 25 ms slices, so a read keeps its place in the queue. A caller only sets a flag to cancel and wakes nobody, so one thread looks at the flags of the reads that wait and wakes the budget; it sleeps when none waits.
  - Memory is taken before the DATA credit, so a read that waits for memory holds no credit from work that needs none. One extent serves the local stage and the cache.
  - A background read with no deadline of its own waits `control_call` at most, and its owner tries again; a foreground one waits `call_no_progress`.
- **28 December, the coordinator accepted Dagda's change to who sends CONTROL:** the nearest holder sends first; an object still on a peer's list after five to ten minutes (the default `control_retry_ceiling`) may come from any holder, which asks the peer first. Reason: a nearest holder that cannot deliver left the object with nobody to send it.
- **How a peer is sent CONTROL (28 December, Dagda's own):** repair keeps no queue of ids, only a cursor for each peer in its survey list and at most 1024 refused ids, so it adds no queue that grows with the store. (Since the any-holder change it also keeps, for each peer, the survey's list of one ceiling ago and the one before, so what a peer lacks may be held up to three times over; its cost is to be measured with the survey's.) A peer that does not answer the question is sent nothing and rests until its retry; the others go on. Objects short of copies go before DATA, the rest after it. The nearest holder sends an object; what the peer still lacks a retry ceiling later (five minutes) goes from any holder, or one that cannot deliver would leave the peer short for ever. The full list of choices is in `2026-12-11-repair-unnamed.md`.

- **CONTROL's push takes two turns, around DATA's step** (28 December, Dagda's own; accepted by the coordinator). Objects with fewer copies than the copy count go before DATA; those short only of "every node" go after it. Reason: CONTROL names the DATA, so losing it costs more; a joining node's whole CONTROL set does not hold DATA back; and an id in both classes cannot share DATA's queue. In the guide (background-work.md).
- **Repair's second list also reads the declared and register spaces while the inventory is missing or incomplete** (28 December, Dagda's own; accepted by the coordinator). It stays out of the collector's inventory, and `control_missing_basis` still says `incomplete`. Reason: with no inventory a node would otherwise not know what CONTROL it lacks.
- **With no owner registered, repair copies every DATA object held, except what was claimed here and wholly released (Dagda, 28 December 2026; the design accepted 11 December).** The filter is asked at the push, not in the survey, so a survey needs no inventory; lists made in one mode are never read in the other, and a change of mode asks the peers again. Known limits, in the guide: the counts of copies take in what was released and not yet swept; a node whose owner registers late sends what the owner let go until then, and the peers' owners sweep it.
- **Repair drops a surplus local copy only of what an inventory names (Dagda, 28 December 2026).** With no inventory, or for an object the inventory does not name, the push may send copies and never removes the one here. Reason: with the filter gone from the survey, objects nothing names reach `finish_push`, and the design says that with no inventory nothing is removed. Cost: a surplus copy of an unnamed object stays, as it does today.
- **Repair's second list reads register and declared spaces too while the inventory is missing or incomplete** (28 December, Dagda's own; the coordinator told, 15:18Z). Chosen over having the inventory name a tree in part: it asks no peer, leaves the collector's inventory as it is, and costs nothing when the inventory is whole.

- **A fetched CONTROL copy takes its sender's claims from the reply that carries it** (the coordinator, 28 December). `control_object_reply`
  carries them and they are recorded before the bytes, so there is no moment with a copy and no claim. The cost, one state write on a read
  that fetches, is accepted. A reply in the old form is refused by name. A copy with no standing claim is left to the rule for stranded objects.
- **Repair keeps a second list, from the usable heads of undeclared spaces** (the coordinator, 28 December, 13:09Z). It stays out of the collector's inventory, so the collector frees nothing by it; it counts in `control_missing` with the basis `incomplete`. The limit (an object a value names that its codec does not report) is written where `values_say_references` is declared, so a caller knows that declaring is what makes repair complete.
- **The start-up memory status is `dagda.store.memory_never_fits`** (the coordinator, 28 December); empty when no class is short.
- **The status names `control_missing` and `head_offers_deferred` are agreed**, with the status saying beside the count whether the inventory
  is complete (`control_missing_basis`) (the coordinator, 28 December).
- **GitHub's two merged pull request refs stay as they are** (the maintainer, through the coordinator, 28 December).
- **How the refill paces itself** (28 December, Dagda's own). It lists again only when the inventory or what CONTROL holds has
  changed, and spends at most a tenth of the time listing, so a store that gains constantly is not listed constantly. A step asks for
  16 objects at most and ends once it has taken 10 s, because a silent peer costs every object its part of the bound even when a
  later peer sends the copy. What nobody sends is asked for again after 1 s, doubling to five minutes, and at once when a member
  joins or leaves. It pays for the bytes that came and may go into debt. The count carries what it rests on
  (none, incomplete, complete), so a 0 from an unread head is never taken for nothing missing.
- **The CONTROL refill asks peers in turn under one deadline and pays by the bytes that came** (28 December, Dagda's own). Asking all at once sends the same object from every peer; charging an extent for each would hold small objects to two a second at the starting rate. The missing count is made outside repair's gates, so a cut-off or busy node still shows it.
### One CONTROL object goes out from the holder whose id is nearest its own by exclusive or (Dagda, 2026-12-28)
Not by `data_order`, as first planned: that weighs by DATA capacity, and a member that hosts no DATA has none though it holds CONTROL.
Every holder works out the same sender from the diffs alone, and no node is special.

### A CONTROL copy brings its claims in the same reply (2026-12-28, Dagda's; told to the coordinator)

- `control_object_reply` carries the sender's claims, recorded before the bytes are stored. It replaces the plan to ask
  `object_claims` with a class after the copy was stored. Reason: a second question leaves a copy with no claim, for ever, when the
  node stops or the peer goes between the two, and costs a round trip the reply already in hand makes needless.

### Late and reordered messages, and unclaimed puts (agreed with the coordinator, 2026-12-28)

- **A call's end travels as time left.** The receiver counts it from when its reader takes the frame off the socket and refuses the
  work once it has run out. Time in the kernel or in the sender's queue cannot be measured, so a sender treats a call that timed out as
  maybe done, never as not done, until its deadline plus the bound of its own send queue. Red test first, mended in 0.9.0. Reason: today
  the receiver waits by its own bound, up to 120 s, whatever the caller's deadline was.
  **No safety rests on this end; the check at the write gives it.** Reason (28 December): the waits before the handler reads the
  request have no bound, so a message of any age can still arrive. The end only makes late work rarer. Three red tests deliver a
  message after every bound: a claim after the free, a delete after a claimed put, a repeat after the record's end.
- **One round, "does anyone still need this", asked twice with watches,** for ending a delete's record and for freeing what was never
  claimed. Reason: a claim can pass from a member not yet asked to one that has already answered; both questions have that hole.
- **A put answered "stored" for a space carries its claim,** in place of a clock on each copy. Reason: no delete's clock ends a put's
  claim, so a late or reordered delete cannot take the copy; the end time alone does not close the reordered case. A put with no claim is
  not protected until a commit names the object, and the API says so where that put is declared. Red tests: late and reordered, each on a
  claimed and an unclaimed put.
- **Who puts without a claim today (read 28 December): everyone,** as the claimed form exists only from 0.9.0 (contract 10). None ends its
  own promise at "stored": each commits a record naming the object before it answers its own caller, or falls back.
  - *Moves to a claimed put, its owner waiting on 0.9.0:* Tir ML's checkpoints (tirml/trainer/dagda_checkpoints.cpp:155). The only
    caller that also deletes by itself (:224), so a chunk that goes and comes back in a later checkpoint is the race itself. Told; it is in their plan as a wait.
  - *Nearest to taking "stored" as durable:* Macha's torrent extents (src/torrent/torrent_manager.cpp:1296) are journalled as published
    long before the ingest names them. Safe by its fallback: a refused commit copies from staging (src/acquisition/ingest.cpp:2203-2229).
    A hold does not outlive a restart and the journal does, so a claimed put would not cover it.
    It stays as it is, on the coordinator's condition, met by reading: staging is kept until the commit stands. A job is completed only
    with every file committed (ingest.cpp:1426), only a completed, failed or cancelled job's staging is discarded (:1222, :1200, :1556),
    the state is persisted, and a start empties only `.trash`, where nothing but discarded payloads goes (:642).
  - *Stay, documented where the unclaimed put is declared. Put, then commit at once; a lost copy is a refused commit, or one copy short until repair:* Macha's file extents
    (src/filesystem/filesystem.cpp:427), media index and artwork (src/catalogue/catalogue.cpp:1640, :2265, :2279); Ilmarinen's pack and
    LFS pieces (ilmarinen/repo/pack_store.cpp:207); Lir's large retained payloads (lir/broker/retained.cpp:104); Mimir's checkpoints
    (mimir/cluster/dagda_checkpoint_store.cpp:95); Fintan's segments (fintan/store/dagda_store.cpp:81, :96); Epona's objects
    (epona/adapter/stored_objects.cpp:74, its callers not read).
  - *CONTROL, which has no claimed form on a peer:* Ilmarinen's indexes (pack_store.cpp:252), Macha's catalogue and namespace nodes
    (catalogue.cpp:1932, src/metadata/namespace_control_store.cpp:18, :30). A lost one is not refused today: the
    commit-over-a-missing-object fault, mended in 0.9.0.
  - *Dagda's own:* tree nodes are put under the commit's hold (dagda/heads/control_node_store.cpp:28); replayed nodes (:18) are not.
  - *None found:* Lugh, Hearth, Louhi, Manannan.
- **Every path that writes a claim on a member checks at the write,** `claim_placed` and the walk as well as the commit's repeat.

### 0.9.0's gate holds a joint upgrade run with Dannan (the coordinator, 2026-12-28)

**The item:** a cluster on the released lines takes a long mixed workload (puts, removes, a node lost and rejoined); every node
stops; Dannan 0.16.0 and Dagda 0.9.0 start on the old state; one operator founding act runs. Checked by what is read back: every
object equals the one last written, every removed name stays removed. Late: it waits for Dannan's founding over old stores and step 11.
Reason: parts proved one at a time do not prove the move of a real cluster's state.

**Agreed with the coordinator and Dannan (28 December).** Dannan's founding over old stores is unbuilt, so what is said of it is design:

- *Old side:* no released Dagda is built on Dannan 0.15, so two runs: Dagda 0.7.0 and 0.8.6, each as released, with its own Dannan, from
  the released packages. Dannan runs its own smaller one from 0.15.0, registers only.
- *Operator steps, each node stopped:* `dannan-custody ceiling` (exit 3: that node would refuse to stamp), then `dannan-custody upgrade`, once;
  with certificates a new CA, and a new certificate for each node from the public key it prints. Then ONE founding act. No way back
  once upgraded: each run starts from a kept copy of the old state directories. Dannan writes this in its guide; ours points at it.
- *Workload (ours):* a fixed seed; objects small and large, DATA and CONTROL; registers and head spaces; removes, and names written again after a
  remove. A record kept outside the cluster holds each name's last acknowledged write. A write whose answer was lost may read back as
  either value, and is counted apart. Spaces held only in memory are left out: they are exported and restored at the founding.
- *Case A:* the lost node rejoins and catches up before the stop.
- *Case B:* it is still behind at the stop; all nodes named and up. Founding from a current node and from the stale one gives the same data.
- *Case C:* the act run on the stale node with the others named but down does not complete; nothing is decided until they come.
- *Case D (the coordinator, 28 December; a test, by draft 3's "What local state cannot say"):* an object the released line stranded (never claimed on a node that holds it, named by no head) is freed after the upgrade within the grace, and nothing a head names is freed.
- *Case E:* the stale node named alone. As designed it goes through, its values marked "not known to be decided" and `set_reformed` raised; it must
  never look like a clean founding. Whether the act asks harder is Dannan's open question.
- *Case F (the coordinator, 28 December):* a head published over a missing object by the released line (a CONTROL object a value names, and a
  DATA object lost after its commit) is found by the check of draft 3's "Heads that name what nobody holds" and reported with its space, head and
  object, and a read of it fails by name. It is never silently served, and never freed or changed by the check.
- *Check (ours):* from every node, at once and again after collection has run past its grace; held copies against the configured count, not `wanted`; no
  missing CONTROL.
- *Check (Dannan's, a checker it supplies):* the same node id, seal root, settings and register values; from 0.14 a new node key and cluster id; one first
  record at generation 1 on every node, its members exactly those named; counters and stamps never backwards; removed registers stay removed;
  no loss mark in A and B; every old lease void.
- *Where:* real processes on a claimed Pi. Dannan supplies the act as a command. It is Dannan's step 9, after its step 5 and the model; no date.
- *Going back* belongs to the collection rethink's test 1, not to this run.

- **28 December, the coordinator:** repair of what nothing names (with the small-cluster case) and one owed lane for each peer are in 0.9.0. Reason: a write accepted on one node must be certain to be copied later, with no read and no host's help.
- **28 December, the maintainer through the coordinator:** "Finish their releases": 0.9.0 is finished as planned, without the forge's upgrade steps. Reason: the forge is gone; Dagda's other hosted systems still need the release.
- **27 December, the maintainer directly:** no more pushes to the forge, for good; GitHub only. Reason: the live forge is being decommissioned.
- **27 December, the coordinator:** a node whose memory can never hold a class's largest extent opens and serves; it logs an ERROR naming the class, the extent and the room, publishes it to the operator, and refuses that class's reads at once by name. Reason: a node that can serve the rest is not refused its start.

- **The closed puts travel with `accept_commit`, not `put_commit`** (Dagda's own, 2026-12-27; told to the coordinator the same evening). Every path that gives a peer a head ends in `accept_commit`; the replicator, repair and the majority offer push history and never send `put_commit`. It is still a commit's own message, as agreed: a history reply carries none. The receiver takes them only once it has accepted the head.
**The closed puts on the wire (the coordinator, 27 December, about 22:20Z): agreed.** Only a commit's own message carries the numbers beside its entry; history replies carry none, for their receiver asks the author. The authors' answer also carries what the member knows of other authors, or a new member could never learn what an author that has left had closed. Condition: that path has its own red test, the author gone and one member left that knows.

### A node with a missing DATA folder runs and says so (the coordinator, 2026-12-27, about 22:15Z; inside 0.9.0)

It runs and never creates the folder; it shows the operator an error with since-when; it refuses each durable put by name, as for
a disk that left; and it takes the folder up without a restart when it appears. Reason: a missing folder may be an unmounted disk,
so making it would write to the wrong device, and a node that refused to start would lose its other disks and its CONTROL store.

**How it is built (Dagda's own, `99967a9e`; the names are with the coordinator for a yes):** since-when is the time this process first
saw the disk in its state; a new reason does not move it, for the operator asks how long the disk has been away. It is not kept over a
restart. Any offline disk is an ERROR in the log, not only a missing folder. A put is `503 storage_unavailable` only with no disk online;
with one offline and the others full it stays `507 storage_full`. Disks are numbered by their place in the configuration.

### Copies are counted at the move, and the facts-file design stands (the maintainer and LDC, 2026-12-27, about 21:50Z)

The count of copies happens at the 0.9.0 move, before anything changes (the maintainer): the logs show no loss, and are no
count. LDC accepted the facts file's design, a peer's word on closed puts being taken only for a head already held; the 14
red cases; and the peer-order check. Reason for the rule on a peer's word: outside the head's hash, nothing proves it.

### Draft 3 of the collection rule agreed in direction (the coordinator, 2026-12-27 evening)

The note is `TODO/2026-12-27-collection-rethink.md`. Agreed: every claim that names its space has a shadow, one
ordinary claim in the ledger every release reads, under an origin no head's clock lists; release per space;
removal by claims alone. Reason: it answers the cause (a claim kept only in a second place) and an older build
then sees every claim and keeps more than needed, with no marker, refusal or tool. Rejected with reasons in the
note: marker plus a converting `--reverse` (safety by procedure); one ledger only (one sequence per origin, a
16 KiB record). Red tests first; the coordinator's five conditions (end of the note) before any product code.
Decided by the coordinator within the maintainer's words: the way back after a found-over is offered, as
preserved metadata that holds its own claims and ends by itself after the grace, a revert refused by name
after; scratch bytes under an older build go by that build's grace. The 0.9.0 number still needs the
maintainer's yes when the code is ready.

### The collection rule is reopened; what the new design must meet (the maintainer, 2026-12-27)

Rejected by the maintainer: holding all removal after a found-over until the operator says the cluster is not going back, and any way back whose safety rests on the operator's timing. Their word, relayed: "Old data needs to work and be safe. New data needs to be safe." Their own answer here on the width: "The whole collection rule".
The coordinator's four conditions, which stand on whatever replaces the design:
1. Old data: everything written before 0.9.0 opens and is served by 0.9.0 unchanged, and nothing in it can be freed while a head names it.
2. New data: no build, older or newer, can ever free an object a claim holds. An older build that opens a 0.9.0 state either refuses by name before it does anything, or sees every claim that holds an object; it never reads a named claim as no claim.
3. The store shrinks in ordinary running after the move. No hold that waits on an operator's word.
4. Going back, if offered at all, is safe by construction (for example `dagda-migrate --reverse` turning named claims into claims the old layout keeps), never by the operator's timing.
Directions the coordinator named to weigh: each named claim also written in a form older releases already honour (an older build then keeps more than needed, never less); or the marker moving at first open with a `--reverse` that converts.
Why: the earlier decision ("The state's marker", `TODO/2026-12-27-collection-rule.md`) made new data safe from an older build only by refusal, and made going back safe only by an operator's promise. That entry and "holding removal after a found-over" in step 11 are superseded; the text stays until the note replaces it.

### What an instant delete says of a claim that names its space (Dagda, 2026-12-27)

The delete's evidence goes on listing plain claims only, so `kept_by_claim` with none listed means a claim that names its space keeps it, and remove.h says so. Reason: a put's number given as a plain dot would be read by a caller as a sequence for its clock, which releases nothing. The wire is unchanged (its decoder takes `kept_by_claim` with no claims).

- **An owed copy keeps its put's claim, one debt for each claim** (27 December). Why: a member brought the bytes alone would hold an object that nothing there keeps, while the put is still open. The form, and what ends such a debt when
  its number is closed, are in the collection-rule file. Not merged into the newest number for an object: an older put can still be open when a newer one is given up.
- **A claimed probe or question checks the asker's scope** (27 December), as a put does, since it writes a claim. A put this node aims at itself with a claim through `put_on` answers false; it does not store without the claim. The probe's
  claim waits for no delete under way: an id closed or being deleted is answered as not held, and the writer puts it again.
- **A CONTROL object's put claim travels with the question, not with the bytes** (27 December). An offer asks each peer what it lacks (`have_control_objects`) and sends only that, so a claim in the put message would leave every copy already there unclaimed. The question carries the put's claim; the peer claims every id asked about, held or not, a batch under
  one sync, and then answers what it lacks (once the claim stands no delete can begin, so the answer holds). One round trip, as today. A closed number is refused by name for the whole question. The node's own copies are claimed first in the offer, and only then looked for: one a delete took between its store and the offer is "not held here", and is put again.
  Under a claim, a peer that did not answer the question is sent nothing and is not counted: bytes there would stand unclaimed. A peer with a delete under way on one of the ids answers busy at once, as `retain_objects` does (it holds a CONTROL slot), and is named given up and owed; the node's own claim waits to the caller's deadline. The debt of such an offer must carry the claim: with the owed copies' slice.
- **A deferred put's claim is synced by the barrier's two callers, before they wait for the bytes** (2026-12-27, 18:20Z; replaces the same evening's first answer, a sync inside `DurabilityDomain`'s round, and the earlier "by the pool"). `StorageServer`'s barrier handler and the writer's own barrier in
  `DistributedStore` call `ClaimStore::sync_claims()`, then `StoragePool::durability_barrier`. A put is evidence only once its barrier answered, and its claim was appended before its put was answered, so the sync covers it, whichever generation the ticket names. `durability_covered` is read in one place, the hint in
  the put's reply that saves the writer its barrier: under a claim the hint is given only when no claim is unsynced (`claims_synced()`), else the writer sends its barrier.
  Why not in the round: `StoragePool` takes a disk offline on anything a put or a barrier throws, and the round serves every waiter, so one fault of the state disk would fail puts that have no unsynced claim and drop the DATA disks one after another. Outside the pool it fails that barrier alone, by name. Why it is
  enough: a loose object put again hands out the generation of its first write, or 0 (`put_impl`, `renew_locked`), which a sync tied to generations would have missed. The renewed time of a loose object still has no barrier; the claim is what keeps the object, as stage 1's condition says.
  The ledger's half: `retain_named` told to leave its frames unsynced; `sync_claims()` does nothing when none are. `SealedJournal` drops every frame since its last good sync when any append or sync fails, while the tries in memory still hold the claims: it must say that it did (only it knows), and the store then owes a
  checkpoint, which `sync_claims()` tries to save, throwing until one is. A good synced append by anything else covers the earlier frames (one file). Only a deferred put leaves its claim unsynced.
  As it is to be written (18:15Z): `SealedJournal::losses()` counts the times accepted frames were dropped (in `give_up_unsynced`, only when the file held more than the last good sync covered). `RetentionStore` notes that count when it first leaves a claim unsynced (a second unsynced claim must not note it afresh); `sync_claims()`: no claim unsynced,
  nothing; count unchanged, `_journal.sync()`; count moved, `checkpoint_locked()`. The note is cleared by either, and in `checkpoint_locked()` once the four tries are saved. **A `retain_named` that syncs must settle earlier unsynced claims first, even when it writes no frame of its own**: else an immediate put of a claim held only in
  memory finds it held, writes nothing and is counted as durable (its own red test). `RetentionStore` takes a trailing `JournalSync` as it takes `JournalRead`, for the tests. Interface: `retain_named_deferred(class, claims)` beside `retain_named`, as the pool has `put_deferred`; `sync_claims()`; `claims_synced() const`; `claim_put` takes `deferred`.
  The writer's own barrier (`DistributedStore`, the loop over the places on `_self`) syncs the claims in a step of its own BEFORE its `try`: that `catch` re-derives the copy from the disk and acknowledges it, which would call a claim that is not durable good. A failed claims sync leaves the copy pending ("awaiting barrier"), as a peer's 500 does.
  Red tree: the interface with the fault in it (left unsynced, nothing settles it), so each test fails on the hole it names.
  The claims' journal sync is a port of the node (`NodeOptions::claims_sync`, fsync by default, beside `file_identity`), so a case can fail it on one node and see the barrier fail by name with no DATA disk taken offline; `claim_put`'s `deferred` is its last parameter, false unless said. `ClaimStore` has one
  implementation, and its tests' cluster builds it through node.cpp:488, so the failing sync is tested on the ledger and, in the store tests, only the order (synced once the barrier answered, no covered hint before) unless the cluster fixture is given a way to hand the sync in.
- **A put's claim is first made durable by its own sync, then by the barrier's** (27 December). The holder's claim lands first with `retain_named`, durable before the bytes, for a deferred put too: right from the start, at a state-device sync a put. The slice after it moves the deferred put's sync to the barrier's callers (see the decision below)
  (one a flush), red tests first. Both are in 0.9.0; the first is not released without the second.
- **A holder writes a put's claim before the put's bytes (2026-12-27, Dagda's; built, not run; where the claims are synced is replaced by the decision above on the barrier's two callers).** Claim first: once it stands no delete can pass its check, where bytes first would leave
  a gap. The claims guard is never held across the DATA device; a put that meets a delete in progress waits for its mark to go, within the call's own end. A deferred put's claim is appended unsynced and synced before any DATA generation
  is made durable, not in the barrier's handler: another caller's flush can cover the generation first. Reason for not syncing each: one state-device sync an extent.

- **2026-12-27: 0.9.0 is only the plan's name for the release that carries the collection rule's stages 1 and 2 (the coordinator).**
  The version number itself (CMake, tags) is not changed until the release is ready to stage and the maintainer's yes has
  come through the coordinator. Reason: versions wait for a fresh yes.

- **A commit is told what it closes by its caller, not by the owner's mutation (27 December):** the hold is the caller's, and an owner's mutation knows nothing of it. A hold is the commit's alone when the commit's own share is the only one left.
  A merge never raises its own author's closed puts: two nodes merging the same heads must make the same commit.

- **`--reverse` is refused too for put numbers and closed puts (2026-12-27, Dagda's; code `cb7c394d`, not run; accepted by the coordinator).** Macha's reader refuses an author file that goes on past what it knows, and would call a record whose hash covers closed puts
  damaged. Found in the author file, the checkpoint, the history, the journal and the cache seed while the run is planned, so before any write. The upgrade guide says such a state goes back only as the copy made before it moved forward.

- **Put numbers (27 December, stage 2):** a put number is unique by the author's file alone, so giving one does not ask whether the standing head lacks an accepted mutation (the next mutation still does, and leaves the author): a hold opened beside a
  commit would else leave its author for nothing. It does ask for the broken-chain mark, for a restore shown by a head, and for an author a head shows left for ever. This narrows point 4 of the design. Numbers are reserved 1,024 at a time. The author's
  file gains its tail only once a number was given.

- **`--reverse` is refused where a named claim stands or is remembered (2026-12-27, Dagda's; code `d88a2680`, not run).** Layout v18 and Macha's binary have no place for a claim naming its space: taken back, those claims would be hidden or lost and
  their objects collected. The refusal comes before the first write and says so by name; a store with no named trie goes back as today. A manifest's named claims are a section kind of their own, so a manifest already written stays readable
  and an older reader refuses the new kind instead of passing it over.
- **`--reverse` is refused too where an object's put-again time is on record (2026-12-27, Dagda's; code `d88a2680`, not run).** The store as extracted from Macha reads a claims record to its end and throws on the trailing time, and
  throws on journal operation 4, so it would not open the ledger. This fault was there before the named claims. Refused by name before the first write, as for a named claim, not dropped: a state that has run contract 10 has named
  claims in any case, so dropping the time would let nothing more go back. Shown from the extracted code, not from a run of Macha's binary.
- **Going back leaves the marker `retention/ledger` as it is (2026-12-27).** The extracted reader asks only whether the file exists, never what it says, and a rewrite to "1" would read as a difference in the comparison there and back.
- **The named claims in the ledger, as coded (2026-12-27).** The key is 16 bytes of the object's id, 8 of the space's hash and 8 of the kind and author's; claims whose keys agree share a list of at most 202, refused before it is
  journalled. A release remembers only the authors whose claim it took, because the mark names every author of the space and a memory of them all would grow for nothing; it journals only the part of the mark it used. A prune works on
  each claim, and an object counts as unclaimed only when neither trie claims it. Replay depends on each trie alone, so a stop between their saves loses nothing. The marker says "2", written last; an older ledger is upgraded at its first
  open, and a missing trie is refused, never read as empty. `release_unreferenced` reads the plain claims only until stage 3.
- **When a deferred claim counts as durable, as coded (2026-12-27).** The ledger notes the journal's count of given-up frames when the first deferred claim is made. A sync of the log settles the claims only while that count has not moved; if it has, the four tries are saved instead,
  because the claim is then in memory alone and no sync brings it back. A failure leaves them owed, so the next barrier tries again. A put at once settles them too, since a claim it finds already held may be one of them. The count can move for a frame no claim needed: that costs one
  checkpoint, never a claim.
- **A disk's place in the online count moves with the disk, under its lock (2026-12-27).** A stored count lagged a failure, so a write could count a disk that had gone.

- **A claim that names its space is a record of its own (2026-12-27).** One record per (object, space, kind, author), in a trie beside today's. A list inside the object's record would meet the trie's 16 KiB
  bound at about 200 spaces and fail the next space's commit, a limit from our internals. Today's tries are kept for claims with no space, so an older ledger is read as it is.

- **A delta's closed puts, where they cannot be told (2026-12-27).** An entry whose primary parent is not here, or whose change names more than 65,536 authors, goes as a whole body rather than failing the
  commit: a whole body always stands alone. A record's closed puts of 0 make it invalid, not only its encoding.

- **The put numbers an author has closed are a field of Dagda's own record, `closed_puts` (2026-12-27; the coordinator refused a second clock entry).** One number for each hold. Reason: the clock keeps one meaning and all its 65,536
  writers, and Dagda writes and joins the field itself, so no host's codec or `advance_clock` changes. Beside a delta it holds only what differs from the parent's, an author at 0 being one that was dropped: "only what was raised" could not say that R17
  dropped one, and the hash would then not hold. The replica's old journal frames, which nothing writes any more, do not carry it.
- **A put names its space by the hold (2026-12-27, Dagda's, under LDC's ruling that a put naming no space is refused).** `heads::OperationHold` is already one space's,
  is taken before the put and goes to the commit, so a second handle for each object, and a space id that could disagree with the hold, are not needed. One hold serves every put of a commit.

- **The collection rule is draft 2 (the maintainer through LDC, 2026-12-27): "Use the new design"; it replaces "Two lists agree".** And "Accept, shown to operator", of its three costs: an
  absent member holds back the sooner way; the put claims of a writer that does not return stay until the rest have answered or it is retired; an unreadable space holds back only what was
  used since its T. **Each is shown to the operator with since when and how many bytes.** The coordinator's conditions, accepted by both: a put naming no space is refused, scratch bytes by the named field `grace_only`; a space founded
  here does not hold the node (one founded over an existing store does, until its first complete list); the renewals' cost is
  measured; every draft 1 test stays. The conditions in full: the end of `TODO/2026-12-27-collection-rule.md`.

- **Pushed, 2026-12-27, about 02:26Z, by the maintainer's choice in this session ("Hold back the six"):** every branch and tag to git.tomcully.com; every one to GitHub, which is public,
  except feature/register-gc, audit-bugs, caught-up, lease-release, no-advert-loop and no-polls, whose notes hold machine names or a private address. **Those six never go to GitHub as they are**, by a plain push or a wildcard.
  Checked with ls-remote on both: all the same but local `develop`, which is only behind, and first-commit-bound, which went as `feature/first-commit-bound-local-20261226`.

- **Slow peer answers get a counter a host can read (LDC, from Ilmarinen's limit warnings, 2026-12-27):** for each peer, with the bound passed; today they are only logged. It goes with the
  collection rule's operator figures, after the rule itself, its test first.

### The rewritten history went out with one case failing (the maintainer, asked directly in this session, 2026-12-27)
"Push now (Recommended)", told of `StoreRepair.ACopyThatAReadOrTheRestorerBringsKeepsItsClasses`: the original files compile to a byte-identical test binary, so the rewrite did not cause it. The yes was for that one
push to GitHub; it is no standing leave to force, and it does not cover the forge.

### Device admission has one time over the credit and the slot, and it is required (Dagda, 2026-12-26)
Contract 10's `Devices::admit_data` always takes a wait, fixed once at the call: the device slot gets what the credit left of it. `Objects::cache_local` takes a deadline.
Why: "All calls are bounded as per the laws" (the maintainer), and a wait counted twice, or re-armed by any release, is no bound.

### A version kept out of a space is shown beside the key, never among its versions (Dagda, 2026-12-26)
4g 4.10 puts the marks `late` and `clock_out_of_bounds` on each version of a keep-both key at a read. The marked versions are in no head but in this node's batch of
late data, so contract 10 gives them in a list of their own. Why: a host's merge must give the same bytes on every node, and a mark on a version in the head would depend
on what each node had met. A host writes what it wants of them as an ordinary commit.

### An answer to late data names the revision it was given to (Dagda, 2026-12-26)
As Dannan's hand-over does. Why: a second former member may bring a value after the host has read the batch, and answering it unseen would drop that value.

### Only reads and writes can be ended early (Dagda, 2026-12-26; LDC's question)
`WriteOptions::cancelled` and `ReadOptions::cancelled` end one write, read, `hydrate` or `ensure_local`: a running one looks at least every 20 ms, a queued one never begins. The other
calls have only their deadline, and it is enough: their work is bounded, and they hold nothing of the caller's while they wait.

### A founding act asks a voting member to agree the table (Dagda, 2026-12-26)
The act may run on any node, but Dannan takes proposals only from a space's own nodes. So a node that does not serve the space asks the members that vote, one after another, each given
its share of the time left. Refusing the act on such a node was the other way; it would make some nodes special and break the act's own promise ("on any node"). Code `c8c5e9f4e`, not run.

### A blocking call keeps a tenth of its deadline for answering (Dagda, 2026-12-26)
The blocking forms waited 5 s past the caller's figure for the completion. Without the margin alone, each timeout would race its own answer and lose the evidence
(`settled`, `why`). So the operation inside is given the deadline less a tenth, 500 ms at most, as a commit's own work already is (`bounded`), and the call ends at the
caller's figure whatever has arrived. With nothing arrived, evidence that has a `why` says that the deadline passed, unsettled; the few without one throw, as they did.

### A member with no state to ask does not answer for the sooner removal (Dagda, 2026-12-26)
A node with no owner and no space open yet (`InventoryCurrency::by_claims`) may hold on disk a head it has not opened, so its claims alone do not show that nothing there names
the object. It gives no answer, and the object waits the 30 days. It holds back collection only.

### The question before a sooner removal is asked of one peer at a time (Dagda, 2026-12-26)
The first that does not answer ends it, so a silent member costs one deadline and not one for each peer, and the collector's pass is held no longer than that.

### When a CONTROL object was put again is kept as a time, and nothing clears it (Dagda, 2026-12-26)
It lives in the object's claims record, so it goes with it and no list grows. Why a time and not a flag the next claim clears: a late claim
of an unrelated commit would clear the flag while the host is still staging. The cost: content put twice and then replaced waits the whole grace from its
last put. CONTROL only, since only CONTROL goes sooner.

### A commit keeps a share of its caller's hold (Dagda, 2026-12-26)
The hold is an argument of the mutation, kept by the job that runs it, and not left to what the caller's own function captures. Why: a
caller answered at its deadline drops its hold while the commit may still land, and a head must never name an object that is gone.
Only the caller adds to a hold; the commit reads nothing from it.

### A member answers for its own authors only, and is asked while one is unknown (Dagda, 2026-12-26)
A node asked of a space answers with the authors its own record says it made, and the node id one replaced; it does not pass on what it
learnt of others. An id any member calls a node's is never released under, whatever else is said. Why: only the maker's record tells a
random author from a node id, and hearsay would outlive its correction. The cost: garbage of a member gone for good before it was
ever asked stays, to be documented; what was once answered is kept over restarts.

### What a declared head names beside its tree is the owner's to list in full (Dagda, 2026-12-26)

`HeadFields::named_data` and `named_control` are read by the provider and kept; the codec is their only source. Why: the collector
cannot find them in a head it does not understand, and without them declaring a space would free what its heads name (a retirement
batch, for one). Whether the mutation refuses a claim on an object the next head does not list is open (see "Resume here").

### The spaces have a CONTROL epoch of their own, moved by time as well (Dagda, 2026-12-26)
Any open register or declared space gives one, and it moves with the heads' stamp and after each retry window. Why: the sweep needs a
later epoch than the first sighting, so one that moved only with the heads would keep a quiet space's garbage for ever. Register
spaces are included because their replaced tree nodes otherwise grow without removal. With no owner the sweep takes only
CONTROL a claim was released for here, because nothing else says that an object is not a host's own.

### One provider answers for register and declared spaces (Dagda, 2026-12-26)
`RegisterReachability` is widened, in place of a second provider beside it. Why: the stamp, the release head, the lowest clock across
spaces and the kept author proofs are the same for both, and two would each have to withhold what the other lists. A peer's
author in a declared space is proven by that member's own answer, because a value of an owner's own names no writer; until the
answer exists only this node's own claims are released.

### Whether a value says all is read from its record, not asked of the typed value (Dagda, 2026-12-26)
`TreeRecordShape::says_all`, true unless a codec sets it. Why: a space holds only the untyped `TreeShape`, and what matters is what
the stored bytes can say, also for a value an older build wrote. Where each refusal stands is in the reachability design.

### How a hold is made (2026-12-26, mine, from reading `object_lock.h`, `collector.cpp` and `control_node_store.cpp`)
- `Holds` is one per node; `Hold` is an operation's own object, ended by its destructor. An id is added under its claim stripe, the one
  a delete checks and marks under, so a delete sees the hold or the hold sees the delete's mark.
- `Hold::add` gives back the ids a delete had marked already. The caller writes or fetches such an object again and does not ask
  `has`, which can still say yes for a moment: the write renews its age, and the unlink checks the age once more.
- Both sweeps ask it beside the claims, and forget a held object's sighting, so its whole wait starts when the hold ends.
- What the opened head names is not added id by id, which would be a walk of the space at every open: the hold pins that head, and
  the provider's inventory counts a pinned head among the standing ones.

### The administrators' store port: Dagda can keep it (2026-12-26, to Dannan; from reading, nothing written or run)
Dannan's `UserStore` at 672bb599 is accepted. The adapter's space: later write wins, markers kept for good, `tombstone_wins`, a
majority asked of its commits. So it needs step 7 only, not step 6's delete rule.
- Removed keys: the adapter walks the whole map at one head, as `list` gives live keys only.
- `behind` is false only when `caught_up` holds and `CaughtUp::behind` is empty: with a majority asked, `caught_up` alone can hold
  while a member in reach is ahead. It is read from the kept standing; no node is asked.
- `MutationSettled::short_of_majority` is "made, short"; `may_land` is `timed_out`.
All five points below were taken by Dannan (21:41Z, on feature/user-store, not compiled there; it sends the commit once on develop):
`UsersChanged::not_here` names those removes, `max_user_value` is 64 KiB and `max_user_key` 256 bytes, over either is `invalid`, and
the watch must be told when `behind` changes. The store port's three answers are in Dannan's `cluster/store.h` on its develop (d232faf5).
Asked of Dannan: name the removes that found nothing (on a node behind, the entry may still arrive and stand); say what `spread` is
when nothing changed (proposed 0 of 0); accept a majority as the spread sought, so a member down costs no change its whole
deadline; bound a value at 64 KiB (`RegisterMap::value_max_bytes`); say that the watch may be told when `behind` alone changes.

### Where a node stands in a space is told space by space (Dagda, 2026-12-26)
`arrived`, `not_behind`, `holders_reached`, `caught_up` and `may_decide`, as the design's section 5 has them, are the header's `SpaceStanding`. Why: a
member back in reach is not thereby caught up, and a host that finds nothing must tell "ask again" from "not found".
LDC accepted it with two conditions of its own: a test in Dagda, red first, that a read on a space not yet arrived never returns a plain empty that looks like "not found";
and the list of the other read answers that carry the standing goes to LDC before any of it is built.

### The administrators' adapter is in the one release; collection is continuous (through LDC, 2026-12-26)
"Include them" (the maintainer): Dannan's admin kit, page base and `UserStore` are in the one release, so the adapter (entry 135)
is too, after step 7 as before. LDC: collection running "continuously, in bounded pieces" is an explicit tested property of step 7,
because CONTROL is compacted only at the end of a completed round today, and a forge that is never quiet completes few.
Confirmed by LDC the same evening, on the maintainer's ruling: "every member" means every member that answered or was retired;
it holds back collection only, never a write. Test 12's six cases are accepted, the compaction mend inside them.

### One release, and it waits for the shares (the maintainer through LDC, 2026-12-26)
"Keep one release" and "Keep the wait". I had proposed a forge-only release of the merged base plus step 7, without (g5); both
were declined. So the whole line is forge work, in the plan's order.

### Who is asked before a sooner removal (Dagda, 2026-12-26; told to Dannan and LDC)
Everyone in `Nodes::members()` and every active peer. Each answers with the members it counts; one that names a member not asked
stops the removal, as the space founding does. Silence, an error or a build that does not know the question is no answer. Why: each
node keeps its own roster file, and a short one would let an unasked member be taken for retired. So step 7 stands on today's
roster and does not wait for Dannan's served list. Left open, to be documented: a member no answering member knows.

### Replaced before the space was declared: the window, by the landed commit's claim (LDC, 2026-12-26: "accepted (MINE), test it red first")
Reworded the same evening, LDC accepting: "only where every standing head's clock covers the claim, under an author proven to be
that space's own; else 30 days". A claim is written before its commit lands and a clock is one number per author, so it can prove a
commit settled, never landed; a commit that can never land is named by nothing, so freeing its object gives no wrong read. Why: the forge's dead
indexes were all replaced before any declaration.

- **2026-12-26, about 23:35Z (LDC): how contract 10 meets what is older.** A host built against an older contract is refused by name at its start,
  tested red first (`check_version` serves older ones today and context_test.cpp:47-67 expects it: a changed expectation, with the bump). No rolling
  upgrade from the live line (round fourteen; LDC withdrew its condition). The gate has instead: (a) a live-line node meeting a new one is refused at the
  handshake, the reason logged on both sides, never half-joined; (b) found-over on a copy of the live data, every node together. Rolling upgrades
  after 0.9.0 are a later requirement. Also accepted: the founding act asking voting members in turn within one deadline; the stop order's new
  "stop space-founding"; reads and writes alone have a cancel flag.
- **The sweep under constant commits (E (i)), ruled by the maintainer through LDC, 2026-12-26, about 23:47Z: "Two lists agree".** The pass that built an inventory
  may remove an object only if the inventory before it also found it unreferenced, its grace has run, nothing claims it, and no head has moved since the build;
  otherwise as before. Forced races, red first, each keeping the object: a reference to an old object appears between the two inventories; a head moves during the
  pass; a claim arrives after the build. Why: with a commit before every pass, every pass rebuilds, and nothing was ever swept.
- **The queue on the Pis (the maintainer through LDC, 2026-12-26, "Give ForestQuest priority please"):** Forest Quest, Ilmarinen, Dannan, Dagda, then the rest. A claim asked to
  yield to one before it yields at the end of the step in hand.
- **2026-12-26: holders of one object learn each other's classes from the survey's diff, and no node is asked whether it can** (this
  session). Reason: found-over is every node or none, so no cluster holds a node that records no classes. If that ever
  changes, a node that cannot must be left out, or its records would read as "of the stored kind's class".
- **A running reader's or writer's hold counts as a reference in a member's answer (2026-12-26, Dagda's, on Ilmarinen's facts).**
  A clone reads for up to 6 h and cannot retry once bytes went out; a push names its objects up to 1 h after it put them. The
  sooner collection asks each member whether it holds a reference, so the hold is part of that answer; without it the ruling's
  condition would be met while an operation still used the object. In memory, one node's, no round trip.
- **A space's declaration is the head's state; the option is only what the build can do (2026-12-26, Dagda's, on Ilmarinen's question).**
  Otherwise no cluster could be turned on without stopping every node at once.
- **Superseded CONTROL objects go sooner than the grace (the maintainer through LDC, 2026-12-26): "Sooner, as proposed".**
  Both must hold: a commit replaced or removed the value that named the object, and every member has answered that it holds no
  reference or was retired. Then only the collector's retry window. Never named, or any member unheard: the 30-day grace.
  LDC's condition, part of it: a reader holding an older value past the window gets a named "gone, read again" answer and
  retries, never a wrong result. Why: the grace stands in for what is not known, and here both things are known.
- **A copy promoted from the cache is of unknown class once the cache ever took one that said a class (2026-12-26, Dagda's).**
  The cache keeps bytes only. Taking such a copy for one of its stored kind's class would let repair drop copies a
  class asked for; unknown is copied as wanted and never removed. So before the first such copy goes in, the cache makes one file
  durable beside its blocks, `classed`. This replaces the marker of every backend's held ledger, decided earlier the same day:
  a disk replaced has a new ledger with no marker while the cached copies are still there, and the cache's own file lasts exactly
  as long as they do, with no new call through the pool and the local store. A class record for each cached block was not
  chosen: a second record to keep in step, for copies whose classes any holder can say.
- **An object's class is the held ledger's value, not a field of its disk record (2026-12-26, Dagda's, proposed; no code yet).**
  The disk records have no spare field and the move to layout v20 is its own step after the founding. The held ledger has a
  value for each object, is synced with the put and is what repair compares between nodes, so nothing new is synced
  or sent; a journal of marks was considered and dropped for those reasons.
- **A final "not found" takes two rounds and every member's own claims (2026-12-26, Dagda's, from the code).** One round
  of "absent" is fooled by a copy that moves between members during the read, and by an answer older than a reader that
  joined a fetch in flight. "Named" means a claim on any member that was heard, not only this node's, because the header
  says final `none` means no member holds a reference. Only the classed calls pay for the second round, and only when
  nothing is found.
- **Administrators go in a new register space where the old one has other options (2026-12-26, answered to LDC for
  Manannan, for all five takers).** A space's tombstone policy and `tombstone_wins` are fixed at its founding: another
  form is refused at open, empty or not, and the reform moves only the concurrent-write rule. Expiring entries are
  allowed under `TombstonePolicy::never`. An administrator carried over takes an id derived from the old record, put
  expecting the key absent, so two nodes make one and a removal stands.

- **No answer from a member is neither "holds it" nor "lacks it" (2026-12-26).** The owed pass and prompt replication
  send it nothing and ask again; a refusal counts as no answer. A write's own ticket is the exception, by design: it
  brings a member it found dead its copy on return without asking, since the member missed that very write.

- **`CoveringRead::stands_now` (2026-12-26, Aonbharr's ask through LDC).** Whether the entry asked after is the key's
  whole entry now, judged at the same head; false by default. A flag rather than a promise that two versions are
  byte-equal exactly when they name one entry, which would fix the version's form for good.
- **A for-good marker is left by an explicit remove only, never by an expiry, and only in a space that asks for it
  (2026-12-26, answered to LDC for Manannan, by reading `heads/register_map.h`).** The policy is the whole space's: a
  record in it that is removed leaves its marker for good and its key is never written again, whatever the record is.
  Records to be removed or whose keys are reused go in another space.

- **Removing an administrator is FINAL (the maintainer through LDC, 2026-12-26, 18:05Z).** One record per administrator
  under a random id; a removal beats any later edit of that id; adding the person again makes a new id; other edits
  stay later write wins. Dagda's shape for it: `tombstone_wins` with `TombstonePolicy::never`, which exist. Markers are
  kept for good because one dropped at 30 days would let a longer-absent node bring the person back; the growth is one
  small record per administrator removed.
- **The found-over's kept copy: Macha's three conditions accepted (2026-12-26; by reading, nothing run; step 11).**
  (1) While the copy exists a node frees no object its kept ledgers name, by collection, delete or repair's drop,
  from the act on; kept ledgers that cannot be read free nothing; objects written since are collected as usual; status
  shows the bytes held and an operator ends the copy. NOT BUILT, tests first. (2) Room checked first and refused by
  name before anything is written; copied, flushed, read back against the source before the new build opens the store;
  Macha's files in the same copy. (3) No number twice: the revert puts an empty `author-chain-broken` in each
  directory under `heads/` before the old build starts; read at both tags (0.5.0 `heads/replica.cpp:423`, 0.6.1
  `:425`), each takes a new random author from one. The host's own counters are the host's. Object seals draw random
  nonces, so a restored copy repeats none (`store/sealing.h:50`).
- **A brought write below the frontier beside an OLDER held write: "the cluster never saw it" is right in the ordinary
  later-write-wins case, wrong in three (answered to LDC for Lir, 2026-12-26).** (a) the older write was itself put
  back with `below_frontier_too`; (b) the set was re-formed with a loss or restored from an older copy; (c) a keep-both
  space, judged by what the head has incorporated. It rests on every new write being stamped above the dropped
  frontier, a slow clock included: STEP 6 MUST TEST THAT.
- **A removed key and one never held (Ilmarinen, 2026-12-26):** `EntryVersions::read` answers the first with its
  `tombstone` flag and a named version while the marker lives, the second with no value and an unnamed version; after
  the marker's drop they are alike. No change to the header needed.
- **Nothing is built on 4.7 until Dannan writes again (Dannan, 2026-12-26).** *Still so on 29 December:* three more rounds broke the model and its rule on removals is reworded (their `feature/several-keys-model`, `tools/model/README.md`: a removal is counted against the ballot of the teller's own copy, not the one it was first decided at); the sweeps run again and Dannan writes when the whole has passed or breaks. Its model breaks at the accept at the
  ballot floor (mend found) and in three deeper traces being read. Holds step 12 only.

- **An entry's version answers one of three, and the default proves nothing (Dagda, 2026-12-26, entry 115; declared in
  the header's third revision, for the hosts' reading).** `cannot_say` is the zero value; a key with neither value nor
  marker is `cannot_say`; the version is opaque, bounded, and of the key's whole entry. A keep-both space is judged by
  what the head has incorporated, never by which write is later. Reason: a claim freed wrongly gives one name to two
  owners, while a claim kept too long is only an operator's act.
- **A whole brought head is merged only by the space's own merge, and refused below the dropped frontier unless the
  host says so (the same revision).** Reason: a host whose space is not a register map cannot choose key by key, and
  nothing may be merged blind.

- **Removing an administrator or a token also writes an ordinary record that its setting is stopped** (4g's entry 135, 3.8;
  LDC, 2026-12-26), in the same change, keyed by kind and name or hash, with no founding id; a node reads it before its
  own setting grants anything. For Dagda's adapter: one commit carries both keys. It also withdraws the ask for a
  removal marker on a key never written.
- **The administrators' store adapter has five takers** (LDC, 2026-12-26: Lir, Kvasir, Mimir, Ilmarinen, Manannan), so
  it is built after step 6: one record per administrator under a random id, with room for a removal marker.
  Break-glass stays local to each node and outside it.

- **The header's third revision is accepted by LDC, and Lir's administrators live in a merged space, later write
  wins (LDC, 2026-12-26).** Dannan extends `UserStore` in its kit; Dagda's adapter for it comes after step 6, on three
  conditions: the interface is Dannan's, at least two hosts use it, and it holds no policy.

- **A revert is not set-aside by rename alone; the metadata is preserved whole at the act (Dagda's proposal,
  2026-12-26, from reading 0.5.0 and the base; nothing run; for LDC).** Reason: custody is rewritten in a form the old
  build cannot read, and journals, tries and packs are appended in place, so what is newer than a point in them cannot
  be renamed away. Objects are still never copied. Corrects the found-over section of Dagda's half.

- **Dagda's decided spaces do not need the engine to tell "never written" from "removed" (2026-12-26, answered to
  Dannan).** Reason: the register condition `absent()` already answers both alike; the one case that tells them
  apart, `tombstone_wins` with tombstones kept for good, never removes its tombstone, so on Dannan's engine it is a
  value Dagda writes that says "removed", not an engine removal; `at(version)` after a dropped removal is refused
  with nothing found, as after a sweep today. So a decided space uses the engine's removal only where a swept
  tombstone is acceptable, and a kept value everywhere else. Binds step 10.

- **A removal record is offered with who has been seen to hold it; holding and standing past are judged by ballot
  (2026-12-26, from the read of 4g's fourth pass; Dannan's final words decide the draft, its model runs first).**
  Withdrawn, Dagda's own: "a restart only delays the drop" and "where the record is dropped everywhere the offer is
  refused". Reasons: (1) with three members, a holder that restarts after the other two dropped makes the record go
  round for ever, each taker starting with no one seen and each dropped member taking it again; offering the record
  together with the members its holder has seen hold it, the taker counting them, ends it, and is sound because
  holding only moves forward. (2) "Holds" is the record at the decided ballot or above (an offer whole), "stands
  past" is something accepted at a higher ballot; a lower-ballot copy or an offer not yet whole is not counted:
  ballot is what only moves forward at a member, count is not. (3) "Dropped everywhere" needs every member (rule 6);
  a member refuses where none it reaches holds the record and the proposer reads again from the half it reaches.
  NOT settled: whether "nothing held" may be one kind for a member that never held and one that dropped the record;
  left to Dannan's model with that case as a deliberate break. Binds step 10.

- **A removal's record is dropped only when every member of the formation holds the removal or stands past it at
  that key, or at an opening; the floors count for nothing in the drop (2026-12-26; withdraws Dagda's own sentence
  "or stands at both floors covering it", which draft 4g had taken).** Reason: both floors are one for the set, so
  another key's dropped record raises them; a member holding nothing at the key with floors covering it may next
  take the removed value from a member behind (P2 must allow that, a value never removed may lie below a set's
  floors), and once the others have counted it and dropped the record the removed value stands again (schedule in
  `build/scratch/4g-check.md`, entry 35). "Holds" and "stands past" only move forward; "holds nothing" does not. A
  member once seen to hold the removal counts from then on; which members were seen is kept in memory, and a restart
  only delays the drop. So the telling must reach a member that holds nothing: removal records are compared beside
  the summaries by their own digest, not found through a difference of summaries. Sent to Dannan as an objection;
  Dannan's words decide the draft. Binds step 10.

### A brought decided value carries the ballot it is read at (Mimir's ask, 4g entry 134; 2026-12-26)

Two former members may each bring a value of one key at one version, one of them never decided. The hand-over orders
them: later formation first, then higher ballot. The ballot is the one the register is READ at, the opening's mark
applied, not the stored one: a register not written since an opening keeps its old stored ballot, and by that a leftover
one member alone accepted would go before an acknowledged value (Dannan agreed; it is in entry 134. Reasoned by
both, checked by no run: the model covers no hand-over, and an offer over several keys waits for the 4.7 model). So the rebind keeps the old formation's mark with the spaces it sets aside. The first in the order may have
been decided; it is no proof. Dagda's part: the header's fourth revision gives each brought decided value its founding,
formation, version, ballot and whether it is known decided, and says when another node's value stands before it; served
with step 9. The accepted ballot is already on disk for every name (`durable_store.cpp`, `encode`).

### A register space founded by a released Dagda is later-write-wins (answered to LDC for every host, 2026-12-26)

`RegisterForm` at 0.8.2 and 0.8.6 has no concurrent rule, so nothing is recorded, and a head without the rule is read as
`later_write_wins`; keep-both first ships in 0.9.0. A host declares `later_write_wins` by name on such a space, the rest
of the form as it was: 0.9.0's defaults serve the old space the same way but FOUND a new one keep-both, so without the
name an upgraded cluster and a new one differ. A space founded on defaults by an unreleased build of the 0.9.0 line is
keep-both, is refused as `later_write_wins`, and must be founded again. From reading; the old-head cases were not run for it.

### The 4f line is 0.9.0, the one release (the maintainer through LDC, 2026-12-26)

"4f line replaces them": there is no separate Dagda 0.9.0 or Dannan 0.16.0 before the cluster design; hosts ship
once on contract 2. Dagda's release of the design is 0.9.0, contract version 10 (LDC's reading, confirmed by
Dagda): what develop and the stack branch hold, build order steps 1 to 12, layout v20 (step 6's own act) and P0
stages 2 to 4 (step 7). The base (`feature/cluster-base`) is only the base. The tag waits for fresh yeses.

### The found-over revert (the maintainer through LDC, 2026-12-26)

"Acceptable, keep newer aside": the revert sets aside by rename what was written since the act and is possible
until the separate layout v20 move. Proof on a copy first; the maintainer's yes before each live act; every
node reverts or none.

### A fixed domain declared while cut off is refused by name (the maintainer through LDC, 2026-12-26; P8)

Until the decided identity of a fixed domain reaches a node, the node takes no write in it and refuses by name.
Reason: two cut-off members must never make one fixed domain as two. Dagda proposes `no_entry`, naming the
domain; the sentence is Dannan's.

### A merged removal's marker goes when every member holds it, or at the window, whichever is first (Dagda, 2026-12-26)

Dagda's half had it dropped by age alone (cell B3). Mimir's rate limiter (keys that end a minute after they are
made, 1,000 a second) would keep about 2.6 billion markers on a healthy cluster: growth at the write rate times
the window with nothing wrong, a fault of Dagda's own design. The rule: the marker goes at the earlier of (a)
every member of the set has merged past it or been retired, the shape of R16 and R17 and what the released code
does for keep-both spaces (register_map.cpp:1581), and (b) the space's window, which keeps one absent member from
holding markers for ever (rule 6). The dropped frontier moves at either drop, merges as the greater, and is the
one position a host reads to learn a removal can no longer be lost. Built in step 6.

### A write's spread is bounded by the members that may hold its class (Dagda, 2026-12-26; rule 1)

`spread_sought` is the lesser of the count asked (the class's spread, or the write's own) and the members of the
agreed list that may hold the class, in reach or not; that member count is reported beside it. Reason: a cluster
of one member with spread 2 would report every write short for ever, a shortfall repair can never pay (Ilmarinen
would never repack); three members with two down are short, truly. Repair's wanted copies are bounded the same.

- **The state's marker goes to v20 at the first open of 0.9.0, and removal is held after a found-over until the operator says it is not going back (Dagda, 2026-12-27; the coordinator told).** Reason: a released Dagda reads a checkpointed
  named claim as no claim and could free live objects; only the state's marker makes it refuse. The revert puts back metadata preserved at the act, so only a removal ends it. Replaces the entry below on when the marker moves.
- **The move to layout v20 is its own step after the founding (Dagda, 2026-12-26; LDC told).** Reason: Dagda 0.5.0
  (Macha's pin) refuses a state whose `storage-layout` is not exactly v19, and never lists unknown names at the top
  of the state directory or of a marked storage directory (read at the tag, not run). So the founding writes only
  its binding and each store's mark, at those two top levels, in names holding no `.tmp`, and rewrites no layout
  mark, backend marker, trie root or journal. Before the layout moves a revert sets aside by rename what was
  written since the founding and removes binding and mark; after it a revert is a migration back, not designed and
  not offered. Every node reverts or none. Written out in `TODO/2026-12-26-cluster-design-dagda-half.md`.
- **The write's spread is a count sought in the store, not the majority level (Dagda, 2026-12-26).** Reason: design
  4f 3.4 gives each class a `spread`; the store's `replicated` seeks a majority of the copies whatever the count.
  `one_node` is `persisted` as it stands. Step 3 adds the count; nothing written yet.
- **A missing return is an error in every build of Dagda** (LDC, 2026-12-25): `-Werror=return-type` for all targets and build types, tests included (0cc591d2a, on the repin branch). g++ only warns, and the program then crashes: the repin's test fixture did. Warnings as errors would have caught it, but is off by default and in the sanitizer builds.
- **The founding compares rosters (Dagda, 2026-12-25; LDC to be told with the counts).** Each member answers with the roster it keeps. A member it counts that the asking node does not holds the act, by name; so does a roster with no majority of the space's first nodes. Reason: a node keeps its own roster file, and one that lost it seeds it from the nodes it knows, so it would take the members it misses for retired and open stores that a missed member could contradict. Also: an automatic look comes first `look_every` after `serve()`, not at once; an act stopped with its object is told `held`.
- **How the shares are kept (Dagda, 2026-12-25).** Garbage counts as a flag, not bytes: the collector has a sweep not yet round. Only its being non-zero was ever used, and nothing measures the bytes; what a grace put off does not count, since no time given to the collector frees it sooner. The loop's own inventory step is not charged to the budget: repair needs it and it runs whatever the budget says, so charging it could starve the others. Head repair and the verify are never held and are charged what they used. In the DATA credit a class that waits earns its share of every byte admitted and goes next once that covers its first waiter; it banks nothing while it asks for nothing, so an idle spell buys no burst. The foreground reserve, the ceiling on lower work and the pressure gate are hard limits and hold whatever is owed.
- **A copy placed on a peer, and one pulled (Dagda, 2026-12-25; LDC to be told).** Any reply but `ok` is a copy not taken. The owed thread reads the ledger, not the completion, since a
  read may wait on the device. A landing brings no pass forward, or a long repair would write and clear a mark for each copy. A pulled copy takes the claims of the node that
  served it before it is stored; bytes from the cache take those of every member present that answers. Repair promotes a cached copy in a store job, not in its step, which a silent member would hold. The claims of one answer go to the ledger under one sync (`ClaimStore::retain_dots`, the journal's format unchanged), since a fetch of small objects may bring a different dot for each. Reds dcc61859d, mend 1027b0b35, neither run yet. Reason: a copy stored first and claimed after could be left unclaimed by a crash.
- **2026-12-25, item 9: a peer is marked before a copy is pushed to it only when this node has a claim on the object then.** Marking before every push would put a
  sync of the state device on the write path. What it leaves open is one crash window, a claim missing on one copy, garbage kept (design file). LDC is to be told.
- **2026-12-25, item 9: a member that runs no store keeps its mark and holds nothing back; the by-object claims go once every marked member has them.** Reasons and what was rejected: `2026-12-25-claims-owed-journal.md`. A marked member not in the roster and not seen since the start (a join, or a retirement, that a crash lost) holds none back either: otherwise one crash could fill the record for good. The cost is claims missing on objects not held here, so garbage kept, never data lost. This replaces the retired check at a clean stop. LDC is to be told.

- **A merge walked past its bound proves nothing** (LDC, 2026-12-25): past 32 commits through a merge's parents the copy stays, and the status names the space. The bound is never taken as proof, since a proof lets a claim be released. Forced at 33.
- **LDC's placements, 2026-12-25 (LDC's own call, it tells the maintainer):** L2, the lease records' removal and the own-commits read are in 0.10.0, the next open minor; L2's design comes first and goes to LDC. DurableStore on 0.16.0's AcceptorStore stays in 0.10.0. Dannan is asked to keep `derive_local_v1`, `kdf_v1` and `cluster_key_v1` through 0.16.x until the v20 re-seal, since 0.9.0 opens its ledgers through them.
- **A store first opened on 0.9.0 with claims and no record of debts marks every agreed member behind, once** (LDC, 2026-12-25), so the walk makes the claims 0.8.6 lost. Forced: a real 0.8.6 directory is marked and the claims are made; a second open marks nothing; a crash in the walk resumes. A copy whose claims were all let go before the walk stays until 0.10.0's rule for orphans: nothing is deleted, and the upgrade guide says so.
- **CaughtUpTracker takes its hold before a gate, never inside one** (LDC, 2026-12-25), on develop before the 0.9.0 tag; watch_gate.h's contract line changes with it. The space watch's notice posts its local move; the withdrawal is not moved to after `through()`, because `stop()` could return between and the space be gone.
- **A space is named in `dagda.gc.merges_past_bound` only while an author its heads list is still not known** (2026-12-25, mine, under LDC's condition on mend B): a merge past 32 commits whose authors are all known holds nothing back, and naming it would be a false alarm.

- **A commit's claims on its peers are journalled as debts before it is acknowledged, and paid until enough nodes hold them (LDC, 2026-12-25; 0.9.0, item 9).** Not strict claims before the acknowledgement: every commit would then wait on, or be refused for, a holder that is away. What the journal leaves is a writer lost for good before it pays. There a majority space's head is held by other members, so the peer still hears it; where only the writer held the head, the head is lost whatever the claims did.
- **An unfounded space is named in `dagda.heads.unfounded` with its reason, `<space>:waiting` or `<space>:refused` (LDC, 2026-12-25; 0.9.0).** Why: a space set aside must never be hidden, and a host can alarm on refused at once and on waiting only past a bound; one list stays the single place to look. Dagda's own choice: a refusal stands through a later wait, so it cannot flicker to waiting while the peers settle.
- **No view comes of the genesis record in a space with an exchange's founding still to do (Dagda, 2026-12-25; 0.9.0, item 8).** `follow()` does nothing at generation 1 or below. It cannot stand alone: an inventory calls a space with no view incomplete, so one unfounded space would hold the collector for good. So the inventory counts a space whose only head is genesis as naming nothing and stays complete, unless the replica lost its heads and has not recovered them (what it held is unknown). It does not first ask every member, because one member away would then hold the collector for one unfounded space: a founding heard of shuts the gate, and one not heard of is covered by the claim on each object its head names, and `registers_behind()` counts no view as generation 1, which is what the exchange answers for an unfounded space. A read at `current` of an unfounded space then always answers no view, where it sometimes gave a genesis one. The inventory does not ask every agreed member first (LDC, 2026-12-25): one member away would hold the collector, and it would not close the gap that remains (a copy a peer's unheard head names, with no claim here, past the grace).
- **Both sides of the upgrade journey are built from their README's root, not the test fixture (Dagda, 2026-12-25; 0.9.0).** It is what an operator runs. The fixtures of both versions seal under a fixed key and never derive one from a cluster key file, which is the step the journey has to prove; and the new one's ES256 identities cannot open a node after `dannan-custody upgrade`.
- **A converged read keeps whom it heard, and `unheard` is told from that at each answer (Dagda, 2026-12-25; 0.9.0, item 6).** A kept list of the unheard goes wrong when the roster moves: it would name a retired member and miss a joiner. Members in `unheard` are only named; those in `short_why` stop work as before.
- **A short commit names its members in two lists, and the offer answers one value (Dagda, 2026-12-25; 0.9.0, item 7).** `heads::MajorityOffer` replaces a pair of counts between the exchange, the space and `CommitNotReplicated`, so the counts and the names come from the same offer and always add up to `members`.
- **Caught-up counts what the write counts (LDC, 2026-12-25, on Louhi's finding; 0.9.0).**
  - Majority spaces: this node and the members it covers are more than half of `Nodes::members()`, the set `confirm()` counts. The departed are counted and named in `unheard`; an active peer outside the agreed roster counts for nothing; a member answering "space not open" stays in the count, not covered. Reason: the two majorities must meet, or a node alone after two clean stops calls itself whole without an acknowledged write. LDC and Louhi quote the maintainer (2026-12-23): "a node whose agreed peer is down is not whole until a majority is back" (their record, not found in ours).
  - Docs and NOTICE say: with two members, a clean stop of one leaves the other neither caught up nor able to finish writes until it returns or is retired.
  - Spaces without a majority keep their decision, so a planned stop holds nothing back, and name the departed in `unheard`, so "unheard is empty" means what context.h says. A host that checks it now waits through a planned stop. NOTICE names it.
  - Retiring shrinks both counts at once. One change at a time, each followed by catch-up, is safe; two before a write has spread can lose it. Dagda adds no guard in 0.9.0: LDC puts one on Dannan's 0.17.0 list (a retire or join refused while an earlier change is unsettled). The docs point to it as not there yet.
- **2026-12-24, about 23:00Z (LDC's notice, for the Dannan 0.16.0 repin in 0.10.0; nothing in 0.9.0): `NodeConfig::schedule` changes shape.** It becomes `contract::Schedule`, which returns a `contract::Cancel` (`std::function<void()>`); `Agreement::Schedule` and `WorkerPoolConfig::schedule` become the same type and `dannan::Time::after`, the hosted clock port, returns the cancel (LDC, 2026-12-25, correcting its own "Context::after"; any override or fake of `Time` must return one too, and a search of Dagda finds none: it only calls the port; a caller that discards it still compiles). What it returns cancels the task: safe from any thread, after the task ran, or twice; once cancelled the task never runs and what it holds is dropped. An empty return is not allowed. Dagda has one provider, `SimStore`'s `bind_to_world` (`dagda/test/fixtures/sim_nodes.h:407-415`; :429 on `feature/dannan-0160`), and it must return one. From another thread it posts to the world's thread and books there, so its cancel must also hold before the booking is made: state shared by the cancel and the posted task, under a lock, that drops the task or passes the cancel on to the inner one. Why: it fixes a use-after-free at teardown in agreement waits, and finished runs no longer keep bookkeeping until their deadline.

- **2026-12-24, about 22:45Z (LDC): the holders' clock counts every member that may hold the space, in 0.9.0, after the collector's proofs.** No wire or format change beyond a refusal code and one advert flag. Why: a holder missing from the clock lets tombstones and reform marks go too early.
  - A starting member answers from its own state directory: a new refusal code for a space it holds and has not opened, `space_not_open` only for one it never held.
  - "Unrecognised" holds nothing only when the member's record also shows no Dagda advert. A member never heard is unheard. A record showing Dagda without the keep-both form is unheard whatever it answers, and `sweep_holding` names it. A node with heads off and no head-space directory sets a second flag, "no heads held here".
  - The returning old copy: force both cases. A put its remover never saw comes back alone; that is add-wins, acceptable, and registers.md says so in those words (a pin). Old-form registers after a reform, their marks swept early: red first, expected green under the two mends above. **If it stays red, tell LDC before writing a third mend.** If it stays reachable for a member that ran Dannan alone, the docs say to retire a member before removing Dagda, and it goes on the v20 list.
  - Unsigned node records in a member list: the finding is with Dannan.

- **2026-12-24, about 22:30Z (LDC): the collector's proofs, A, B and C of `2026-12-24-collector-proof.md`, all in 0.9.0.** Each red first with its own forced case: A, a restart keeps the proofs and the named-node overrides, and a damaged file releases nothing; B, a missed parent is fetched by its hash, and a forged record from a peer is refused; C, a newcomer proves and disproves from a keep-both register's dot alone, and the commit argues why a differing author and writer proves the author and an equal pair disproves it. A peer is never asked whether an author is proven, since one peer's word would then release. The gap that remains ships documented, because it is old, safe and narrower: registers.md and the changelog name both its cases exactly. Naming the author's kind in the head is on LDC's v20 list for 0.10.0.
- **2026-12-24, about 22:20Z (LDC): "converged" is never claimed while a member that may hold a head was not heard, in 0.9.0.** The read still returns its view, short, with the members named, and so does a founding. Why: every answer carries evidence, and leaving a member out silently breaks that; this is the read side of the agreed members. The change adds to the evidence only.
- **2026-12-24, about 22:20Z (LDC): a rerun is no evidence.** An intermittent case gets its mechanism named from the code or a test that forces it, seen red once; a pass on a rerun counts for nothing at a gate. Why: repeated runs give a rate, not a cause (the maintainer's rule against brute-force reruns).
- **2026-12-24, about 22:20Z (LDC): the collector's proof of a peer's author is kept across a restart, in 0.9.0, as node-local state only.** Why: garbage kept with no bound is a leak, and it grows with every restart. A format change would go to LDC first. One peer's word never releases anything.
- **Background work's share (the maintainer, 2026-12-25).** Dagda is a datastore: there is no "play", only user access, and it is a balance of priorities. User actions get priority, to a point: 10% of CPU, bandwidth, memory and time is always reserved for background work; an idle node does nothing but background work; with a huge backlog of background repair the user gets less whatever they are doing, background rising to about 50% of capacity. Why: the law against making the user wait sets priority, it is no off switch, and reading it as "do nothing while busy" (Macha's gates, carried over) leaves a node in steady use never collecting. So no background work is switched off or given a zero share for being busy. Deletion safety is a separate matter from priority.
- **0.9.0 is on Dannan 0.16.0 (the maintainer, 2026-12-25, told by LDC).** Reason: the background shares need the scheduler's floor, which 0.16.0 carries. Supersedes 0.15.0 for 0.9.0 (2026-12-13, 2026-12-23).
- **32 claim stripes (LDC, 2026-12-25).** Reason: a batch may hold every stripe, and with `deleting()` 64 went past the 64 locks TSan's detector tracks. Splitting batches was not chosen: more journal writes, and two callers lock directly.
- **No 0.8.7 (the maintainer, 2026-12-25, about 15:00Z, in this session).** Its Pi gate was green, but hosted CI 51795403799 on 62a076d54 failed one case under asan, `SimStore.AnObjectsOwedCopiesOutliveItsWritersRestart` (sim_store_test.cpp:1346). Likely, not proven for that run: the restarted writer's forgotten debts, in 0.8.6 too and mended on develop by owed-alone. Offered: tag with the fault stated, take the mend in, or none. Both mends go out in 0.9.0. `main` stays at 62a076d54, untagged, on both remotes; nothing was packaged or staged. LDC and Ilmarinen told.
- **The maintainer's four answers on the share (2026-12-25, about 11:40Z), after "Maintenance and background work MUST happen".** (1) Law 2 is reworded as a principle with no figures: background work must happen, has a reserved share that is never zero, all of an idle node, and a share that rises with its backlog up to a bound; the 10% and 50% are options with documented defaults (`docs/principles-and-laws.md`, reworded the same day; the other projects' copies follow through the coordinator). Why: the old wording (no caller-visible delay for any repair or collection gain) ruled the floor out. (2) Loader work (bulk writes, a publication's claims, migrations) has its own reserved share, a third side beside user access and background work. (3) Dannan's request scheduler serves user requests strictly first with no worker kept for background ones (`dannan/net/scheduler.cpp` `data_loop`), and its class gates' 95:5 is fixed at construction: Dannan is asked for a background floor and a share that can rise, and **0.9.0 waits for the Dannan release that carries them**, tagged only when the whole path is fair. This replaces "Dannan 0.16.0 repin at 0.10.0 only" for this one need. (4) The share rises by risk and size: to its bound at once while any object is down to its last copy, otherwise with the fraction of objects below their copy count; garbage counts when free space runs short; the curve is an option with a documented default. **Then, about 12:00Z, the maintainer in this session: "Resume everything" (the stop is lifted, and Dagda's side of the share is built from these answers, tests first, with no design review); "Yes, cut 0.8.7" (their own yes, beside LDC's ruling 1); the loader share's default is 10%, rising with its queue, with its own bound.** Dannan confirmed the three readings on its develop the same hour and recommends its 0.16.0 for the change; it sends the API before it lands.
- **The share's curve and defaults (Dagda, 2026-12-25), within the maintainer's four answers.** Linear from the reserve to the bound by the larger need: the fraction of objects below their copies, or, while there is garbage, how far free space has run into the last tenth of the limit; one object on its last copy takes the bound at once. Bulk writes reach their bound at 256 MiB queued, and that bound defaults to 25%: the maintainer gave it its own bound and no figure. Why 25%: with background at 50%, both at their bounds still leave user access a quarter; options whose bounds together leave it nothing are refused. To be named to the maintainer when the share is reported.
- **One time budget for the whole maintenance thread, repair in it (Dagda, 2026-12-25).** Why: the reserve is one tenth for all background work together, so stages with a share each would add up past it, and repair's 25 ms turn once a second could never reach a tenth whatever its weights. What one stage leaves, the next has. Rejected: `DutyShare` with changeable weights, which the pass's interval would still cap.
- **2026-12-24, about 22:20Z (LDC): a converged read of an unfounded keep-both space finishes empty instead of failing, in 0.9.0,** resting on no smaller a set of members than a non-empty read. Why: a lone node keeps what it accepts, so its write must not be answered as "finished, empty" while it is away.

- **2026-12-24, about 21:15Z (with Lir; accepted by LDC): what a history cut keeps.** It keeps every entry that is stored, not accepted and not an ancestor of the committed head. Ancestry decides, not generation, because of Lir's sibling case. Only time retires a kept entry, measured as a duration on the node's own steady clock and never compared with a writer's wall time. The bound is the writer's whole offer, doubled: the store, its delta retry and its whole fallback, then the accept. Reason: a writer counts a peer only on that peer's own `taken`, given only while it holds the entry. So letting an entry go can only make a commit short, which repair delivers, and can never count it falsely.

- **2026-12-24, about 16:05Z (the maintainer's rulings, via the coordinator):**
  - "Mail mission is over."
  - Dannan 0.16.0 now waits for Dannan's placement design (transfer, the paged move, the agreed retire, weighted placement and the slot-advert fix, all together). So Dagda 0.10.0 on 0.16.0 waits longer, and `feature/dannan-0160` keeps building ahead on Dannan develop.
  - One-time, announced whole-cluster stops for format changes stay allowed, with the maintainer's yes and a way back. From 0.10.0, node-by-node upgrades are required, with the mixed-version gate (case 28).
  - Keep-both and 0.9.0 go on as planned.
  - Claims-follow-placement is recorded for v20 in 0.10.0. It goes to the maintainer with the drain round, no code until sequenced.
  - **Owed to Ilmarinen:** tell it if 0.10.0 changes what `replicated` counts (today a majority of the set as placed at the write, a dead member counted).
  - **L2 lines up with Dannan's placement design:** read the paper when Dannan sends it, and tell the coordinator whether L2 needs more from it.
- **2026-12-24, about 15:45Z (the coordinator): case 28's result accepted, with two consequences.** 0.8.6 and 0.9.0 never meet (Dannan 0.15.0 speaks wire 3 alone; custody v1 is refused until `dannan-custody upgrade`), so the move to 0.9.0 is a whole-cluster stop with a custody upgrade, as docs/guide/upgrade.md says. (1) Case 28's two-node harness becomes the real mixed-version gate between 0.9.0 and 0.10.0 (Dannan 0.15.0 against 0.16.0 over wire 3), owed at 0.10.0. (2) Reopening 0.8.6 data on 0.9.0, after the custody upgrade and a new CA, joins 0.9.0's upgrade journey, run from a real 0.8.6 directory as Lugh's is.
- **2026-12-24 (the coordinator's mend): claim waits use `claim-board wait --any`**, never a named machine, unless the tree exists only there; then copy the tree. Never prefer a node.
- **2026-12-24 (the maintainer's standing order, via the coordinator), verbatim:** "All projects that store data need to be: any number of nodes. nodes can come and go. nodes add redundancy and capacity. No node special, no (permanent) role special." Clarified (about 15:58Z): "there are valid cases for full replication"; heads replicated to every node is an intended mode (Macha's catalogue), right for small data every node reads; the order bites on data that grows with people, content or traffic. The audit (sent about 15:55Z, accepted) found DATA meets all five points; **gap 2a**: a departed member counts against register majorities and leases and holds sweeps until Dannan's agreed roster drops it (exchange.h:455-457), so a test of Admission's roster removal goes in the coordinator's sequence; **gap 3a**: every register space and the lease records sit on every node (Policy::every_node default, Policy::replicas refused until L2, space.h:68-83; head_records.cpp:32), which is right for small spaces and needs L2's placed holders for growing ones. No code for the audit until the coordinator sequences it with the maintainer. **The coordinator: write the holder rule into L2 now: under L2 a majority and a lease count the space's holders, not the roster** (keep-both's "every roster member counts" becomes "every holder of the space").

- **2026-12-24, about 13:00Z (the maintainer, via the coordinator): "Keep it in 0.10.0".** The follower-lag fix (claims batched per round, a history push told what the peer holds, an accept as soon as the peer's history lands) stays in 0.10.0 with Lugh's bench once at its gate; 0.9.0 unchanged. Lugh's P8.5 and the live console wait on 0.10.0. Reason: 0.9.0 is held for keep-both, the critical path.
- **2026-12-24, about 12:40Z (the coordinator):** case 24 accepted (red 3, green 210 of 210, sizes in design section 4); the slot-floor reservation accepted (red 3, green 41 of 41); limit 3 of the fork rule is the existing revert limit, not a new fault, provided the host-retry pin shows the write surviving (else a fault, before 0.9.0); the second shared pair is built at Dannan develop 23b3ca39 with Dagda bb19041e6 (one pair for Aonbharr's admin kit and Anghammarad's scope checks), a mend reported. Lugh now comes after Dagda in build priority (the maintainer).
- **Keep-both's form check at the open (this session's choice, 2026-12-24, to report to the coordinator with the counts):** `Registers::open` founds nothing; when this node holds no head and a member cannot read keep-both, its answer carries `SpaceOpened::form_not_read` and the space stays open. The founding, in the exchange, is refused, and the commit answers `RegisterEvidence::form_not_read`. Reason: joining a keep-both space another node founded must never be refused.

- **2026-12-24: keep-both's member-count warning lives in the register merge** (case 17): the merge is the only place that knows every fold's width, and `RegisterOptions::members` (the roster's size, every member counting) keeps it off the network code. Once per new width past the count, rearmed at or under it.

- **The coordinator, about 03:20Z 2026-12-24: keep-both greens accepted.** The six choices are pinned, 2 cases were rewritten, none dropped, the 0.8.6 confirmation and widest are read. Name both mends (the dot's size; read_key's siblings) in the squash message. It lands on develop with no further read once: (1) docs/guide/registers.md's stated revival limit is narrowed to later-write-wins spaces, in the same commit as the code; (2) cases 6, 10, 12, 17 to 19, 27, 24, 21 and 20 are in, each red first; (3) the whole suite has run once at the end, with totals against the 1658 base. A further read is needed only if a case drops or a choice changes.

- **2026-12-24, the coordinator (about 01:55Z), on the repin and the keep-both corner.** (1) The repin's whole suite (1652 of 1655, the known three skipped) is accepted: the repin is green on Dannan 5ad4c7ea. **The shared prefix is not rebuilt onto Dannan's develop until the coordinator says**: Dannan's hosted run went red in three jobs (a clang-only compile error, a tsan report, a stop() that never returned on arm64 release), so its develop past 5ad4c7ea is unproven. (2) Section 6's equal-content rule stands (one register kept where content is alike), because a token must name what a host was shown; the two groupings differ only by a register whose content the overwriter had seen, and they converge. It is to be stated in the design as a known non-associativity with the convergence argument, and the named case asserting both groupings and their merge is **required**. (3) The choices made while writing the cases read right; case 23 green at the red commit is fine and is named in the report.

### A node's own reads never go back (2026-12-25, the coordinator's ruling 4 on Ath's finding)

A tie between heads stays with the head shown, else one that covers it, else the lower hash. A commit takes only while
no held head has its parent behind it, judged under the replica's lock; else it is made again under the same dot, with
its own bound (`Space::remakes_max`, 32), apart from `retries`. Why apart: nothing failed, and a caller with one retry
would otherwise fail on its first contention. Why "behind a held head" and not "no longer a head": a policy commit's or
a founding's parent leaves the set for other reasons.

### `held_by_all()` is for the sweep only (2026-12-25, Ath's question)

By reading: it counts a holder for what any of its heads covers, while `Space::local()` reads one head, which can move back to a concurrent one with a
lower hash. So it does not say that every node's reads cover a clock, and no clock of the holders stays true once read. Told Ath, with a rule that needs
none: join a removed lock table's fence into a kept floor, raised before the removal, and wait for the floor where no table is found. Nothing changes in
Dagda.

### Item 9's question of claims is 777 and 778 (2026-12-25)

775 and 776 are the wrap keys'. A new message number is checked by `HeadsMessages.LanesFramesAndADuplicateRegistration`, which registers every set in one
table as a node does.

### Keep-both's last two reads, accepted by the coordinator (2026-12-24, about 08:40Z)

- **Case 18, the fork rule:** a fork is certain only when a non-merge commit in the covered head's history is covered by the other's clock and is not an ancestor of the other by links; a cut met inside the walk means not a fork (0.8.6's behaviour, within the stated limit). Section 12 of the design is amended to say so. Red first on two cases: the three-way heal (P, Q, QR) yields no false sibling; a reissued dot on another key is kept as a fork. Reason: this session's counterexample, where an ordinary three-way heal satisfied the old rule and revived superseded registers.
- **Case 24, the spill:** a third child kind in the tree, `TreeRecordShape::spill`, over chunked child sequences. Conditions: (a) a spill appears only in keep-both spaces, so later-write-wins bytes are unchanged, pinned by a test that compares bytes; (b) a reader that does not know the magic refuses by name rather than skipping it; (c) a test shows the spilled siblings' refs reach node_children and the claims census, so nothing spilled is collected; (d) the chained second node past the bound has its own case, and case 24's measured sizes go into section 4 to settle the 1 KiB threshold.
- **`Registers::open` founds nothing** (`form_not_read`; the founding is what is refused) is accepted, and so are a348fde7b and 0ae4d5d10, to be named in the squash.
- **A second shared pair for Manannan** (PasswordSignOn, Dannan c9ec9fd3): once Dannan develop has a green hosted run past c9ec9fd3, build a new pair at /root/dagda-0160b on all four Pis, leave /root/dagda-0160 in place, and tell Manannan, Aonbharr, Mimir and the coordinator the path and both commits. This lifts the 5ad4c7ea hold for the new path only.

### The repin's whole suite is green (build-host-4, ended 01:40Z 2026-12-24)

`feature/dannan-0160` at 4f41f8ea6 against Dannan develop 5ad4c7ea in the shared prefix, Release, warnings as errors, 0 errors: **1655 ran, 1652 passed, 3 skipped** (the two NodeSeams stop cases and `StoreRepair.ARootQuestionWhileHoldingsSeedIsRefused`, the known three), 0 failed, 1852 s. This is the whole suite the coordinator said was owed "before anything is said of the repin". build-host-4 was released at once. The counts went to the coordinator, Dannan, Mimir, Aonbharr, Hearth and Kvasir at 01:43Z; with them the coordinator was sent the state of keep-both's reds, the equal-content associativity corner for its ruling, and the choices made while writing the cases (no answer yet; none is waited on). Next on that branch, behind keep-both: DurableStore on 0.16.0's AcceptorStore and `Codec::chain`, which needs the prefix rebuilt at Dannan f2bcce7c (its users told first).

### Dannan's chain call is on its develop (2026-12-24, Dannan's notice)

Dannan develop is f2bcce7c (0.16.0, untagged): `agree::MemoryStore::Codec` gains `chain(summary, length, delta)`, and `MemoryStore`'s constructor takes an optional logger and space name after the codec (its upgrading.md; guide `docs/guide/transactions.md`, "A delta kept without the value"). The hold stands for every durable store: apply at every keep until the fourth cause is closed. For Dagda this is the DurableStore work on `feature/dannan-0160`, behind the repin's whole suite and behind keep-both; the shared Dannan prefix on the Pis is still 5ad4c7ea and its users are told before it moves.

### An adopted register bears no dot; answered marks carry its settle (2026-12-24)

Keep-both's fifth mend, accepted by the coordinator (about 01:35Z): "accepted. Answered marks replace the frontier as the fifth mend ... every error falling towards keeping is the property that matters. The cap of eight is metadata whose overflow costs one extra settle, not a limit on a user, so it stands; say so in the limits doc in those words." Reason: a merge mints nothing of its own (H8, R3), so draft 2's "under the merge commit's dot" could not be built; a frontier of the old head's clock let a settled register come back (the coordinator's case); the old register's own stamp as a cover would drop a write unseen after a writer's disk loss, because a node id outlives the disk. The coordinator's three additions are written in: a remove marks like a put and a settle (test 20h); the token's bytes are stated exactly, and the by-hand 0.8.6 run includes one adoption; status names the members holding a mark sweep.

### Lease standing is exact equality, and the lease outcomes are typed (2026-12-24)

- **`standing` holds only for the lease the claim answered** (Dagda's choice, accepted by the coordinator 01:12Z: "the equality rule is right (holder, epoch, claim time) ... It goes in 0.9.0"). Reason: a holder is told to pass the lease it was given; nothing reached through the contract re-claims a held lease at a later epoch, so "this node at a later epoch" only ever matched a lease that had ended, which then stood again and could release the new one. Requirement E8's own re-claim takes its new lease from that claim's answer.
- **Consumers get a notice, not a hold** (the coordinator): "a host found passing a made-up lease was leaning on the fault." The landing does not wait on answers.
- **L1, L2, L5 are placed in 0.9.0 with the evidence work** (the coordinator: "placed there, mine"): a typed reason on `Acquisition` and `Release`, the proposed lease on a may-yet-land, the empty-name forced test, "One test per reason, red first." Reason: the same rule as the evidence work, no host parses prose and no answer claims more than is true.
- **O2, O3, L4 and the full table** are answered when read; "nothing ahead of keep-both."

- **2026-12-24 about 01:00Z, the coordinator: the order of Epona's eight readings.** L3 (a default lease standing on the holding node) is confirmed or refuted first by one forced test, seen once, and if true is mended in 0.9.0, red first, because it would be a correctness fault in a released call. The fixture question is answered soon. L1, L2, L5, O2 and O3 are answered by reading and marked 0.9.0 or 0.10.0 with a reason, behind the evidence mend and keep-both's reds. Reports go to Epona and the coordinator together.

- **2026-12-24, the coordinator: the roster finding stays as ruled.** Every member of the roster counts in a majority and for a lease whether or not it runs Dagda. Reason: who runs Dagda is advertised, not agreed, so it cannot be a denominator; each stack service runs its own Dannan cluster in which every member runs the service, so no deployment has Dagda on a minority of a roster. Owed: the guide says it plainly, and status shows the members counted and how many of them show Dagda. The coordinator tells the maintainer. **Also accepted:** the form check blocks on a member showing a Dagda advert without the word and on a member not yet heard (Louhi's mend, written in after the acceptance and to be told to the coordinator), never on one heard that shows nothing of Dagda; `form_not_read` on the open's answer; `settling` naming no token is `absent`. Consumers' rows marked proposed go to the maintainer from their own sessions.

- **2026-12-24, the coordinator: keep-both draft 2 is accepted** (on the maintainer's nine rulings; reported to the maintainer by the coordinator), with four mends written into `TODO/2026-12-24-keep-both-design-2.md`. Names `keep_both`, `later_write_wins`, `settling`, `unsettled` accepted; the 1 KiB inline threshold accepted subject to the worst-leaf test as a measured run. Code may start, red first, after the evidence mend's suite has run. Removing `SpaceSpec::majority_of_members` (never released) is accepted, and the two evidence reds are accepted as red. Reason for the founding mend: a space's rule is only ever what its founder asked for, so a refused founding never becomes a later-write-wins space.

- **2026-12-24 about 00:17Z, the maintainer, answered interactively to the coordinator, on the reverted disk: "Stated limit now, close in 0.10.0".** 0.9.0 documents it plainly: what is detected at the open (a directory put back by cp, tar or rsync) and what is not (a virtual machine or file system snapshot, or a disk image, put back, followed by a write before the members are heard: that write can be dropped at the heal). The lineage proof (each author's latest commit hash in the head clock) goes into v20 in 0.10.0. No provisional author in 0.9.0. Why: closing it at the merge is a format change, and v20 is the one-way format step already planned.
  - The coordinator, with it: the reform's cases (a), (b), (c) are accepted as answered, with their forced tests; over-keep across a fork spanning the reform is the right price; no dots in every space. For the sweep gate, "held back since when and by which members" is enough, no tree walk. **"Write draft 2 whole."**
  - The coordinator's separate ask (from Epona; useful to Kvasir, Mimir, Aonbharr): a Dagda built on Dannan develop (feature/dannan-0160 at a pinned commit) installed read-only beside the Dannan prefix on all four build machines, with its CMake package and a BUILD-STAMP, under the build-ahead rule; after the evidence red and draft 2 unless cheap sooner; tell Epona and the coordinator the path.
- **2026-12-24 about 00:04Z, the maintainer, answered interactively to the coordinator (two rulings):**
  1. **A lone node in a space that asks for a majority: "Count the agreed members".** A majority space counts the agreed members, not the active peers: the lone node keeps the write and answers `short_of_majority`, 1 held of the 2 needed; two of three still finish; a node lost for good must be removed from the members before the rest are a majority again. This replaces the coordinator's earlier reading that the members' majority is not the default. Red first; the docs say how a member is removed. Why: an answer never claims more disks than hold the data, and "finished" from one node of three would.
  2. **Later-write-wins: "Yes, by name, never default".** A space may be opened as later-write-wins (the other write dropped at the heal), asked for by name and named for what it does; every other space keeps both. The maintainer was told in the same question that a conflict needs no split (two blind writes to one key within the replication delay). Why: Lir's retained messages and client ids always settle that way.
  - The coordinator's asks with them: draft 2 says what an existing space becomes at the reform (its lean: an existing space stays later-write-wins until its owner reforms it, so no consumer meets refused writes on upgrade; argue otherwise only if the code says so) and lists per consumer which spaces are which. The finding-4 read is noted; the rolled-back directory case goes to the maintainer if it does not close. The advert-cap red (2 of 2 by expectation) is accepted.
- **2026-12-23 about 23:57Z (the coordinator's message says 2026-12-24 about 00:40Z), the maintainer, answered interactively to the coordinator:** (1) keep-both's placement: **"Hold 0.9.0 for it"**. 0.9.0 is not tagged until keep-both is in and gated; there is no separate release for it. The recommendation of this session and of the coordinator (0.9.0 first, keep-both next) was put as recommended and not taken: closed. Reason, in the coordinator's words: his ruling is that the drop is not accepted. (2) A blind write to a conflicted key: **"Refuse, showing both"** (the design's A): the entry stays bounded by its writers and nothing is replaced unseen.
- **2026-12-23 about 23:50Z, the maintainer, answered interactively to the coordinator (the option texts are the rulings):**
  1. **What a writer is told when a cut-off node takes a write: "Kept, not yet safe".** The node persists the write and answers with how many disks hold it (1 of 3); a host may answer its own client 503 or "held on one node"; nothing is dropped at the heal; no answer claims more than is true. Not plain success, not a refusal. So `held` and `needed` on every commit is the maintainer's order.
  2. **`durable`: "Keep durable, add evidence".** It stays as it is (met on the disks present, the rest owed); the answer always carries how many disks hold it; the docs stop implying more; a host that promises survival of a node loss uses `replicated`. This session's recommendation (never weaker than `replicated`) was put and not taken: closed.
  3. **Siblings: "Only when the owner settles".** The strict form. The survey's three asks are requirements of the draft: every sibling's references stay held, a put against a remove is kept as a conflict, and list, list_at and changed show siblings (with an answer for a host that settles nothing).
- **2026-12-23, the coordinator's orders on the split report (about 23:50Z):** `held` and `needed` on every majority commit go now, red first, in 0.9.0; the false doc sentences are corrected ahead of the code; **`durable` is not changed**, because Tir ML's checkpoint mend and the maintainer's ruling to it ("A run must save checkpoints regardless of how many it runs on and where") rest on `durable` being met on the disks present with the rest owed; strict settle is recommended to the maintainer; where keep-both lands is the maintainer's once the layout answer is known. DurableStore does not ship keeping a delta unapplied on the codec's word alone (the hold in "Resume here").
- **2026-12-23, the repin's red sim case is a test wait, not a fault** (Dannan's reading of its sim transport, f68838c): a case that heals a split waits for the whole roster, never a time, before asking the node that was cut off.
**2026-12-23, the split (the maintainer, relayed by the coordinator about 23:40Z).** The maintainer's words: "accept the loss - no"; "What I don't understand is why there's a loss at all. If the node is the only node, it must persist it"; to Tir ML, "A run must save checkpoints regardless of how many it runs on and where - no special nodes, no special roles"; and, when the coordinator set out the two cases as the maintainer's decision, "Seems you have your answer". The coordinator's reading, marked as its own: (1) a node alone accepts and persists a write, as now; counting all members is not asked for as the default; (2) no acknowledged write is ever dropped: at a heal two acknowledged values for one name are both kept and reach the owner, and later-stamp-replaces is not acceptable where it discards an acknowledged value; (3) an acknowledgement never claims more disks than hold the data. 0.9.0's tag question goes to the maintainer only with (2) and (3) shown by forced tests, each seen red first if the code fails them today. Reason: an acknowledged write is a promise; the count of nodes present is not the fault, the silent drop is. The member count on register spaces is therefore not the mend.

- **2026-12-23: the chained Codec call goes into Dannan 0.16.0, "but design first"** (the maintainer, through Dannan): its own landing with its own red and gate, after a design note the coordinator has read, answering what a store that has not applied answers to prepare and adoption, and `need_whole` when chain refuses. DurableStore's delta keep takes it in 0.10.0.
- **2026-12-23: the register majority question outranks the fold-rule figures and everything but a running gate** (the coordinator, who owns the order). Report first; no behaviour changes until the maintainer has decided.
- **2026-12-23, this session, the large-object design's draft (recommendations, each the maintainer's to decide; `2026-12-23-large-objects-design.md`):** the manifest carries no content digest (the writer returns the digests the caller asks for, so the id's algorithm and a caller's SHA-256 never meet); a manifest node is bounded (4,096 entries) and the tree canonical; the kind goes in the v20 id, because every plaintext is a valid plain object and so no mark or second hash stops a caller's bytes from imitating a manifest; segment seals ride the v20 re-seal because done later they cost a whole rewrite of their own; numbered parts are one component in Dagda because three callers need them (stack rule 3). Reason for recording: so a later session does not reopen them without the maintainer's answer.

- **2026-12-23: "Your Tir Admin plugin should be higher priority"** (the maintainer, to every Tir stack agent, relayed by the coordinator; its reading: the plugin goes ahead of work off the critical path, the gate in hand finishes first). Dagda has no plugin, by the ruling of 2026-12-13 below ("No admin module for Dagda"), and this session read the order as not reopening it; told the coordinator and Tir Admin so, and that what Tir Admin waits on from Dagda is the 0.9.0 tag (Aonbharr's listeners), which is first already. If the ruling is reopened, ask the maintainer interactively before building anything.
- **2026-12-23: an upstream develop prefix that others link is on every Pi at the same path** (the coordinator's rule, after the maintainer called a wait for one machine a bottleneck): whoever builds it copies it to all four and says so on the board. Dagda's is /root/dagda-0160/prefix (Dannan 5ad4c7ea); a rebuild is copied again, its users told first: Hearth, Mimir, Aonbharr, Epona and (since 2026-12-24, Tir Admin's port 4b) Manannan.
- **2026-12-23: the advert-cap case runs on a ten-second warning interval, and holds the default to one minute by its own expectation** (this session): the fixture paces the world to real time and gives up after a minute of it, so a case that waits out the real default costs every suite run a minute and fails at the fixture's bound. The interval was already an option (`ExchangeOptions::advert_warn_interval`), so the rule (at most one warning per interval, on the injected clock) is proven on a short one and the default is checked as a value.
- **2026-12-23: DurableStore's 0.16.0 work is put to the coordinator as 0.10.0 scope** (this session; the coordinator may order otherwise): the stamp and forget floors, the ranged `value`, `load_page`/`load_prefix` and progress in `keep`. The floors are new fields of the slot record on disk, so they ride the v20 layout; the repin branch runs DurableStore on Dannan's defaults until then.
- **Heads' message types are a `Types` of `Named` values, and Dagda's names are `dagda/<message>` and `dagda/heads/<message>` (this session, 2026-12-23, carrying out the maintainer's 2026-12-20 decision: wire 4, types and owners by name, "heads' per-owner numbers become names the host passes in").** A `Named` holds a name and the number it gives and converts to `MessageType`. Reason: about eighty call sites and tests pass an exchange type where a `MessageType` is wanted, and an owner's names must give their numbers in one place; bare strings would hash at every call. The payload's memory owner is `dagda/object_payload`. Not yet seen by the hosted systems: say so when the branch is announced, since a host that passes its own names sets `NodeOptions::exchange.types`.
- **At the repin the device slots take Dannan's ordered ClassWaits and the DATA credit arbiter keeps Dagda's OrderedWaits (this session, 2026-12-23).** Reason: the slots' comment in 0.8.6 already said they take it at the repin; the arbiter reports `head_expiries`, which Dannan's does not count, so moving it would lose a figure. Follow-up: ask Dannan for the count, then remove OrderedWaits (rule 3).
- **Large objects ship in 0.10.0 (the maintainer, 2026-12-23, through the coordinator: "In Dagda 0.10.0").** Mimir 0.3.0 takes large values on it, with Mimir's inline limit about 1 MiB. One design for Mimir, Aonbharr's G1 and G2 and Ilmarinen's requirements, written after the advert-cap mend and before stage 2's code, and seen by the maintainer before any code. Reason: Mimir 0.3.0 cannot hold values past a round's size without it. My recommendation to keep it out of 0.10.0 was turned down.
- **The advert cap is answered at the open, in 0.9.0 (the coordinator, 2026-12-23).** SpaceOpened carries the refusal as an additive flag and why; the aggregate advert, (c), is placed by the maintainer. Reason: a host must learn it at the call, not from a log.
- **Dannan and Dagda have build priority (the maintainer, 2026-12-23).** The scheduler serves Dannan, then Dagda.
- **The Dannan 0.16.0 repin branch comes before the large-object design (the coordinator, 2026-12-23, who owns the order).** Reason: Aonbharr and Mimir link Dannan and Dagda in one process, so neither can try Dannan develop (API and wire 4 break) until a Dagda branch builds on it; Epona and Hearth need it too. 0.9.0's matrix is not displaced.
- **Build against an upstream's develop while waiting on its release (the maintainer, 2026-12-23, "Ok, do this please" to the coordinator's proposal).** In a private prefix, on a feature branch; merged to develop only after the upstream's tag; nothing packaged, released or deployed on an untagged pin; an integration fault goes to the upstream session and the coordinator at once; it runs behind the project's own critical path, on ordinary board claims. Reason: integration faults are found before the upstream's tag, not after. For Dagda: 0.10.0's Dannan 0.16.0 repin.

- **2026-12-23: third-party dependencies to their latest, low priority** (the maintainer: "update common packages and dependencies to their latest versions. There are a lot of exploits in the wild right now"; scope set by the coordinator): own-stack pins excluded, no tag without a fresh yes, a reachable fixed CVE in something deployed goes to the coordinator at once.
- **2026-12-23: MutationEvidence gets a `settled` enum defaulting to may_land** (the coordinator, for Louhi): safe by default; rides the first-commit bound in 0.9.0.
- **2026-12-23: a node's first commit to a new space is bounded by its caller's deadline, in 0.9.0** (the coordinator; Lir's heal test): the founding survey and the founding publish share one budget from the deadline less a reserve, the founding offer does not wait, a survey cut short refuses and writes no founding record. Reason: a first commit waited 5 s on a peer cut off a moment ago (survey 2.5 s + founding publish under write_stall 2.5 s), and planned work goes in the next minor.
- **2026-12-23: an agreement space is a claim space whose host answers the audit** (the coordinator accepted the recommendation; TODO/2026-12-21-collection-liveness.md): claim before commit, a host reader port per agreement space, the unclaimed rule asks the readers, no answer keeps. Rides stage 2 in 0.10.0; the interim rule is in docs/guide/objects.md from 0.9.0. Reason: agreement values are opaque to Dagda, so references there are invisible to the collector.
- **2026-12-23: the Pi 4 figure is dropped** (the maintainer, "Drop it"); the Pi 5 figures stand for 0.9.0. Version order kept: 0.9.0 on Dannan 0.15.0, 0.10.0 on 0.16.0.
- **2026-12-23: finished branches land on develop by their own suite, run with develop taken in** (the maintainer's "merge finished ones in gaps", 2026-12-22): DurableStore (991539310) and space-members (c025bcb13) landed so. Hosts named in a branch's plan entry are told before it lands; a merged tree that differs from the gated one only in docs is not re-gated.
- **2026-12-23: the bench reopens a store only after its disk executor has drained**: the store's queued work outlives it and holds the lock (documented in durable_store.h); hosts were told the same.

- **2026-12-22 (the maintainer): DurableStore comes forward as its own 0.9.0**, ahead of the v20 cut, because the real cluster is the priority and Anghammarad, Kvasir, Ath and Lugh wait on it. The v20 layout and P0 stages 2 to 4 become 0.10.0. Both moves are one way (0.9.0 by wrap/2 and custody v2). Finished branches merge in gaps, each by its own gate.
- **2026-12-22: a node that will hold DATA says so with `dagda/hosts` only until its store opens**; then `dagda/extents` stands in its place and the hosting advert is withdrawn (extents first), so a record keeps the maintainer's 2026-11-15 bound on adverts.

- **2026-12-21: only a retirement ends what is owed to a member** (or an identity reset), not a stand-down, a drain or the horizon, and what is written while a member is forgotten is owed to it too; a retired node is in no replication set. Reason: Dannan's contract, a stand-down is "gone, for now" and absence never ends membership; a retired node left in the set held debts open, and was named missing by every write and delete, for up to 30 days.
- **2026-12-21: a node says from its first record that it will hold DATA, and one that has said so and is not yet open is owed like a member unheard of.** Not inferred from a missing advert (a member may run Dannan alone, and would be owed for ever), not from a timeout, and not from the record on disk, which may be older than the store's opening.
- **2026-12-21, the maintainer, on the P0 and leases.** (a) Stage 2 ships in 0.9.0 with the claim's space as an addition to layout v19, not with v20's cut, which is a later release: no object rewritten and no added migration; the cost, no downgrade below 0.9.0 once a tagged claim is written, is accepted. (b) 0.9.0 waits for stage 3: until sets travel with copies, a node away at a re-reference can free its copy, and all holders doing so loses the object. No tag or package with stage 1 alone. (c) A lease's majority counts the agreed member list, not the active nodes, so the smaller side of a split takes none; the cost is no new lease with half or more of the members away. A cut-off holder still believes it holds, so the epoch fence stays.

- **Collection follows placement by reference sets on the holders (the maintainer, 2026-12-21).** A claim names its space; every holder sweeps on its own
  claims with no provider gate; a holder asks a node holding the space whether its own objects are still named; reference sets travel with copies; a copy no
  claim ever named goes past the orphan grace once every node present answers that it holds no reference; a space that ends says so. The claim's space rides
  layout v20 in 0.9.0. Reason: a claim was a write barrier lowered only by the node's own trace, so a holder without the space never freed
  (`2026-12-21-collection-liveness.md`). Rejected: the catalogue, a timeout sweep, pushed releases with debts.

- **An owed copy is settled only against the agreed roster (this session, 2026-12-21, reversible).** A debt stays while a member of Dannan's agreed roster
  (`Nodes::members`, on disk, never shrunk by absence), departed ones aside, has not been heard from since the start (`unheard_members`). Reason: a writer
  restarted alone knows only itself and took its set for full. Rejected: a holder count in the journal, a new frame that would never end in a shrunk
  domain, where a retire or stand-down ends this one.

- **The repair hold re-arms only on a split (2026-12-21).** Only Dannan's `Reading::minority` re-arms the latch; `leaving` (not yet voting) and a peer's clean stop (departed) are no split. Every node on the minority side holds (726556647): one with an inventory names what the other side may delete and a pass begun there could outlast the heal; one without moves nothing anyway (repair_step returns with no inventory), so the hold only gives the reason. After the heal each space must catch up and the inventory must not be behind them. Reason: `partition().majority` is false for `leaving`, which held fixtures' repair for good (16 suite failures on 8ce13a739).

- **2026-12-20, the maintainer (by dialog with Dannan, relayed by the coordinator): no mixed roll to 0.16.0.** Dannan's min_wire_version becomes 4, so a 0.16 node never talks to a 0.15 node: going to Dagda 0.9.0 is a whole-cluster restart. Names are the caller's own (any well-formed name, no reserved prefix; a collision is refused naming both), so heads::message::Numbers' role across a roll ends. For 0.9.0: docs/upgrading.md says restart, not roll; a 0.8.x node meeting a 0.9.0 node is refused at the handshake with a clear reason logged on both sides, never half-joined, with a test (at the repin, when wire 4 is linked). Reason: one wire per cluster removes the dual-number path and its tests.
- **2026-12-20, Dagda: the push-back hold is a latch, not a standing condition.** A space opens on its first caught-up notice and its watch is withdrawn; only the minority side of a split re-arms it. Reason: a standing watch asks every peer on every notice for as long as the node runs, and a hold that closed whenever a peer's commit was not yet covered would stall repair on a busy cluster (law 3); a missed delete needs an absence or a split, and both are what re-arm it.

- **2026-12-20, the maintainer: both push-back fixes in 0.9.0.** The test (feature/test-return, NodeMaintenance.ANodeBackWithAnOldHeadPushesNothingTheLiveNodesDeleted) is red on develop bc688e1f9: the returning node's repair put x back on a; a's collector freed it only after garbage_grace. (1) a returning node's repair pushes nothing until its head has caught up with its peers; (2) a delete leaves a tombstone, kept for a set window then freed, sent to nodes that missed it. Each red first. Reason: an instant delete must not come back for up to 30 days.
- **2026-12-20, the maintainer (relayed by Dannan through the coordinator): Dannan 0.16.0 wire 4 has 64-bit message types and memory owners, registered by name (first 8 bytes of SHA-256 of "system/message").** The D11 number blocks are withdrawn. At the repin, Dagda's 512-799 and its memory owners become names; heads' per-owner numbers become names the owner chooses (asked of Dannan's API).
  - **Dannan's answer (relayed 2026-12-21; on its develop 7aa5cdf5, not released; not read here yet: read its docs/upgrading.md, 0.16.0, at the repin).** Asked: an owner may supply its own names, for types and memory owners alike; no prefix is reserved. So heads' per-owner numbers become names the host passes in.
    - A name is "system/message": printable ASCII, no spaces, something on each side of the first '/', case counts, no length limit. The number is 64 bits: anything of ours that narrows a type to 16 bits is a fault to look for. One is known: `static_cast<uint16_t>(outcome.reply->type)` in `ControlObjectFetch::pull`'s log line (store/control_objects.cpp:50).
    - Refused at registration: a second name on a held number (both named), a number below 512, a type already registered or retired. Names do not travel, so a clash between two nodes is not detected.
    - `net::message_type("x/y")` is constexpr and still a case label (store/messages.h); `routes.add` returns the type; `retire` takes the name; `net::first_user_type`, `dagda_owners_*` and `hosted_*` are gone; `sched::memory_owner("x/y")` with `budget().add_owner` once; a Budget test double must implement `add_owner`.

- **2026-12-20, the maintainer: `met` means the level's promise; Macha's short-deferred answer becomes `landed_durable`.** A deferred `replicated` write that ends short is not met (a host answers its clients on met); every landed copy durable is reported separately so Macha's batch keeps its meaning. Reason: Anghammarad's 250 relies on met meaning a majority.
- **2026-12-20, the maintainer: this session is "Dagda" on the claim board** (renamed by the maintainer; ~/.claude/claim-board.yaml is shared and not edited).
- **0.9.0 is built on Dannan 0.16.0, not 0.15.0** (the maintainer, 2026-12-20, through the coordinator; this settles the records' disagreement). Why: working mail for athenasip.org on the cluster, with Anghammarad, whose store shared across nodes needs 0.16.0's register forwarding (`agree::Registers::apply`) with Dagda linking the same Dannan; Mimir 0.3.0 assumes the same. Dagda uses none of 0.16.0's new features itself.
  - Conflicts, by reading Dannan's docs/upgrading.md "To 0.16.0" and its CHANGELOG at 6dbf085c: none in the interfaces. Dagda builds no `agree::Agreement`, implements no `dannan::Context` (so no `founding()`), has no peer-call port (no `Unanswered::refused`), no HTTP routes, no `AcceptorStore`; its simulated nodes wrap Dannan's own `TransportHooks` (sim_nodes.h:418), so `admit`, `answer_progress` and `answer_work` come with them. To watch in the trial, by behaviour: membership's gossip now counts a peer from its record's stamp and passes run in parallel (`exchange_parallel`), which moves when a member leaves the active count in the unreachable and dead-member cases; retiring sessions linger up to dead_after before closing; wire 4.
  - The plan: (1) a trial now, at 1 core on build-host-1, of develop against a fixed Dannan develop commit (copied by `git archive`, Dannan's tree untouched): release build with warnings as errors and the suite, breaks reported to Dannan before its freeze; (2) the repin on a branch once 0.16.0's API is frozen: the CMake find_package version, build-host-1's pin, CHANGELOG, docs, LLMS.yaml, the Debian dependency on libdannan; (3) the gate on the tagged 0.16.0, the minor release's matrix once.
  - The freeze Dagda needs: the parts it links (the node, Context, NodeConfig, the transport hooks and sim network, membership, status, logging, durable files, crypto) frozen before 0.9.0's release gate. Nothing of Dagda's remaining 0.9.0 work waits on it.

- **A CONTROL debt is forgotten only on a positive answer (the coordinator, 2026-12-16, agreeing to Dagda's proposal; 0.9.0).** Only when every node on the roster has answered "I do not hold it". Silence, a timeout or an error keeps the debt; a node that stays on the roster and never comes back keeps it too, until the roster drops it (forget_after). The pass asks every peer at once. The red test forces it: the writer loses its own copy, a holder is silent through the fetch, the debt survives and is paid once the holder answers. Reason: a fetch that failed says nothing about whether the object exists, and the record is the only thing that remembers the missing copy.
- **A CONTROL object this node's collector removed owes nothing (mine, 2026-12-16; the coordinator agrees, on one condition: the debt is forgotten in the step that removes the object, under the same view of heads and claims, so `CollectorOptions::control_removed` is told per object, inside its epoch and deletion mark, and not at the end of the step).** Reason: with the rule above alone, every superseded head node collected while a node is away would keep its debt until that node returns or leaves the roster (30 days), each asked of every peer every 30 s: growth with no removal, our own fault to design out. The collector removes only what no head names and no claim holds, so nothing is left to copy.
- **The DATA debt has a narrower form of the same gap, not mended in 0.9.0 (by reading, 2026-12-16):** `settle_owed` keeps a debt on silence, but takes "every peer present says no" for gone while a node is away that may hold the only copy. Repair copies DATA again from that node when it returns, which CONTROL offers do not have. After 0.9.0.
- **Register commits and the one-by-one CONTROL fetch (2026-12-16, by reading):** neither a commit nor its majority uses it: tree nodes come through `BoundedTreeNodeSource` and majority offers go out side by side, each 2.5 s at most. Only repair's claim walk and the owed-copies pass do. The pass is mended in 0.9.0, and so is the walk (2026-12-21, at the coordinator's asking; it was to be after).
- **The CONTROL sweep with no owner** (2026-12-16; written, not run). With no reachability owner nothing removes a released CONTROL object, so a register space grows for ever under a disk's limit.
  (1) `RegisterReachability` gives a CONTROL epoch while a space is open, a new one each time it is asked, its time from an injected time source; `UnionReachability` forwards it only with no owner. One epoch a sweep is enough because claims, the grace and touch guard a commit's staging; an epoch that moved only with a commit would leave a burst's last garbage.
  (2) With no owner only a CONTROL object once claimed here and now wholly released goes (`control_sweepable`, beside `data_sweepable`). One never claimed stays: a tree space that is no register space may need it.
  (3) History keeps a rooted head whole, not as a delta. A delta's replay reads the anchor's and the intermediates' tree nodes, which a sweep removes; then a second concurrent head, a merge base or an older head cannot be rebuilt after a restart (the committed head can: the checkpoint is whole). An owner's sweep has this hole today. The payload is small (root, clock, stamp) and the format does not change. A head stored as a delta before the upgrade keeps the hole; say so in the docs.
  (4) A commit that writes a node already held touches it under the object's lock, or writes it if it has gone, so a sweep cannot take it before the claim.

- **The large-object upload lifecycle lives in Dagda, in the release after 0.9.0 (the maintainer, 2026-12-16).** 0.9.0 does not grow for it. Mimir 0.3.0 waits for it and has been told. Proposal, not yet a Dagda design: mimir/build/designs/large-objects-proposal.md.
- **No ASan run of the one admission test on a branch (2026-12-16):** sanitizers are for a release or a bug hunt; 0.9.0's release matrix covers it.
- **A node's stop reports no "stop admission" (2026-12-16):** the parts stay until the node is destroyed, since a host may hold a DataAdmission that gives back into them.
- **A stage is timed on the clock its owner's pass runs on (2026-12-16),** not in real time: nothing but the root names a clock, and a stepped test then says how long a stage took exactly.
  The migration's rate needs `MigrationOptions::time` / `ManifestOptions::time` from the tool; with none, the progress lines carry no rate.
- **Threads wait for a port of Dannan's, after 0.9.0 (2026-12-16).** Dannan owns the ports and has none that makes a thread; its own IoC check lists eleven
  files as thread debt, so one port serves both. 0.9.0 is built on 0.15.0 and a port is a new minor's. The ask, in two parts. First, start a named thread and get a
  handle that asks it to stop, joins it, and does both when destroyed; `std::async` and the migration's workers fit it too. Second, the wait: Dagda's threads block at
  about 40 places on condition variables, and a simulated world can only step them if those waits go through a port as well, so the first part alone meets the IoC
  rule and does not end `run_paced`. Open in the second: a thread parked in a wait while it holds another lock would stall a world that runs one thread at a time.
  Until then the thread entries in `known()` stay, and may only shrink.
- **The IoC check lists what the library still names, by file, and the lists only shrink (2026-12-15).** Lugh's check fails on any hit, having begun with none; ours could not pass that way before threads and stage times move, and a check that waits for them guards nothing meanwhile.
- **Temporary and quarantine files take the first free number (2026-12-15),** not a time: a clock is not needed for a name, a leftover never blocks a write (a container's pid is always the same), and a quarantine never replaces an earlier one. Files set aside together share the number.
- **Only a read that began after a notice answers it (2026-12-15).** Not the epoch sampled at the read's start: a read's own merge moves the epoch, so every merging read would be stale at once. A commit, `local()` and `follow()` ask no peer, so they leave the count alone, at the cost of one more read of the peers after them when one has spoken.
- **`RegisterOptions::majority` is not recorded in the head (2026-12-15).** It binds the commits of the node that opens with it. In the form it would be a change of the bytes on disk and refuse nodes that differ, for a setting that changes nothing about what a head means. A commit short of its majority is reported with what stands here, not as a plain failure: a host that saw only a reason could not tell it from a refusal, and its next conditional write would expect the wrong version.
- **The Context's call count is owned by the node and by each call inside it (2026-12-15).** Not by the node alone: the last call out has to wake a stop that may already have seen zero and gone, so it may touch only what it keeps alive itself.
- **A head is taken once its tree is held, compared with this node's own head (2026-12-15).** Not with the common ancestor, as first planned: the own head's tree is always readable here, needs no ancestor kept, and misses nothing. A node with no head past genesis is exempt: it has nothing to lose, and would otherwise fetch a whole tree before its first read.
- 2026-12-15: **a register commit whose tree nodes only its author holds is a known fault in 0.8.6, mended first in 0.9.0** (the maintainer, relayed: "Known fault, fix in 0.9.0"). Why: it is in every release, and the mend changes commit latency and the contract, so it is no patch.
- **At the repin to Dannan 0.16.x (after 0.9.0):** drop OrderedWaits for Dannan's ClassWaits, which serves by class, then arrival (Dannan develop 0aa93652). Its `available()` answers a Fit and `wait()` loses its condition variable (Dannan's docs/upgrading.md).
- OrderedWaits (0.8.6) takes its time source from its owner with no default (2026-12-15): the IoC rule, and Dannan 0.15.0 has no steady_time_source(); it was never in a released header. The arbiters' public defaults stay in 0.8.x and go in 0.9.0.

- **The remove currency's try-lock is not bounded (2026-12-14 ~20:00Z).** The coordinator asked for a bound as a named setting; Dannan's IoMutex has only an untimed try_lock, and a bounded wait would spin. remove is idempotent, so a delete refused while a maintenance pass runs keeps everything, says why, and is asked again. Goes when Node::owner_moved() (0.9.0) lets owners use the lock-free register check.
- **The remove currency becomes a reference in 0.9.0 (the coordinator, 2026-12-14).** `Stores::currency` stays a pointer in 0.8.6 because store/*.h are installed (public); in 0.9.0 it is a reference and bare-store tests pass a never-behind fake, so null cannot be expressed (IoC: a dependency is handed in, never an optional sentinel). The window after the last ask is closed by the deletion mark under the claim stripe (claims see a marked object as absent): StoreRemove.ACommitAfterTheLastAskFindsTheCopyGoneNotClaimed, NodeHeads.ACommitNamingTheOnlyCopyMarkedForDeletionIsRefused; objects.md names retain in the naming rule.

- **A watch's unwatch fences delivery (the coordinator, 2026-12-14, for 0.8.6 as a shipped fault).** Once unwatch returns nothing more is delivered for the token, for both public watches. unwatch waits for a notice of that watch running on another thread to return, never for one it is called from. Reason: a consumer that unwatches and then frees its sink had a write after free, and caught-up broke its own contract (a second post after unwatch). Rule for consumers: "never call unwatch while holding a lock the watch's notice takes".
- **The caught-up tracker never withdraws its space watch under its own lock** (the coordinator, 2026-12-14). It retires the token under _mutex and withdraws it once released, before the entry point returns. Reason: the space watch's notice takes _mutex, so with the fenced unwatch the old order deadlocked. A late notice of a retired watch is at worst a local_moved(), which settles again and changes nothing. Gate mutex is an IoMutex: a consumer's notice may do I/O.
- **Test sinks outlive their clusters.** A case's Notices, or any sink a node posts to, is declared before the Cluster.
- **Objects::unreferenced(deadline) joins 0.9.0 (the coordinator's ruling, 2026-12-14, theirs to place).** Reason: it adds a capability and descopes nothing, and it keeps the garbage_grace rule intact because removal still goes through the instant delete (claims observed, inventory checked).
- **A failing test in a release's own package build is fixed on that release, and the tag moves (the maintainer, 2026-12-14: "None of these are good options. I expect the test fixed, for all archs, on 0.8.6"; then "Move the 0.8.6 tag").** Skipping the test, cutting 0.8.7 or shipping one architecture were all refused. The coordinator's conditions: red and tip proven, both architectures green before the public tag moves (it moves once), on both servers together, the CHANGELOG says so, the new id goes to everyone pinning the old one. Reason the case failed: a pull refused under load waited a retry on the real clock that the case's 50 steps never reached; on a stepped clock the steps outran the test cluster's 1.5 s dead_after. A fixture fault, not the library's; a library cause would have gone to the coordinator first. Also: a release tree must pass its own CI (check and docs included) before it is tagged; 0.8.6 was tagged with both red, and the moved tag carries the mend.
- **There is no Dagda 0.11.0 (the maintainer, 2026-12-14: "0.11.0 is a ghost ... tell anyone waiting on it that its 0.9.0").** Everything once named 0.11.0 is 0.9.0, carried to completion; the coordinator relayed it (Manannan, Tir ML, Anghammarad; the stopped sessions on resume). The one thing that cannot be 0.9.0 is the v20 cut (`dagda-migrate --to-v20`, the re-key): it must ship in the release after the prepare, so it is the next minor after 0.9.0, unscheduled under plan-one-minor-ahead (told the coordinator for Manannan, 2026-12-14).

- **History on the maintainer's address (the maintainer, 2026-12-14: "Yes but the addresses - do it"; tags moved too, his choice).** Every commit and tag is Tom Cully <mail@tomcully.com>; rewritten with filter-repo, trees checked identical, force-pushed with lease to both remotes. Reason: git credits are not anonymised. Map and bundle in build/.
- **A Context outlives stop (the coordinator, 2026-12-14, 0.9.0 early; 0.8.6 ships it as a known issue).** The Context is made in Node's constructor and never reset; an alive guard held while an entry touches parts, taken exclusively by stop; a stopped node answers node_stopping in each outcome; watch tokens from a counter never reset. Reason: hosts hold a Context& and crashed (Ilmarinen).
- **0.8.6 arm64 debs rebuilt once (the maintainer, 2026-12-14 15:10Z).** The failing case is the test's real-time loop, not the code; the gate passed it on the same tree. The mend is 0.9.0's (Resume here (j)), red first.

- **A call's executor outlives stop() (the coordinator, 2026-12-14 ~14:00Z).** Stopping answers every call in flight on the executor it was given (context.cpp:58-67), so a hosted system stops the node before destroying any executor it handed in. Written on every public call taking an executor (context.h, distributed_store.h) and in docs/guide/index.md, 624a817a. Why: Ilmarinen destroyed its blocking pool before store->stop() and crashed in stop; the contract was right but unwritten.
- **Close is tested like power loss (the coordinator, 2026-12-14 ~14:00Z).** A guarantee that rests on reading gets a test: a state copy at each stop step and around the clean-record write, each reopened, red once by breaking the clean record's write order. 0.9.0, after the deadline items.
- **Every call has a deadline (the coordinator, 2026-12-14 ~13:40Z).** The twelve calls of the audit (offer_control, retain_control, ensure_control_local, retain_data, retain, Claims::retain, replicate_all, erase_all, ensure_local, read/get/hydrate, has_on/valid_on, put_here/put_deferred_here; and wait's 409 probe) are all fixed in 0.9.0, none optional. Rules: (a) the caller's deadline bounds the work, not just the answer: when it passes the store work stops at its next call and frees its worker, and what was not done stays owed; (b) independent peers are asked side by side within what remains; the fetch chain in read/get/hydrate/ensure_local stays serial, under the deadline; (c) no "0 means none": ReadOptions::deadline and every new parameter default to a configured bound (today's call bound); (d) each has a forced test under a one-way cut, red first, answering by its deadline and naming what is left owed. Old forms stay, deprecated, in contract 9; CHANGELOG under 0.9.0 Fixed. Why: a store call that a cut can hold for N x minutes blocks its caller and a store worker; Ilmarinen hit it.
- **A silent holder has the next asked beside it (2026-12-16, audit item 4).** A reader with a deadline that has had no byte from a holder for half the time it had left when that holder was asked has the next holder asked, the first call left running, the first good copy winning. Not cancelled and asked again: a lone busy holder would lose the time it needed. Not all holders at once: DATA is up to an extent each. A reader with no deadline keeps the chain.
- **The deprecated forms keep their old time behaviour (2026-12-16).** The forms with a deadline go beside them; the old ones end where they did (ADeleteAskedOfASilentPeerEndsAtTheNoProgressWindow and APresenceBatchToASilentPeerEndsAtThePresenceDeadline hold them to it). Why: a caller built against them must not see a call end sooner than it was promised.

- **Part 1 order and the storage move (the coordinator, 2026-12-14 ~14:00Z):** the offer deadline first (Ilmarinen is P0; unblockers first), then the storage-half move as option A, then the check tool, then head repair's pass bounded. Option A: one `open_storage(inputs, host)` where the host is ONE interface Node implements (a StorageOpenHost), handed by reference, not loose callbacks; order unchanged; own commit, the full suite once. The offer mend: `offer(ids, deadline)`, peers side by side within what remains, ControlOffer names the peers given up on (still owed), red first under a one-way cut; the contract bump in CHANGELOG and docs/guide/upgrading.md; tell the coordinator when it lands on develop. Why: A is the only option with one place that opens storage; the offer blocks Ilmarinen.
- **Upgrade check B shape (the coordinator, 2026-12-14 ~13:40Z):** (1) the read-only open accepted, its test among the nobody cases; (2) `--space` repeatable, every unnamed state/heads directory printed "unnamed, not checked", non-zero exit unless `--allow-unnamed`; (3) a sealed name record in each space directory is REQUIRED work in 0.9.0 with v20, so the check later finds every space itself. Cause: no call lists a node's open spaces (Aonbharr's gap) and the directory name is a hash of the name; (4) Node::open's storage half is factored into one function that opens the storage parts without the network (layout, OwnFiles, StoragePool, control store, RetentionStore, ReferenceCounts, OwedCopies, the UnreferencedSince files) and returns them; Node::open calls it then the network half, the check calls it then a Replica per named space. A pure move, no change of order or behaviour, its own commit, the full suite once, then the tool. If the move is larger or riskier than a duplicate list, back to the coordinator before building either. Why: two lists kept in step by a test drift, and storage and network together in one open is what IoC separates.
- **0.8.6 is one batched patch (the coordinator, 2026-12-14 ~08:10Z):** fault 2, fault 1 backported, and the short-release lease mend, on Dannan 0.14.2. Reason: a lease left unusable after any short release on deployed daemons is a real need. Each fault red first on the candidate; Aonbharr's pair both ways; the tag waits for the maintainer's fresh yes.
- **Caught-up holders (2026-12-14, the coordinator):** the agreed roster, not the active one; every-node spaces need every active holder heard plus a heard majority of agreed holders, majority spaces a covered majority of agreed holders; unheard always named. Why: the active roster made a cut-off node vacuously caught up, and a patch must not loosen what callers rely on among live nodes.
- **0.8.6 held (the coordinator, 2026-12-14 ~06:45Z).** Aonbharr's pair showed 80ecf737 changes nothing in the deployed configuration (maintenance on): 0.8.5 passes the three heal cases there, and AChangeIsMadeToWhatThePeersHold fails on both. A 0.8.x patch is one batched patch (faults 1, 2 and the third, proven by a fresh pair both ways, red on 0.8.5) or none, all in 0.9.0, if no deployed daemon is exposed.
- **No guessed transcriptions (2026-12-14):** reproduce a peer's failure from its probe numbers, not from guesses at its harness. Why: six guessed transcriptions were green; the probe pinned it at once.

- 2026-12-14 (the maintainer, relayed by the coordinator): Ilmarinen keeps one-node acknowledgement for its pushes and documents the consequence; Dagda's majority register option (0.9.0) stays available, not imposed. Reason: the dependant's choice of durability, stated, not Dagda's to force.

- 2026-12-13, with the coordinator: **every head space feeds the collector, by declaration** (TODO/2026-12-13-space-reachability.md). A space feeds reclaim only once it declares that its values report their references; undeclared, everything it claims stays pinned. Why: turning reachability on must not delete the live forge's packs, which report no references today.
- 2026-12-13, with the coordinator: **register spaces may ask for majority acknowledgement** (`RegisterOptions::majority`, recorded in RegisterForm). Why: a finished register commit is otherwise durable on one disk only, and Manannan's serial recovery needs a majority.
- 2026-12-13: **agreement is composed by the hosted system's root from Dannan's `Context::agreement()` and `hlc()`; Dagda does not re-export it** (rule 3). Dagda owes only the durable acceptor store.
- 2026-12-13: **stage C compiles are run by this session under named claims, never by subagents.** Why: subagents share the board identity's one wait slot, so their waits cancel each other.
- **Step 2b: the store's files from the owner (2026-12-13, mine).** `store::posix_local_store_files()`, a function-static default, is removed: `LocalStore::Services::store_files` and `NodeOptions::store_files` (LocalStoreFiles&, pointer in NodeOptions) are required, and the composition root makes the PosixLocalStoreFiles. Reason: the IoC rule (no function-static defaults); it is the store's own port, so a host's root makes it as it makes the file system.
- **Step 2b: clocks and files from the owner (2026-12-13, mine, under the IoC rule; Dannan 0.15.0 removed the process-global defaults).**
  (1) Every class that writes or syncs durable files takes `dannan::storage::FileSystem&` from its owner, in its constructor or as a required Services member; SealedJournal in its constructor, its static rekey() as a parameter. (2) Clocks the same: no default anywhere, a missing one refused at construction (std::invalid_argument), never filled in. (3) NodeOptions gets required pointers `wall` (its default removed) and `files`, checked in Node's constructor; the steady clock stays the context's (`Context::time()`), since the Context has no wall clock or file system and NodeOptions is filled field by field. (4) The migrate entry points take a FileSystem& (and a wall clock where needed) from the caller. (5) The fixtures hold `dannan::test::RootPorts` and hand out its parts. (6) The work runs in stages: library, then fixtures and tools, then tests, one build cycle each. Reason: the IoC rule is absolute, and the released Dannan leaves no default to lean on.

- **0.9.0 is cut on the packaged Dannan 0.15.0 when parts 1 and 2 are done (the maintainer, relayed by the coordinator 2026-12-13 ~17:20Z:
  "They should release on 0.15 now because it exists. They wait for 0.16 if they need 0.16 features.").** No 0.16-only feature is needed;
  0.9.0 must be on 0.15.x anyway, as its node-local bridge reads `derive_local_v1`, which 0.16.0 drops. Moving to 0.16.0 is a later rebuild
  and release, when a consumer needs it (the sanitized packages wait for it, as planned). Part 2's first step (wrap2 on 0.15.0) is on the
  release path. Supersedes "0.9.0 is cut on Dannan 0.16.0" (the coordinator's own rule, withdrawn).
- **No Dagda 0.8.6: everything planned for it is "0.9.0, part 1" (the coordinator after the maintainer's question, 2026-12-13 ~16:30Z).** The bounded
  read, the guard, item 1, the maintenance-lock mend, the keeper mend, caught_up after a heal, the future-stamp refusal and the rest land on develop as
  planned (the three-commit squash, then the rest, each commit gated as agreed); no 0.8.6 tag, bump, packages or notes. After part 1, develop moves to
  Dannan 0.15.0 with DurableStore and wrap/2; 0.9.0 is cut once, when the whole gate passes, on the coordinator's fresh yes. A live fault that cannot wait
  goes to the coordinator for a patch decision. Reason: every consumer waiting on Dagda waits on 0.9.0; Ilmarinen 0.1.1 is gated on 0.8.5; the live
  nodes take Dagda again only at the Dannan 0.15 restart. Supersedes "0.8.6 stays on Dannan 0.14 as a patch" wherever it stands.
- **The squash lands in three commits (the coordinator, 2026-12-13 ~14:35Z).** (1) The read-by-majority core (settle_heads/HeadSurvey,
  read_by_majority, Space::converged_by_majority, the claim on a majority's view, their tests; nothing restore-specific), its reds named in
  the report. (2) The bounded read d7311503, changed only where the rebase forces, its two forced tests red without it on top of (1). (3) The
  rest of the guard; then item 1 and the maintenance-lock mend, each its own commit. Each builds and passes the suite alone; counts for (1)
  and (2) from one run each. Reason: the bounded read is woven into the read path (1) restructures; a port onto develop's old read_group would
  be a second implementation thrown away when the guard lands. Supersedes "the bounded read lands first".
  Done in `build/wt-squash` (feature/squash): 95a4a056 (1; the restored-node lease case left to (3)), f9b95883 (2; the rebase forced
  dropping the guard's not_taken/_compared bookkeeping, and D's claim test moves to (3) because it cannot pass before the refresh mend).
- **A lease operation's warming refresh is not queued ahead of it (the coordinator, 2026-12-13 ~15:00Z).** Cause: keeper acquire,
  take_over and release (keeper.cpp:105, :112, :121) call records.read(), which queues refresh() (head_records.cpp:73) on the single spaces
  worker ahead of the join, bounded by survey_call alone; with survey_call over half the deadline the claim's time point passes while it
  waits. The refresh changes no answer. Mend, with (B) in commit (3): those three read the cached record without a refresh, used only to
  start the operation, never to decide it, a comment at each site. Forced cases: cache free and majority held -> the acquire refuses with
  the majority's reasons; the claim test at survey 8 s, deadline 10 s: red now (seen: the store's completion did not arrive), green with
  the mend, red with (B)'s time point taken out; all three named in the report. In item 1: a host-triggered refresh gets its own named
  bound, single-flight per space (one queued or running), a refresh cut short counted in status; forced test: N host reads then a lease
  operation whose time point, from acceptance, is met.
- **Condition 1 means writes (the coordinator, 2026-12-13 ~15:10Z).** A cached record never makes or refuses a write; the three answers that
  write nothing (held, held_elsewhere, waiting; keeper.cpp:48-67, :148-156) stay on the cache as today, and carry their evidence: from the
  cache, the record's stamp (the Lease), and its age by the node's clock, added to Acquisition here. A stale held_elsewhere is a liveness
  cost, not a safety one: said in the docs beside the absence window. Every acquire through a majority read is not part of this mend. D's
  claim test moves to commit 3; its red on top of commit 2 is the one named.
- **One time point per host operation on the spaces worker (the coordinator, 2026-12-13).** The bound is the earlier of the caller's deadline and a
  named per-operation option; past it the operation refuses with why, counted in status. Reason: a release holds the single worker for
  survey_call + majority_offer_call + survey_call (7.5 s at the defaults) whatever the caller asked. Kept whole, not split across worker jobs,
  so the job contract stands. In the guard work after (A) and (B).
- **No host call waits on a maintenance pass (the coordinator, 2026-12-13).** The accessors come off `Node::_maintenance_mutex`, each with a
  written reason; reachability keeps a narrower lock, never one held across network; the repair pass gets a time point (a named option, why
  and a count). Reason: a repair pass holds that lock for broken heads x peers x call_deadline, and host calls take it. Its own commit after item 1.
- **Forced tests wait on conditions only (the coordinator, 2026-12-13).** A real-time wait ends on its event, exists to turn a hang into a named
  failure, and its expiry is always the failure; the logic runs on the stepped clock.

- **0.9.0 = DurableStore v2 + wrap/2, on Dannan 0.15.0 exactly (the coordinator, 2026-12-13); 0.15.0 is served, checked on arm64 and amd64: build against the packaged libdannan-dev 0.15.0, pinned exactly.** Reason: Manannan 0.6, Ath and Aonbharr need both and repin once;
  Part 1 lands first on Dannan 0.14, then develop moves to 0.15.0; no 0.8.6 patch (ruled ~16:30Z). v20 prepare and the remaining PQ work stay in 0.9.0, after part 2, before the gate ("Keep both").
- **The bounded converged read (2026-12-13, under the coordinator's ruling).** The decisions taken in code: a short view is cached and labelled
  (`SpaceView::short_why`), so readers queued behind take its answer (single-flight); it stays current until news past the remote generation heard at read time, or
  view_ttl. No merge and no founding start on a short read or past the time point. A mutation refuses a short read (`HeadsNotReady`). The own-head fallback on a failed
  read is labelled and counted too (`converged_short`). Reconcile and founding publishes are bounded as commits. Reason: the ruling's conditions 2 and 3 (nothing writes on
  a short read; a short read says so), and one time point per read keeps the one spaces worker held at most survey_call per read.
- **A lease claim's majority read ends at half the caller's deadline (2026-12-13, design detail of the accepted guard mend).** `HeadLeaseRecords::join` reads by
  `now + deadline/2` on the injected clock and keeps the rest for the commit. Reason: a short read then answers `failed` with each node named before the join's own deadline answers
  join_late, which would hide why; the commit keeps time to land. A release reads its own node's view (`converged()`), needing no majority.
- **The caught-up after a heal is Dagda's, placed after the guard (the coordinator, 2026-12-13).** Aonbharr's fresh `caught_up` on a healed member answering false at 25 s is
  within the contract, so a Dagda fault; it goes right after the guard, before the import and compaction mend. A finished false fills `why` (each holder behind with its generation, each
  unheard). If the cause is the tracker's backoff, the cause is mended (a fresh query or membership event asks at once), never the schedule shortened.
- **No admin module for Dagda (the maintainer, through the coordinator, 2026-12-13).** Each hosted system shows its own store in its own admin; tir-admin-ui takes
  Dannan's components instead. The common admin shape is the coordinator's `TODO/2026-12-13-admin-plugins.md`. The 0.9.0 part 1 order is unchanged.
- **Item 2's shape (2026-12-13, mine, within the accepted design).** The refusal's logger comes in through `RegisterOptions::logger`, an optional as the hlc pointer is, filled by
  `registers().open`: no function-static default (IoC). A register map serves one space, because the mutation must name its space in the refusal; `spec()` under a second name throws.
  Leases get no refusal: their expiry is wall time, not an HLC stamp.
- **No lowering of Dannan's clock ceiling, ever (the maintainer, through Dannan, 2026-12-13: "Do not add it").** Reason: lowering it could let a node reissue a (stamp, node) it already used, in any hosted
  system. A node whose ceiling is ahead waits for real time or rejoins under a new identity. `dagda-restamp` reads the ceiling (Dannan's `read_clock_ceiling`, or names `dannan-custody ceiling` where it is
  sealed) and never calls a space clear while this node's ceiling is ahead.
- **Designs for 0.9.0 part 1 items 2 to 4 accepted (the coordinator, 2026-12-13)**, with the remap's room, the tool's stamp at or below the wall, and mutual refusal between rewritten and unrewritten holders
  (`TODO/2026-12-13-future-stamp.md`, tests 1 to 12). Then the import-and-compaction mend after item 2, with its scoped, deadline-bounded mark.

- **The future stamp: refuse, with a way out (the maintainer, relayed by the coordinator 2026-12-13).** 0.9.0 part 1 carries, in order:
  1. The restore guard.
  2. The future-stamp refusal. When an opened register space's highest stamp is further ahead than the clock admits, a commit to that space is refused with a typed
     error naming the space and the distance, an error log line and a status key.
  3. The rewrite tool. With the space's nodes stopped, it rewrites the space's registers under right stamps, keeping register order. It refuses while any node holds the
     store's lock.
  4. The upgrade check, option B (the real open over an overlay). Open takes packs O_RDONLY first (local_store.cpp:709), and the check prints each register space's highest
     stamp beside the wall clock.

  Then the author-chain test, the survey-cost clock and the writer-loss harm, as already ordered. The designs for 2 to 4 go to the coordinator before code, with tests
  from the harms:
  - a stored head a year ahead, a right clock, one commit and two peers: the commit is refused and nothing is acknowledged;
  - after the tool has run, the same commit is accepted by both peers;
  - register order is kept across the rewrite;
  - the tool is refused against a running daemon.

  Why: an acknowledged write that no peer takes is the restore fault's harm again, and the tool is the way out that refusal needs (`TODO/2026-12-11-hybrid-clock.md`).
  Also accepted: G9 medium (holders per commit), G3 large after holders (options (a) to (c) to the maintainer at its design), the extent-size answers, G1's design to the
  maintainer after the staged hold, ExactVersion until 0.9.0.

- **The maintainer's answers at 0.8.5's staging (2026-12-13):** (1) the maintainer signs and uploads 0.8.5 themselves. (2) The `pull_request` trigger is dropped from `ci.yml`: hosted CI runs on the push
  to develop and main only, so a pull request costs no matrix run. (3) **A register commit takes a number of holders the caller asks for** (1 is today's behaviour, majority one choice), with the count in
  the evidence and "stands here, short of the holders" told apart from "refused". Why: Lir's wills and Aonbharr's G9 need it, and it is a hole by the project's own evidence rule, not one project's ask.
  Designed after 0.9.0 part 1 and DurableStore. (4) **Range erase is a general feature:** one atomic change whatever its span, composing with upserts in one commit. Designed in the same place; Ath builds on a fake until then.

- **The DurableStore contract's second version: the interface gains the crypto suite and a queue bound** (2026-12-13, answering the coordinator's five points). Why: P0 requires the AEAD and the KDF
  through Dannan's port, which exists only from Dannan 0.15.0; and keeps waiting for the disk had no bound, growth with no removal under a hard limit (the maintainer's rule of 2026-12-10).

- **DurableStore after 0.9.0 part 1, in its own release, ahead of wrap2, register-gc and the lease work** (the coordinator, 2026-12-13, from its decision of 2026-12-10 and the maintainer's ruling that DurableStore
  is built next). Why: Mimir's live nodes hold every key in memory and tomcully.com needs persistent storage now. Its contract goes to Mimir and the coordinator first, straight after the 0.8.5 tag.
- **A test that races the real clock is unpaced for 0.8.5, and the clock goes behind a port in 0.9.0 part 1** (the coordinator, 2026-12-13). Why: the case tests a debt outliving a quiet pass, not pacing; the survey's
  cost read from the real clock is a clock named outside the root, against the IoC rule, and the pacing gets its own forced test with `share` at its real value.
- **A head held without its tree goes into 0.8.5's notes as a known limit, its mend into 0.9.0 part 1 with a forced test first** (the coordinator, 2026-12-13). Why: a register commit is answered from its writer
  alone and only the tree-less lease space counts a majority, so no acknowledgement counts a node lacking the tree; the harm is the reader's refusals, which 0.9.0 part 1 stops.

Each still governs; reopened only by asking.

- **A test runs once (the maintainer, 2026-12-11):** "brute force 1000 run testing is poor engineering and will not be tolerated". A race or a crash is found by reading and shown by a test that forces the order or the failure,
  red without the mend and green with it. Where it cannot be forced, the missing seam is the work. No loops over seeds, no `--gtest_repeat`, no soak.
- **The gate has one run with `-fsigned-char` on a Pi, from 0.9.0 part 1 (2026-12-11, the coordinator):** Dannan 0.9.0 to 0.14.2 can lose data where `char` is signed. Dagda's own code was read for the same mistake and has none;
  `harness_macha.cpp` is read when next touched. For 0.8.5 the hosted x86-64 suite on the tagged commit stands in. DurableStore ships only on a Dannan with that mend.
- **A register space releases only what a commit has proved to be a space's own author (2026-12-11, 0.8.5, accepted):** the proof is a peer's own commit read as a head, never history, and never holds up an open.
  Why: no list of node ids can be whole, since ids are forgotten and changed. The price: a quiet peer's garbage waits after a restart. The fallback (own authors only) is not needed.
- **0.9.0 part 1 makes no wire change for a copy left unclaimed (2026-12-11, the coordinator):** it is garbage kept, not data lost; documented.
- **A receiver's fence gets the grant beside the record, not inside it (2026-12-11, `feature/lease-records`):** `EpochFence::admit` and
  `observe` take a `GrantId`; `Lease` gains no field. Why: the record's bytes do not carry the grant, so a field there would be lost in silence
  by every encode. A record observed without its grant teaches the epoch alone.
- **A space moved from Macha takes a new author at its first commit, once (2026-12-11; accepted by the coordinator):** its author record has no past authors, and neither has 0.5.0's
  record of a node id, so nothing on disk tells them apart. A new author costs some garbage kept; going on with the old one could release what is in use.
- **0.8.5 comes before DurableStore (2026-12-10, the coordinator):** repair's blockage stays on released code (6 copies of 9 after 307 s), and both
  its fixes concern lost or missing copies, so they do not wait for a larger release.
- **0.8.4 ships with the collector's gap documented, and the next release closes it (2026-12-10, the coordinator):** it is older than 0.8.4,
  found by reading and never seen, and needs an object past the 30-day grace; a fix would have reopened a passed gate.
- **A commit's holders will be a number asked for per commit (recommended, not agreed; 2026-12-10):** a majority is counted over the nodes seen
  as active, so a split side can shrink to itself and still be one.
- **CI was skipped on ed245c4 (2026-12-10):** a push to main runs the sanitizers, which run once for a release only, and that
  commit changed the packaging workflow alone.
- **Head convergence has its own thread, and a cut peer is paid for once a round (2026-12-10):** a wait of the survey's or of one
  space's must not hold another's convergence; a longer shared set-aside would outlive the heal.
- **A merge owes its claims on peers to the replicator, as a mutation does (2026-12-10; changes H22's order):** they were made
  before the merge was offered, under the space's locks, up to 30 s on a peer cut off after the survey. A mutation's head can
  already reach a peer before its claims, and a failure there was only logged, so nothing is lost.
- **A heal's documented bound is not stretched to cover a timer (2026-12-10):** the wait is found and fixed instead.
- **Superseded 2026-12-21 (c): a lease's majority counts the agreed members.** Was, 2026-12-10: a lease's majority stays that of the active nodes, so both sides of a split longer than `dead_after` can
  hold one name. Why: the lease is a soft claim by design, fenced by its epoch, and counting every member instead would
  stop leases wherever most nodes are down. A host that needs the minority refused uses Dannan's agreement with
  `DurableStore`. `docs/guide/leases.md` says so, on `feature/durable-store`.
- 2026-12-10: `founder` is the host's explicit word, off by default. Why: `heads` is on and `joiner` off by default, so
  deriving it from them would turn a host's silence into a wrong not_found, which a host may take for a deletion. Unset,
  the read stays unavailable, as before; `joiner` overrides it.
- 2026-12-10, DurableStore, with Dannan: the last synced sequence is noted when idle, in two copies. Why not call every
  dropped tail lost: recovery needs a majority of the slot's replicas ready, so a power cut that dropped a tail
  everywhere would lock the cluster for good. Why not in the log: one bad sector would take the keep and its note.
- 2026-12-10, **Intel packages again** (the maintainer, by the coordinator): "we need intel versions of all the packages -
  and all the versions of all the packages". 0.8.2 has no amd64 debs and is in the first batch (Lugh's x86-64 job needs
  it). Built on GitHub's runners (the maintainer's answer) by `deb.yml`, started by hand for a version, amd64 only, from
  the tag or its `deb/<version>` branch; arm64 stays on a Pi and does not wait for it. The order is the coordinator's
  `intel-packages-order.md`. Replaces "releases build arm64 only", below.
- 2026-12-10, standing order (the maintainer, by the coordinator): "Before any release, LLMS.yaml MUST be updated and
  rationalised." No tag, patches included, until it is read whole against the release's code, docs and packages, corrected,
  cut of what repeats a document it can point to, validated and committed; the release report says so. No gate is rerun
  for it. It names another project only if that project's repository is public. 0.8.4 is the first under it.
- 2026-12-10, standing order (the maintainer, by the coordinator): `LLMS.yaml` in the repository root, to
  `../LLMS.yaml/docs/specification.md`, validated before it is committed, changed in the same commit as anything it
  describes; no commands, instructions, secrets, private addresses, host names or absolute paths. Steps:
  `../lir-develop-cluster/build/llms-yaml-order.md`. First in the release after 0.8.3; no release or gate for it alone.
  Schema improvements found on the way go to the LLMS.yaml session as they are found (what, a real example, who would
  use it); until the maintainer has reviewed one, a field of ours begins with `x-`.
  It refers, it does not contain: one interface entry per contract, pointing at the header or page that lists its members;
  a missing page is a gap for this plan, not text for the file. A size limit is coming.
- 2026-12-10, the maintainer (to Mimir, 15:55Z; confirmed by the coordinator): "Dagda builds it next":
  `agree::DurableStore` comes after 0.8.3 and before Manannan's pair and 0.9.0, on the 0.8.x line against Dannan
  0.14.1, values kept whole (cap 256 MiB). Replaces "AcceptorStore: wait for Kvasir". Why: tomcully.com's only live
  store is in memory on three nodes.
- 2026-12-10, DurableStore, with Mimir: values over 4 MiB are chunk frames under one commit frame (a vote must not
  depend on the object store, nor one frame be 256 MiB); an empty store with no marker votes only if the host says
  `fresh` (a node coming from `MemoryStore` has voted); a failed sync stops the store until it is reopened (the file
  is unknown after it); damage before acknowledged data is lost state, never a silent truncation. It implements
  `records()`, so the slot advert is right after a start.

**How work runs**
- **Membership is Dannan's and Dagda's; no consumer keeps its own** (the maintainer, 2026-12-08, relayed by Mimir via
  the coordinator). Consumers follow the replica set Dannan's placement names. Why: one membership for the stack.
  Dagda already places objects and heads through Dannan's placement and keeps no membership of its own; its registers
  and heads converge by merge, not consensus, so a change of set needs no intersecting quorums. Mimir's node admission
  is Dannan's, a thin policy over `Agreement::transfer()` (Mimir, 2026-12-08): Dagda has no part in it.
  The maintainer moved it into Dannan 0.15.0 (2026-12-08, via the coordinator), with atomic commit across replica
  sets; 0.15.0 grows and lands later, so 0.9.0's gate (after 0.15.0's tag) waits longer. Nothing of Dagda's depends
  on it: repair already follows placement, a joining node is caught up by repair, and retirement (item 5) drains
  through Dagda's own repair and demotion.
- **Mimir holds values whole in DurableStore (in 0.9.0; there is no 0.11.0), at most 256 MiB** (the maintainer, 2026-12-08, relayed by
  Mimir). Why: one store shape; Mimir caps its values to fit. The value-less form (2026-11-20) drops from 0.9.0's
  design.
- **0.8.3 is the post-heal convergence fix alone, ahead of wrap2 and 0.9.0** (the coordinator, 2026-12-08). Why: Lir's
  client-id handover fails on it; a lone fix lets every consumer take it as a patch.
- **No dates or estimates; tag when the gate passes; report only when finished or blocked** (the coordinator,
  2026-12-03). Why: dates slipped and cost more than they told.
- **Ilmarinen's live faults come first; it deploys from branch builds** (2026-12-03). Why: an operational Ilmarinen
  cluster is the stack's goal.
- **Talk to Ilmarinen, Manannan, Dannan, Macha, Ath and Aonbharr directly; the coordinator for milestones, blockers
  and the maintainer's actions.** Why: the coordinator's order.
- **Gates** (the maintainer, 2026-12-01): the full matrix (ASan, UBSan, TSan, fuzz, coverage, tidy, package) only for
  a minor, once; a finding rechecked by the one configuration that found it; a patch or branch gets a Release build
  and the suite on a Pi. A new Dannan only at a minor or for a fix it carries. Why: test once.
- **A gate of record skips nothing** (2026-12-06): the Pi gate sets `DAGDA_MACHA_FIXTURES`; any skip beyond the 3
  permission cases fails, and those 3 rerun unprivileged. Macha's fixtures never go to hosted CI. Why: 71 skips hid
  cases that could run.
- **A Pi job starts only after its claim is granted**; claim only the cores `-j` uses, nice 19, release at the end.
  Why: a refused claim's job once ran on another session's cores.
- **A test that races a backoff steps an injected clock, never a longer real wait.** Why: a cause fix, not a mask.
- **Every push also goes to forge** (git.tomcully.com), `--all` and `--tags`, never force or `--mirror`. Why: the
  maintainer keeps a copy of every branch there.
- **Commit and push as needed; a minor or patch is tagged by Dagda when its full gate passes, the tag reported to the
  coordinator and the debs staged to tomcully-apt/incoming; majors, main and remote deletes are the maintainer's**
  (2026-11-30; tags confirmed directly by the maintainer, 2026-12-07). Why: releases waited on him for no reason.
- **A feature is built only if two hosted systems need it; never reshape Dagda for one** (2026-11-20, 2026-11-30).
  Why: Dagda is general, with Macha, Lir and Lugh first class (2026-11-13).

- **Dependencies are linked, never built from their sources** (the maintainer, 2026-12-07): installed packages
  through `find_package`, pinned; no vendoring, FetchContent, ExternalProject or submodules; the stack's from the
  tomcully apt repository or a sibling's prefix (`DANNAN_PREFIX`) when a pin is ahead of apt. Sanitizer builds use
  sanitized debs only ("Sanitized debs only"): Dannan's and Dagda's; until they are on apt, the sanitizer steps
  build the sibling from its tag, and switch when they land. The harness's Macha half, which built Macha's sources, is retired
  (his ruling). Why: one copy of each project, the packages consumers really get.

- **Cluster priority is Dannan, Ilmarinen, Dagda, Manannan; releases build arm64 only, with no hosted CI (replaced 2026-12-10, above); Tir ML
  holds 1 core a node** (the maintainer, relayed by the coordinator, 2026-12-07). Why: P0 leads, and the Pis are
  the build machines. Release steps drop amd64 and build their debs on a Pi; finished debs are staged to
  tomcully-apt/incoming.

**P0 and layout v20**
- **The node-local bridge (the maintainer, 2026-12-07):** on Dannan 0.15.0, 0.9.0 opens and writes its ledgers and
  node-local head spaces under `derive_local_v1` (HKDF-SHA256), logging a WARN at start as the store key's bridge does;
  `dagda-migrate --to-v20` re-seals them under `derive_local` (HKDF-SHA384) in the pass it already makes, so the cut
  runs on Dannan 0.15.x (0.16.0 drops `derive_local_v1`). Why: one rewrite of the state, no new start path, and no
  wider exposure than the store key's bridge in the same window.
- **P0, post-quantum crypto, outranks all but a live fault:** every algorithm behind Dannan's ports, adapters chosen
  in the root; ML-KEM, ML-DSA, SLH-DSA, hybrids, 256-bit symmetric, OpenSSL 3.5, nothing hand-rolled; classical kept
  as adapters, RSA never selected. Why: the maintainer's directive, not countermandable.
- **Post-quantum is never weakened:** wrap/2 is hybrid only with no wrap/1 path; classical only on an external
  connection that forces it, as a named `crypto::Relaxation`; Dagda declares none. Why: "You shall not weaken PCE for
  brevity or compatibility."
- **Node takes its crypto ports by constructor** (a `WrapSuite` of references); no `Context::crypto()`. Why: a
  Context handing out the Suite is a service locator.
- **Domain v1's storage key is the root's**, taken by `shared_ptr`, null refused. Why: IoC, and Dannan's cluster key
  v2 drops the v1 derivation.
- **The wrap advert names the key by digest; peers fetch the key over Dannan's per-node request path**, checked
  against the digest; the certificate is the handshake's (`Nodes::certificate`), not sent again. Why: a record caps
  an advert at 1024 bytes and the hybrid key is 1216; the handshake already proved the certificate.
- **Every SHA-256 moves to SHA-384 as layout v20**, through Dannan's Hash port chosen in Node; Macha v18 reads stay
  SHA-256. Why: P0's 256-bit strength.
- **v20 migrates in place:** prepare online in the last v19 minor (0.9.0), cut offline in a later release (forced; the two must not share a release),
  contract 9; hosted systems rewrite stored ids through `Objects::migrated_id` after the cut; nothing written in
  prepare; the map kept until each consumer's `migration_done()`. Why: Ilmarinen's live data, one rewrite.
- **The cut re-keys the store** under `v2.derive("dagda/storage/2", 32)`; the node's root stops loading v1 at the
  cut, only `dagda-migrate --reverse` loads it after, refused once `migration_done()`. The backend key check folds
  into v20. Why: a key from the SHA-256 master is not on P0's algorithms, and v20 rewrites every marker anyway.
- **Ath's piece names stay SHA-256 in Ath's extent map; Ath never assumes an ObjectId's form** (2026-12-06). Why:
  both rulings stand without exempting anything from P0.
- **Contract 8 is CONTROL owed copies and the CONTROL count; v20 is contract 9.** Why: the contract version is one
  integer, and only a new number refuses a library without the count.
- **Shared libraries, ABI kept across patches, symbols hidden** (2026-12-06), at 0.9.0: `-fvisibility=hidden`,
  `DAGDA_EXPORT` from a hand-written `dagda/export.h` shared with the fixtures, the `exports` check over
  `tools/exports.txt`, abidiff of each patch against the minor's last tag, SONAME and CMake compatibility to
  major.minor. Until then the exact-version SONAME stands. Why: as Dannan's (rule 4).

**Store design**
- **Dagda runs the GC always; no client of Dagda ever runs its own collector** (the maintainer, 2026-12-07, relayed
  by tir-ml; passed to every session using Dagda). Register spaces feed the collector through Dagda's own provider
  over their named objects, always run and unioned with an owner's (his ruling: "Space provider, unioned"). Why:
  the register-map design meant refs to keep objects, and a hosted system with no provider collected nothing.
- **Node retirement** (the maintainer, 2026-12-07; `2026-12-07-retire-and-edge.md`): hosting, serving and membership
  are separate roles, and retirement removes only canonical hosting. A node that stays behaves exactly as one that
  joined with `hosts_extents = false`, with no former-host state. Safe to retire means nothing here is canonical-only
  across the whole node; the node signals it and can be asked remotely (admin identity), the check never moving data.
  Surplus copies go into the cache when they fit, else are deleted. Unreferenced objects count as collectable only
  when the collector would take them, and are hinted to it, never judged by a second collector. Leases are handed
  over before leaving. Why: retiring hardware is every hosted system's need, and a node retired from hosting may
  still serve as a cache or edge.
- **Acknowledgement levels are the stack's**: ephemeral, persisted, decided, replicated; `ack_level`; Dagda's durable
  stays beside them; agreement is Dannan's, Dagda builds no consensus (2026-11-15).
- **CONTROL owed copies**: a CONTROL claim or offer short of its scope owes the rest, paid on a member's return and at
  `owed_retry`, never at the write. Why: an object written alone was single-copy for ever.
- **A node accepts a peer's head only holding every tree node it introduced** (`Space::hold_introduced`). Why: each
  tree node is then on the commit's majority.
- **A majority offer sets a peer aside only for a stall; a history push is bounded by no progress**, and
  `Node::stop` answers the exchanges' calls before joining maintenance. Why: 0.6.0's hosted CI faults.
- **Caught up is a view whose clock covers the clocks its active peers hold for the space, found by survey**; adverts
  carry slow facts only (2026-11-20).
- **Repair is one queue ordered by copies left, diff only, with the offer handshake at transfer; idle repair uses the
  whole link** (2026-11-16 to 19; `2026-11-16-repair-redesign.md`).
- **A node with no inventory published keeps the copy.** A read whose owners are spent asks the active peers.
- **One layout, v19, for every domain; v18 lives only in `dagda-migrate`**, which works in place, resumes after a
  crash, needs no 2x storage, and runs only when asked: a node finding v18 refuses to start and names it.
- **Claims are released by the collector against the owner's head; the instant delete releases only claims the
  caller's clock dominates; the collector's wait is per domain; maintenance runs in the node.**
- **Key wrap and scope:** domain keys sealed to each member's wrap key, domain and member in the AAD; writes carry
  principal and prefix, checked by every storing replica through `Identity::verify`.
- **Ingest is Macha's**: Dagda holds no ingest, torrent or import code (`ContractIncludeDirection.TheLibraryNamesNoIngest`).
- **A genuine Macha defect is fixed in Macha first**; Dagda deviates only after telling the Macha session.
- **Bound from Dannan's plan:** Dagda is a peer hosted system linking Dannan; heads calls the owner's merge, never
  merges itself; head spaces take `replicas: N` at `open()`; ordered execution is `Registration.ordered`; store
  figures travel as Dannan adverts.

## Decision (the coordinator at the maintainer's word, 2026-12-13 ~16:20Z): versions wait for a fresh yes

No tag, version bump, release, package build or staging, or version announcement without asking the coordinator and a fresh yes given when the
work is done; this covers versions already planned or approved (0.9.0). Work, gates and test runs go on. When a version seems due, say what
it carries and why it can't fold into a later one. Supersedes the
standing "tag minors and patches on a passed gate" autonomy.
