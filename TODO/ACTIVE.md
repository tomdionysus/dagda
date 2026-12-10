# Dagda - Active Work

Last updated: 2026-12-10 21:45Z. In hand: the slow heal's fix (built and run; one of its tests was wrong, corrected, running again), then 0.8.4's gate. (The maintainer: complete the
TODO autonomously, flag him for the apt upload.) `COMPLETED.md` is the record; `README.md` says what each dated design file is and its state.

The maintainer's order (2026-12-07, by the coordinator): every hosted system gets up to date on Dannan and Dagda;
nothing outside the 0.8.1-to-0.11.0 line starts. Dagda: 0.8.2 (the repin target), then wrap2, then 0.9.0 and 0.10.0.

## Resume here

**Done, awaiting the maintainer:** 0.8.2 (tag at 9b6a42c) is staged in tomcully-apt/incoming/dagda/0.8.2/ for arm64 and
amd64, for his signed upload. Every consumer is told of arm64, the coordinator of both; Aonbharr, Kvasir, Manannan 0.5.2 and
Lugh's x86-64 job wait for apt. A packaging fix goes on a `deb/0.8.2` branch; the tag does not move.

**The order (the coordinator, 2026-12-10):** 0.8.4; DurableStore's merge and its own release, on Dannan 0.14.x (Mimir's
live nodes hold every key in memory and Dannan 0.15.0 restarts all three at once, so their keys go to disk first); the
lease records and the head clock together; Manannan's pair; 0.9.0. Ath's lone-node read ships with DurableStore, or
alone if that is held up. If 0.8.4's fix changes product code, its gate is check, release, clang and TSan, and Lir's
heal test 10 times on the new commit; if only fixture and tests, the gate already set.

**0. First: state that only grows (the maintainer, 2026-12-10).** "unbounded growth with a hard limit is just, stupid ... I
expect you to not make mistakes like this, identify them if you have, and fix them", and never make another project change
its code for a fault of ours. The case: a lease record is never dropped and the table holds 65,536 for the whole cluster
(`lease/lease_table.h:56`). The audit of 2026-11-29 (A2) had it and only proposed a higher limit: wrong, a higher limit
still fills. Lir is told not to design round it.
Steps: (a) a failing test of a full table, and of release then re-acquire never reusing an epoch; (b) the design and fix,
with no change to the lease calls; (c) the same two questions (what removes a record, what happens when it is full) asked of
everything Dagda stores or merges, each fault fixed here.
The audit is finished: `agree/`, `store/`, `node.cpp` and the rest bound one message, one value or the disk, or are swept.
`lease::EpochFence` is in memory and forgets the least recent name at its bound. Two faults, in this order:
1. **Lease records: urgent.** They grow with every name ever used. Proven on build node C (2026-12-10, Release, Dannan 0.14.1; 6 of
   the 8 lease tests pass, the two new ones fail as designed): a released lease stays for good and comes back on a fold, and
   folding two tables each under the limit throws `too many claimed collection records`. Lugh's plan has a lease per user
   for TOTP (no code yet): the fix must serve names without end, with no change asked of Lugh. Only Ilmarinen and Manannan
   call leases today. **The coordinator's review of the design (2026-12-10):** the approach is accepted; the fold, the commit rules and the
tests may be written; the stored form is not merged until these are settled. (1) A node that is behind reuses an epoch.
**Answered, second form (2026-12-10):** the coordinator
refused a wall clock in the epoch (not exact, unbounded, past 2^53). An epoch with its holder names one grant exactly, with no
clock and no agreement, and the fence takes the holder; a fold marks a kept lease that the other side knows to have gone as
far, and its holder's next acquire goes past the mark. Epochs stay small, so no project's test changes. Written on the branch
with tests, syntax checked, not built. (2) Folds in different orders can end with
equal clocks and different leases, and a pair that compares clocks never meets: test it through the real exchange, and
show it settles without endless commits. (3) One change of stored form: the head clock's fix is designed, and sent,
before this form is fixed, with a version number (not a patch). (4) Show that a fold of several full sides fits the
message limit, or what happens when it does not. The two old-rule tests may be rewritten, reported by name.
**The epoch rule is accepted (the coordinator, 2026-12-10)**, with the mark's test to be seen failing with the mark taken
out. **Its three further points are settled (2026-12-10; the lease note, "A node that lost its store"):** (a) the fence takes the
grant's author in place of the holder, and a node takes a fresh author at its first commit in a space after every start, which
**adds an author for ever**, so it is
replaced below. The restore guide is to say that a virtual machine put back with its memory is not covered.
**`feature/clock-growth` ships with DurableStore**, the release after 0.8.4 (the coordinator: released code may not open its
store again, so it waits for no lease work). (b) and (c) are done in the guide and the header.
**The author design is accepted (the coordinator, 2026-12-10), in place of retirement and of a fresh author a start:**
`TODO/2026-12-10-authors.md` on `feature/lease-records`. One author a store, and a start (an ordinal and a random tag) drawn at its
first commit after it opens, so restarts add no clock entry; the clock is kept in pieces past 1,024 entries, so no count fails a
commit; the release walk replaces a live object's covered claims by one of the node's own; the fence is (epoch, author, tag).
Its conditions are in the note, and modelled exact (`build/author-model/`: `model.py`, `claims.py`, `steps.py`): an earlier start's last number
comes from the head held, never the number reserved. Left: check in the code that a head is kept before a peer is sent it; tests
through the real exchange of a wiped store and of a chain that cannot be fetched. It ships in the leases' change of stored form.
**Gaps found for Ath (2026-12-10):** no range erase on a tree; `Space::changed` works the whole difference out again each
page; a register space's collector pass walks its whole tree. Ath is told. The fourth, a delta past the 128 MiB message
limit lost to peers, was wrong and is withdrawn with Ath and the coordinator: a delta is kept only when smaller than the
full record (`heads/space.cpp:450`, `heads/exchange.cpp:1121`), which in a register space is the head alone. A space whose
record holds all its entries, as the lease space's does, can still pass the limit: point (4) of the lease work.
**For the maintainer's next round of questions, range erase (Ath's decision 41: a large erase is atomic):** one change
whatever its span, in the tree update and the delta, composing with upserts in one commit. The fold shows the caller's
merge the erase as a change, with its range and side; a key is otherwise judged on its own, as today. The commit and
delta cost log n and two edges; the fold and the collector still grow with the span, outside the commit, which Ath
accepts. Ath needs no special rule for a write beside a range erase: judged per key is right for it. Not promised until
answered; Ath builds on a fake meanwhile and deploys large truncates only on its release.
**Extent sizes that differ between nodes:** a node is to take a peer's larger object instead of refusing it (Open items), before
Ath deploys; after the leases unless small (the coordinator, whom the changed plan must reach).
**Branches, part of every merge:** the forge holds every commit GitHub does; a branch merged on both servers, squashed ones
after a check, is recorded by name and tip in COMPLETED.md, then deleted on both. The squash-merged ones were done on
2026-12-10; `feature/repair-bound` and `feature/replicator-rounds` are kept, not proved landed.
**The design is:** `TODO/2026-12-10-lease-records.md` on
   `feature/lease-records` (worktree `build/wt-lease`, pushed). Each record carries the dot of its commit and the head's clock
   judges a deletion, so a release leaves the table at once; one epoch floor for the table keeps any epoch from being reused;
   an epoch for a name with no record is set at commit; the bound refuses a new name, never a fold. Next: the remaining
   failing tests, then the code. Then Lir, which builds nothing on leases for wills until then, is sent the design.
2. **The clock every head carries, slow.** It gains about one author per new, wiped or replaced node and loses none; a host's
   `ExternalIdentity` origins would make it fast, and no hosted system checked passes one. Branch `feature/clock-growth`
   (worktree `build/wt-clock`, off develop): two of three parts are written with tests, **the new tests seen passing, the suite not yet run**
   (build node C's `/root/clock-run/`: without the fix 4 of the new tests fail, with it they pass; the whole suite, 2026-12-10: 1320 ran,
   1315 passed, 3 skipped, 2 failed, the two `LeaseSpace` tests written to fail until the lease records are done):
   - The ledger. A release copied the whole clock into the record of each object it named, 24 bytes an author; the trie
     refuses a record over 16 KiB, 682 authors; and the frame was journalled before that refusal, so the node would not open
     its store again. Now a record names only origins whose claim a release took, and every change is worked out before its
     frame is journalled. One assertion changed: `AClaimFromAnUnseenBranchSurvivesAPartition` no longer expects a remove entry
     for an origin nothing was taken from.
   - `remove_objects` refused a clock of more than 4,096 authors, the bound meant for its object ids. Now 65,536, a head's own
     bound (`message::max_remove_clock`).
   - **Not written, needs a design: retiring authors.** A head holds 65,536 authors (`heads/record.cpp:210`, `:222`), past
     which every commit of that space fails, and an object claimed by 682 different authors takes no more claims. The clock
     serves only whether a mutation is already held (`heads/space.cpp:403`), which claims a release may take, `own_head` and
     `heads/caught_up.cpp:353`; soon the lease records' dots too. A fold joins clocks, so an author dropped on one side comes
     back unless both agree it is retired; a retired author's claims must still be releasable, and its dots respected.

**The slow heal (Lir, 2026-12-10): first, before 0.8.4 is tagged.** Lir's heal test passes 10 of 10 on dd8c200, but about
24 s after the heal. `docs/guide/registers.md` promises a pass of the heal, 10 s at most after a failed run.
**Cause, proved, a fault of ours.** `Node`'s maintenance loop (`node.cpp:1253`) runs the heads' `repair_turn`, then
`_repair->pass`, whose availability survey waits on that thread for each peer's trie diff. A peer cut off mid-call holds it for
`AvailabilityOptions::call_no_progress`, 30 s, and no space converges meanwhile. On build node C (Release, Dannan 0.14.1, the
simulated time from heal to agreement, space founded during a split held 0.5 s, one run each): as shipped 26.1 s; the
survey's limit cut to 2.5 s 0.2 s; Dannan's exchange budget alone cut to 2.5 s 26.2 s.
**The fix, agreed by the coordinator:** head convergence gets its own thread and lock, and publishes what the rest of the pass
needs. No shorter survey limit; the 15 s bound stays. It must cover: (1) what the collector, repair and survey assume about the
heads, written down first, above all that nothing a running fold is about to reference is collected, with a rule and a failing
test if that rests on the single thread; (2) the same fault one level down: one cut peer holding convergence of other spaces or
with reachable peers, tested with one peer cut mid-exchange and two reachable, and the bound stated; (3) the thread made by the
composition root's rules with a stop order: a hung survey call holds no stop for 30 s, and convergence never uses what is
destroyed; (4) the red test seen failing on 0.8.4's own sources; (5) the fixed case run across the split moments that were slow.
The changelog says "the same order and limit, not measured on a real cluster". The clock and ledger fixes stay out of 0.8.4.
**State (21:25Z):** design and what bounds each wait: `TODO/2026-12-10-convergence-thread.md` on `feature/heal-retry`
(`build/wt-hunt`, tip e975086, not pushed). The WIP is squashed into five commits after 0c41674 (the old tip is kept as the local branch
`wip/heal-retry-0ff8f366`). **Built and run (build node A, Release, 21:32Z): 35 of 36 pass, one fails.**
**Red on 0.8.4's own sources: as designed, complete (build node A, `/root/heal-red/red.log`).** Failed, each on its own bound:
`TwoNodesThatMeet...`, `AStopDoesNotWait...` (23.4 s of the world against 5 s) and all five `AHealConverges` cases of a space
founded during the split. Its four cases of a space founded before the split pass there, so the slow heal needs a space founded
during it; say so in the report. 
**With the two second-level parts out** both named tests fail, as they must (`out.log`). **With the fix** (`/root/heal-green/green.log`) all
nine split moments, the stop, both collector cases and every `HeadsReconcile` case pass; **`SimStore.TwoNodesThatMeetAgreeOnEverySpaceWhileAThirdIsCutOff`

fails** (`sim_store_test.cpp:469`). **The test was wrong, not the fix (21:40Z):** Dannan's `SimNetwork::partition` only adds to what is cut
(`sim/nodes.h:166`), so the second partition left nodes 0 and 1 cut from each other as well, and they never met in 60 s. It now heals
first, in the same moment of the world, and says so if the two never met; no other test partitions twice without a heal. **So its
earlier failures, on the old code and with the parts out, proved nothing about the second level** (the coordinator's point 2): it has to
be seen failing again. Running on build node A (claim `heal`, `/root/heal-green/run3.sh`, `steps.log`): the corrected test on 0.8.4's own
sources (`old.log`), with the two second-level parts out (`out.log`), both to fail, then the green set on the fix (`green.log`). The
correction is in `build/wt-hunt`, not committed until it has run. Next, in order: (a) read those; (b) results into the design note, commit,
push; (c) the gate on that commit, whose release step runs the whole suite: no separate run first. The docs step runs on build node E, the one
machine with `dot`. Remake `build/gate-084.bundle` (branch `gate-084`) and copy it to the Pis first.
Rewritten tests, to name in the report: `HeadsReconcile.AMergesClaimsOnPeersAreDeferredIfTheyFail` (waits for the replicator)
and `HeadsReconcile.AStopInAMergeGoesThroughAndSetsNothingAside` (the claims' stop now reaches the replicator, not the merge).
**Also in it:** LLMS.yaml is read, checked and in format 0.7.0 on that branch; the leases guide, changelog and LLMS.yaml state the
65,536-name lease table as a fault being removed. build node A's claim is released.
**The gate:** check, release, clang and TSan on a new commit, then Lir's heal test 10 times (give the coordinator the commit).
Ilmarinen 0.1.1 ships on 0.8.4, so this comes before the leases.

**1. In progress: 0.8.4, the heal failure.** 0.8.3 (af7ad96) is gated, tagged and not packaged: its deb build failed
`SimStore.ASplitHeldPastTheBackoffConvergesPromptlyOnceHealed`. The tag does not move.
**Cause, proven:** Dannan's simulated transport drops a call's no-progress watch, so a history push lost as a split began
lasted to its 5 minute deadline, not 2.5 s, and held that node's maintenance. No product code is at fault.
**The fix:** dd8c200 on `feature/heal-retry` (worktree `build/wt-hunt`, off tag 0.8.3, pushed): `WorldBoundTransport` keeps
the watch, until Dannan's own lands in 0.15.0 (it is on Dannan's feature/crypto-ports, 0ce33e7: drop ours at the move). On build node C, Release, one run each: both
`SimStore.ACallTheNetworkLostEndsAtItsNoProgressWatch` and `ASplitHeldPastTheBackoffConvergesPromptlyOnceHealed` fail on
0.8.3's fixture and pass on this one. The coordinator's condition 2, the history-push test by name, passes.
**Short splits: done.** 60 of 60 converged (build node C), the slowest 3.8 s after the heal: one call lost in the split ran out its
2.5 s watch and the next pass converged. Reported to the coordinator.
**Still needed before the tag:** the slow heal's results above, the WIP commits squashed, a new gate commit.
The gate script is remade and on build node B, build node C and build node E: `/root/gate-084/run.sh <name> <step>...` (steps check, release,
clang, tsan, docs; a tree and logs per name; the local copy is `build/gate-084.sh`). It checks out branch `gate-084` of
`/root/gate-084/dagda.bundle`, which is still the old commit's and must be replaced.
**For Ilmarinen's rehearsal:** `NodeHeads.ATreeSpaceBesideARegisterSpaceKeepsWhatItNamesWithNoProvider` (8886488 on
`feature/heal-retry`, after the tip that build node A is building; syntax checked, not built): a tree space beside a register
space with no provider keeps its objects and claims, and an unclaimed CONTROL object stays. Tell Ilmarinen the result.
**Then:** merge to main and develop, tag, push to both
remotes; debs with `build/deb-in-trixie.sh`, its log checked (suite counts, "lintian clean", "installed"); `release.sh -n`;
stage with sha256s; start `deb.yml` for 0.8.4's amd64; ask the maintainer (AskUserQuestion) to sign and upload 0.8.2 and
0.8.4, about the `pull_request` trigger, and about Lir's need (below); sha256s to the coordinator with
`build/answers-after-083.md`. Waiting: Mimir, Ath, Lir, Ilmarinen 0.1.1.
Not the cause, and open: a peer that missed an ask in a split stays set aside for `dead_after` (30 s) after the heal
(`_stalled_until`, `exchange.cpp:340`, `:568`), so the first push after it is refused here. Should an answer clear it?
The probes are in `build/hunt-probes`, not to commit.
**Install hold:** neither 0.8.3 nor 0.8.4 is installed on a Pi itself until the coordinator lifts it.

**GitHub CI** (the maintainer, 2026-12-10: "There absolutely should be Github CI. But it should work properly"; the order is
the coordinator's `github-ci-order.md`). The latest runs on develop and main passed; the old failures were the heal test
(above), a test race fixed in 0.7.1 and a compile error fixed in 0.8.2.
Written, not run or pushed: `build/wt-ci`, branch `feature/ci-packages` (a745a8c): `ci.sh` and `ci.yml` install Dannan's
package at the exact pin, for every job but `sanitizers`, which stays on a source build until a sanitized Dannan is
packaged (0.16.0). After the 0.8.4 tag: run the jobs' commands in a trixie container on a claimed Pi (docker is on
build node C), merge to develop, and report develop's and main's runs to the coordinator.

**2. In progress: DurableStore** (`2026-12-01-acceptor-store.md`; its last two sections are what was settled with
Mimir). On the 0.8.x line, Dannan 0.14.1. Branch feature/durable-store, worktree `build/wt-durable`, not pushed. The
code is written and its 21 tests (`AgreeDurableStore.*`) pass on build node B (release build, 2026-12-10), the three for the
damaged last write seen failing without the note. The whole suite with them: 1340 ran, 1337 passed, the 3 permission cases
skipped (rerun them as nobody). Dannan has the results of the note and the listing
test, and Ilmarinen the restore test's. Dagda 0.8.x does not use `dannan::agree`; Dannan's `recover()` fix is in 0.15.0. **It merges after the
0.8.4 tag** (the coordinator). Values: Mimir now wants 512 MiB (Redis's limit), in place of 256 MiB; the format allows it.
`dagda-agree-bench --large 536870912` (written on the branch, 450e75d, not run) keeps one of exactly that, checks one a
byte over is refused, reopens and reads it back, with times and peak memory. A keep holds about two copies of its value in
memory and compaction one more; a small keep queued behind a large one waits for it, though the design says otherwise.
Over about 120 MiB Dannan's session limits refuse the accept: Mimir and Dannan settle that. Mimir 0.3.0 ships with a lower, measured limit and 512 MiB follows later (Mimir, 2026-12-10): on three
real nodes over loopback 8 MiB committed in 0.6 s and 64 MiB and up missed the deadline; it will send the figure, which says
whether the 16 MiB default of `max_value_bytes` will do. Small keeps waiting behind a large one matters to it, and does not hold the merge. Dannan suggests large values as
Dagda objects named by a small record: nothing tells the collector that an acceptor's record names them, so Mimir is told
not to build on it until that is designed and tested. Owed to the coordinator after this release and before 0.9.0
resumes: one page on how a committed record names its pieces so the collector keeps them (pieces never committed, and
for how long; a record replaced or deleted under a reader; a replica with the record and not its pieces; API only or a
format change). Mimir marks and sweeps nothing. Then: check that its crash and fault cases can fail. Then the same bench for keeps a second, one space and eight, beside
the device's own sync rate (its directory on the disk to measure, nothing else running there), to Dannan, Kvasir and Ath
(Kvasir asks that no shared log be built before the figures). The changelog entry is written. Squash the WIP commits
before the merge.

**Found answering Ilmarinen on 0.7.0 to 0.8.2 (2026-12-10; answered), for a release after 0.8.3:**

- A node cannot go back below 0.8.0 after owing a CONTROL copy, even paid. The changelog is corrected. Compacting the
  owed-copies journal when its last CONTROL debt is paid would make it true; decide whether it is worth the rewrite.
- Status does not publish the two owed-copies counts, so an operator cannot see when the next node may be taken. Add
  `dagda.store.owed` and `owed_control`.
- No test runs two versions together, and there is no upgrade page in the guide. Write the page from the answer.
- That page carries the re-claim step Ilmarinen was given: a holder calls `Claims::retain` with `Scope::every_node`
  under the dot of the commit that first named the index. `Scope::everywhere` stops at `metadata_write_copies` despite
  its name, and `retain_control` drops an id it cannot make local yet answers true with nothing in the evidence: both
  to be looked at.
- Ilmarinen's second question (2026-12-10; answered from the code): with no provider registered nothing on 0.8.3 frees
  a CONTROL object, claimed or not (`collector.cpp:346` needs an owner's control epoch). No test puts an unclaimed
  CONTROL object before that collector, and none shows that adopting a head leaves its tree nodes unclaimed: write both.
  A version that collects without a provider must make the missing claims good first, or not need them.
  Promised to Ilmarinen: a test with a register space and a tree space on one node, no provider, the tree space's DATA
  and CONTROL and their claims intact after collector passes. Its state was first made on 0.5.1 or later, so each space
  has its own random author.
- A node restored from an older backup may reissue a commit number it used after the backup. **Answered from the code
  (2026-12-10):** Dagda's own commits there can do it too (the lease space, a merge's claims), so a host holding its own
  writes back is not enough. The step: an empty `author-chain-broken` in each `heads/<space>/` before the first start, and
  the node takes a new author id. Guide `docs/guide/restore.md` and
  `HeadsReplica.ANodeRestoredFromABackupRepeatsNoNumberOnceItsChainIsMarkedBroken`, on `feature/durable-store`; the test
  passed in build node B's suite, and Ilmarinen is told. The `caught_up` wait stays, for reads.

**Found answering Aonbharr (2026-12-10; answered from the code):** a commit refused because no node holds an object it
names says so only in `MutationEvidence::why`. Give it a typed reason. No test writes an object again after its claims
were released and commits it beside the sweep: write one (a repeated write resets each copy's age, which is what keeps it).

**Found answering Lir on wills (2026-12-10; answered from the code, no test), two gaps, neither in 0.8.4:**

- The lease table's limit: item 0.
- **Lir's need, after 0.8.4, for the maintainer to agree first:** a register commit that answers once another present node
  holds it, naming that node in `RegisterEvidence`, by the deadline and without a majority, the object it names held there
  too. Today `RegisterEvidence` names no peer and `RegisterOptions` offers no majority (`SpaceSpec::majority` does). It is a
  hole by the project's own rule (a call returns evidence for what happened on more than one node), not Lir's alone. Wills
  wait for it. Recommended: ask for a number of holders on the commit, the majority being one choice of it.

**Lir's three questions on wills (2026-12-10, sent on the maintainer's word; the first waits on this answer):**
1. The lease limit: answered, a defect of Dagda's (law 4's last case, discipline 4); item 0.
2. A split (answered): their design has the smaller side publish no wills, for want of a majority. **Wrong after `dead_after`** (the
   guide on `feature/durable-store`): each side counts only nodes it hears, so both take leases and publish. Ending the
   connections at the heal is safe; say how soon, and that both sides may publish one will.
3. Nobody to hold a commit, and nobody answered, must be two answers: part of the holders-on-a-commit call (above).

**LLMS.yaml, with 0.8.4** (the maintainer's order, below): written, valid, in the
release commit, cleared by the coordinator. After that commit is pushed, send the LLMS.yaml session its path and what the
format could not say, what was bent and which sections were left out and why. It names arm64 alone; add amd64 if the Intel debs are built.
Before the tag it moves to format 0.7.0 (links between projects, identifiers on standards, `checked_against`, a checker): seven
points at the end of `../lir-develop-cluster/build/llms-yaml-order.md`, section 5.6 of `../LLMS.yaml/docs/specification.md`. Others
will refer to our interfaces by the names in it, so choose names to keep. It names or links only projects public on GitHub.

**Ath's finding on 0.8.2 (2026-12-10, via the coordinator), a defect: written** on `feature/durable-store`, as its own
commit so it can ship alone: in a cluster of one, a read of an object the node does not hold ended unavailable, never
not_found. Dannan 0.14.1 has the roster the fix needed (`Nodes::members()`: persisted, only a retire shortens it). With no
peer asked, not_found now needs that roster and the known nodes to be this node alone, and the host's word
(`DistributedStoreOptions::founder`, Decisions). Three tests (`DistributedStore.ANodeThatIsTheWholeCluster...`,
`...ThatMayHavePeersItHasNotMet...`, `...WhosePeersAreDown...`), passed in build node B's suite. See
the first fail with `whole_cluster()` answering false. Ath must set `founder`: tell it when this passes. The same branch
has the guide to restoring a node and the lease guide's word on splits.

**3. Then Manannan's pair (asked 2026-12-10):** Manannan's feature/dannan-0.15-tip (now 90b8193; its history was rewritten 2026-12-10) needs a Dagda commit that
builds and passes the suite on Dannan crypto-ports 5a52e08 (ba71d8a, b4f9240, b0be855): wrap2 with 0.8.3 and the
seven headers taking a clock instead of `steady_time_source()` (the 0.9.0 port onto the tip, below). Send it the
Dagda hash, the Dannan hash and the suite count.
Manannan found (2026-12-10) that wrap2 installs the fixture `cluster.h` without the `crypto.h` it includes; it must be
right in 0.9.0. `test/package` would have caught it, but wrap2's gate did not run it. Fixed in `build/wt-wrap2`
(`crypto.h` in `DAGDA_INSTALLED_FIXTURES`; `test/package` compiles each installed fixture header alone): committed
there, not pushed, not built. First run `test/package` against the prefix, seeing it fail without `crypto.h`, then push
and tell Manannan. The pair's gate and 0.9.0's run `test/package` too.

**wrap2 gated (2026-12-08), pushed, not merged:** feature/wrap2 8f429dd (0.8.1 and 0.8.2 merged in; the collector's
register-space classes exported for the hidden-visibility build) against Dannan ea4a465 by commit, built into a
prefix by `build/pi-wrap2-d015.sh <rev> <host> ea4a465` and passed as `DANNAN_PREFIX`: 1328 ran, 1325 passed, the 3
permission cases passed as nobody. Manannan pins the pair (its root changes were already in); Dannan told.
7ee4201's sanitizer steps stay reverted (0b16b81) until Dannan 0.16.0's sanitized debs.

**Next, in order:**
1. Any live fault from Ilmarinen.
2. After 0.8.1 and wrap2:
   settle whether a claim taken before its commit survives a later commit's clock. Then one shape
   for a **staged hold** (write to commit: durable, released on commit or drop, a per-session bound, expiring with a
   dead writer's lease, never freeing on a timeout of the owner's census; Ath's terms, its design 4.10; Ath's
   port, `ath/fs/ports.h` StagePins: `stage(session, object, deadline, executor, done)` idempotent per pair, refused at
   the bound; `unstage` once the naming commit is durable, unknown pairs succeed; keyed by Ath's per-mount session,
   or by a Dagda lease or writer if the shape says so; Ath's flush: put, stage, commit, unstage), which Ath (stage pins, its decision 24), Aonbharr, Ilmarinen and Louhi (register-named objects: task definitions over 64 KiB, images; the coordinator, 2026-12-07) all need, to those four, then the
   maintainer. Then the shape of moving Macha's owner pass (`Node::collector()`, automatic maintenance off) into Dagda's
   maintenance goes to Macha; Macha changes nothing until then.
   Two gaps to settle after it lands: with no owner, CONTROL is never swept (released register tree nodes pile up);
   one behind or stalled space shuts every destructive gate on its node, the owner's included.
4. The rest of 0.9.0 (no 0.9.0 gate step before Dannan 0.15.0 is tagged, the coordinator 2026-12-07): the v20 prepare phase (the old-to-new map, its exchange, v20-ready in health; design detail
   first); the WrapSigner on the node's ML-DSA-65 identity (Dannan's identity work landed on crypto-ports; waits
   only on the 0.15.0 tag; the advert itself is unsigned, `wrap2.md`); the consumer registration
   (`register_migration_consumer(name)`, `migration_done(name)`, `2026-12-06-layout-v20.md`). Then the v20 cut as the next minor, on
   Dannan 0.15.x, contract 9: formats and wire, `dagda-migrate --to-v20` re-keying the store and re-sealing the
   ledgers and heads under the new node-local key as it re-ids, the root's v1 load ending at `migration_done()`, a
   post-cut node with no v1 key. Also in 0.9.0: the follower-lag fix
   (Lugh's P8.5, slice 2's first step; `COMPLETED.md` "The follower's lag"): claims batched per round, a history push
   told what the peer holds, accept as soon as the peer's history lands; after the prepare code, before the gate;
   Lugh's bench runs once, at the 0.9.0 gate (the coordinator, 2026-12-07).
**Paused by the maintainer's order of 2026-12-07** (nothing below starts until the 0.11.0 line is done):
5. Node retirement (`2026-12-07-retire-and-edge.md`, the maintainer's answers 1 to 6): first the contract shape to
   the maintainer (the report's types, the `check_retire` route, the step's API, the contract version); it can go
   while 4 waits on Dannan. Built on his approval: the survey-fed signal, the remote check, the whole-node report
   (extents, heads' quorum without the node, registers, claims, leases), demotion into the cache, the collector's
   priority hint, the retire step.
6. The lease-bound secret for Manannan (`2026-12-01-lease-secret.md`); it takes IoC items 2-6, 8 and 9.
7. Aonbharr's asks (after 0.11.0, the coordinator 2026-12-07; the release set when cut, then Tir ML, Ath and
   Aonbharr told; `../aonbharr/TODO/2026-12-06-requests.md`, "Dagda"): G6 (merge concurrent remote reads of one id,
   `distributed_store.cpp:934-941`); G1+G2 (large objects as extent manifests, streamed writer, ranged reads; Tir ML's needs fit inside Aonbharr's: whole
   writes, reads whole or by tensor range, no resumable uploads; design to the maintainer first; Ilmarinen's two requirements: refusal after the last byte, nothing claimed on refusal or
   abandonment, never buffering the whole object; whether Macha's extents come through Ath to settle with Ath); G5
   (measure a million-entry register space, state a bound); G3 (cluster-decided `RegisterExpect`, options to the
   maintainer).
8. Ath's collection point: the reachability provider's head and claim clock as a point Ath can trust for
   collection. The port shape goes to Ath before building. Item 5's collector hint uses the same collector: settle
   the two together. Ath is told (2026-12-07) that providers are unioned and register-map refs keep a piece.
9. Ath's space reservation per domain (Ath, 2026-12-07; Ath decision 17, `../ath/docs/operations.md` D.9): reserve
   bytes across the full replication set, all or nothing (ENOSPC otherwise); durable across restarts. Owned by the
   session until the fallocate commits, then by the file: a reservation id in the committed metadata, shrinking as
   pieces land, released on truncate, punch-hole or unlink; an uncommitted one dies with its session. Collected like
   a piece, through the reachability provider (item 8). One hosted system's ask: find whether another needs it
   (Aonbharr's streamed writer, Macha's extents, Lugh), then the port shape to the maintainer before it goes to Ath.

**Known dependants (Ath's audit, 2026-12-08, via the coordinator):** nothing unbuilt in 0.8.2 blocks Ath's three-node
merged-engine mount. Ath is the first client to run a filesystem namespace on `Context::heads()` (its own SpaceSpec,
codec and merge; `Mutation::introduced`, watch, changed): expect API questions. Ath runs one domain per node with no
reachability provider for now and accepts that the pieces it writes leak (not lost) until the domain-per-filesystem
work lands.
Mimir 0.3.0 (feature/checkpoints) links 0.8.2: shard checkpoints as Objects at `replicated`, the head in register
space `mimir.checkpoints`; documented API only, and it tells Dagda before relying on more (the coordinator,
2026-12-10). Told of 0.8.3 when staged, as are Lir, Ath and the coordinator.

**Waiting on others:**
- Dannan: 0.15.0's tag. Step 4's Ports commit landed on crypto-ports as b0be855 (untagged, Dannan's 1550 passed):
  `Ports{time, wall, environment, files, log, crypto}`, `Node(io, const Ports&, NodeConfig)` (NodeConfig loses time,
  wall and log), `storage::PosixFileSystem` built by the root with every `FileSystem&` default and
  `posix_file_system()` gone, `storage::FaultingFileSystem(FileSystem& inner)` faulting per path prefix (give the
  errno explicitly), `storage::Location(files, path)`. Dagda ports onto it in 0.9.0, the 3 permission cases onto
  FaultingFileSystem, run as root unskipped. Then
  b4f9240 on crypto-ports (Dannan's gate 1552/1552) removing `contract::steady_time_source()` and
  `system_wall_clock()`: a constructor clock is required and moves after the last required parameter; an options clock
  defaults to nullptr and throws std::invalid_argument naming it; the root builds a `contract::SteadyTimeSource` and
  `SystemWallClock` and hands them in. Changed: agree/{agreement,registers}, dns/resolver, http/{client,server},
  listen/{connector,limits,listener}, membership (self, dead_after, time, wall, known, forget_after, limits),
  net/{channel,client,fanout,scheduler,server,session} (ServerOptions::time, SessionOptions::time required),
  reach/{connectivity,dial_back,inbound}, sched/{class_gate,class_waits,retained_memory (time last),worker_pool},
  status/{activity,observation,readiness (wall first),telemetry}, supervise/{startup,subsystem,supervised,supervisor}.
  It removes the `steady_time_source()` overloads, which Dagda's own default arguments use: `register_map.h:255`,
  `replica.h:109`, `collector.h:68`, `retention_ledger.h:25`, `data_work.h:141,284`, `durability_domain.h:62`,
  `local_store.h:209`, and fixtures); libdannan-asan-dev and libdannan-tsan-dev (`/opt/dannan/{asan,tsan}`) and
  libsha1dc-dev in Dannan 0.16.0, arm64 only (Dannan, 2026-12-07). When they are on apt: cherry-pick 7ee4201.
  OpenSSL 3.5 is Dannan's floor from 5f3ee35 on crypto-ports (find_package, find_dependency, Depends); Dagda
  inherits it and names none of its own.
- The maintainer: deleting the stray `HEAD` branch on forge (the coordinator does it); the retirement contract shape,
  G1's design and G3's options when sent.
- Lugh's D9 (P8.7) comes after Next's items.

## Open items

- DurableStore, from Dannan (2026-12-10, its 0.15.0, 975ce49, not tagged): names that hold only a promise are listed and loaded
  too; `recover()` waits 11 s and refuses a deadline within that; a store that forgot an answer must recover, from a majority of
  ready peers; the `agree.names` answer has a new field. Our promise-only test
  (`AgreeDurableStore.ListsEveryNameWithAnyStateThoughItHoldsNoValue`) passes, and Dannan is told (2026-12-10). 201eabc fixes `Agreement::forget()` purging a name written
  after its tombstone: no interface change, but an answer may be committed and not forgotten, with the newer value and why.

Owner Dagda unless named; each waits on nothing but its turn unless stated.

- **IoC fixes** (audit with the coordinator, 12 items): after the mission, but items 2-6, 8, 9 with the lease secret.
  Item 13: Dagda's own threads and timers run on real time, so `test::run_paced` (`test/fixtures/sim_nodes.h:39-64`)
  holds simulated worlds to real time in every consumer's suite; fix with injected executor and clock ports stepped
  by the test, which also puts Dagda's threads and disk on the SimNodes schedule. Then an IoC check test (port
  Lugh's), the 3 permission cases onto the file-system port's fake, and `CLAUDE.md`'s "only process global" line.
- **Nanny audit item 11** (`2026-11-29-nanny-audit.md`): `heads/replica.cpp:1549-1551` stores orphan records from a
  scoped, authenticated peer with no bound before truncation. Low risk; a bound, test first.
- **The pool's `seals`**: `store/storage_pool.cpp:1401-1419` sums every field but `seals`.
- **Sanitized Dagda packages** (Macha; the maintainer's "Sanitized debs only", 2026-12-07; after the mission):
  libdagda-asan-dev and libdagda-tsan-dev under `/opt/dagda/{asan,tsan}`, with the first Dagda on Dannan's sanitized
  debs: Dagda's first release on Dannan 0.16.0, not 0.9.0 (Dannan, 2026-12-07; consumers told), in the deb workflow. No backport (Macha). Send Macha, Ath, Aonbharr and Lugh the names when on apt.
- **SimStore majority-split case** (`build/sim_store_majority_split.cpp.txt`): rerun before Ilmarinen relies on it.
- **Extent size** (planned again 2026-12-10; small; before Ath deploys). Nothing makes nodes agree on `extent_size`, and a
  node set smaller refuses a larger DATA object from a peer with 413 (`store/storage_server.cpp:482`), so it lacks that copy and
  nothing names the cause. Agreed by the coordinator: not in 0.8.4; the failing test first; Ath told when it is settled. **The refusal is the fault:** by then the node holds the bytes, and admits the put by their true size, so
  it should take any object the wire carries (`message::max_object_bytes`). That replaces the plan to advertise sizes and warn
  of a difference, which only reported it. No test was found that holds the 413. Each step from a failing test:
  1. A node set to 1 MiB takes, keeps, serves and repairs a 4 MiB object from a peer set to 4 MiB.
  2. `right_size` counts up as well as down, so reading an object larger than the local extent is charged in full
     (`store/distributed_store.cpp:2612`, which returns early when the buffer is the larger).
  3. Read so far: the arbiter refuses at once what is larger than a class's whole budget (`data_work.cpp:155`), so nothing waits without
     end, and the defaults (128 MiB, 32 kept for viewers) hold any object the wire carries; repair's window lets one transfer of any
     size start (`distributed_store.cpp:4148`). To change: the read's charge, taken again at the object's own size when it proves
     larger; the server's own reads (`storage_server.cpp:195`, `:201`); `offer_objects`' room. Still to read: the cache, whose limit is
     a count of blocks times the local extent (`storage_server.cpp:117`), and what an older node's 413 does to a writer and repair.
     Branch `feature/extent-sizes`, worktree `build/wt-extent`, empty so far.
  4. Cache and memory figures at 1 and 4 MiB extents get a test: none covers them.
  The maintainer set the largest piece of Ath's first volume at 1 MiB, to be measured. Ath is told: supported, every node
  set the same, not gated, and G1's cut undecided.
- **Docs backfill**, most-used first: `Context` and the contract versions, heads, durability and AckLevel, repair.
- **Later work, unscheduled:** the notifying TimeSource for the TSan stalls and `dagda.spaces` readiness; D9 logs
  (Lir, Lugh, AthenaSIP), D1/D2 placement per space, contract v2 (Mimir); FetchContent beside a FetchContent'd
  Dannan; config from YAML with `dannan::config` overrides; D-5 parallel head replication; D-2's interim; Dagda's
  public results as `Outcome<T>` in a minor of their own (the mapping is in `COMPLETED.md`, 2026-12-02); Space
  following Macha's short-file rules (b0b037c), test first; power-cut cases for `dagda-migrate`; the stack plan's
  items (`2026-11-20-cluster-stack-placement.md`, "Dagda"); Dannan reuse not yet checked (durable directory
  syncs, `test::RecordingSink`, fuzz targets, `test::SteppedTime`), each verified
  against the code first; coverage gaps toward about 100% (0.6.0: 94.0% lines, 96.2% functions).
- **Known, no mechanism found:** the heap abort in the opt-in delete stress case (no stress runs); one macOS TSan
  `mutex lock failed`; two clusters in four-reader local read throughput.
- **Kept as Macha's, to change later in Macha first** (the maintainer, 2026-11-05): a mutation that changes nothing
  still commits its clock; a policy commit carries no dot. Also Macha's: the pool's `get` stops at the first
  backend's empty answer; the trie pins age on the node's time source.
- **Cleanup, once wrap/2 lands:** build node E `/root/dagda-dev`, `/root/dagda-wrap2`, `/root/node.cpp.keep`; build node A
  `/root/dagda-wrap2`; build node B `/root/dagda-wrap2`, `/root/bridge-tests.tar`, `/root/vis.tar`, `/root/vis2.tar`,
  `/root/ci-keep-dannan.sh`; the local `build/wt-develop`. (0.8.0's on build node C and build node E removed 2026-12-07.)

## Decisions

Each still governs; reopened only by asking.

- **CI was skipped on ed245c4 (2026-12-10):** a push to main runs the sanitizers, which run once for a release only, and that
  commit changed the packaging workflow alone.
- **Head convergence has its own thread, and a cut peer is paid for once a round (2026-12-10):** a wait of the survey's or of one
  space's must not hold another's convergence; a longer shared set-aside would outlive the heal.
- **A merge owes its claims on peers to the replicator, as a mutation does (2026-12-10; changes H22's order):** they were made
  before the merge was offered, under the space's locks, up to 30 s on a peer cut off after the survey. A mutation's head can
  already reach a peer before its claims, and a failure there was only logged, so nothing is lost.
- **A heal's documented bound is not stretched to cover a timer (2026-12-10):** the wait is found and fixed instead.
- 2026-12-10: a lease's majority stays that of the active nodes, so both sides of a split longer than `dead_after` can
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
- **Mimir holds values whole in the 0.11.0 DurableStore, at most 256 MiB** (the maintainer, 2026-12-08, relayed by
  Mimir). Why: one store shape; Mimir caps its values to fit. The value-less form (2026-11-20) drops from 0.11.0's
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
- **v20 migrates in place:** prepare online in the last v19 minor (0.9.0), cut offline in the next minor (0.10.0) on Dannan 0.15.x,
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
