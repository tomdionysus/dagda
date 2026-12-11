# Dagda - Active Work

Last updated: 2026-12-11 03:55Z (the host clock). `COMPLETED.md` is the record; `README.md` says what each dated design file is and its state.
The maintainer: complete the TODO autonomously, flag him for the apt upload. Every hosted system gets up to date on Dannan and
Dagda; nothing outside the 0.8.1-to-0.11.0 line starts (2026-12-07).

## Resume here

**0.8.4 is tagged** (54bdcb1f, main and tag on both servers) **and live on apt for amd64 only**, since 2026-12-11 02:44Z, by mistake: it was to
stay off. The coordinator leaves it there; nobody uses it (it has the collector's fault), Intel jobs name their Dagda version (0.8.2 until 0.8.5 is
out), and 0.8.5 replaces it as the newest. The 0.8.5 notes say so. No arm64 packages of it are built. arm64's newest is 0.8.2; the Pis stay on it.
0.8.3 and 0.8.4 are installed on no Pi until the coordinator lifts the hold.

**The order (the coordinator, 2026-12-11):** the wider repair case, the commit-by-commit run, the read-error and journal runs, the store 0.5.0
wrote, then the list of changes (`build/changes-085.md`, a draft) to the coordinator, the gate, the tag.
0.8.5 is the next version any host moves to. `release/0.8.5` (local, `build/wt-085`) holds everything in scope, squashed, and its scope is closed:
the collector, repair's credit and retry wake-up, the shared author, the journals (read error, cuts, CONTROL frames). Anything else goes to the
coordinator as a finding first. Docs check clean, formatted, LLMS.yaml passes; a trial merge with develop conflicts in CHANGELOG.md only.

**Runs done:** the collector, the shared author with its fixture cases, the owed journal, the retry wake-up, the read errors, the wider repair case, and the store 0.5.0 wrote (A to D). Counts and
what each shows: `COMPLETED.md`, "0.8.5's runs before the gate".

**Resume here: THE TAG WAITS on a finding (2026-12-11, 04:30Z, the coordinator's question).** By reading, not run: **a node's id withheld from the collector can be forgotten.**
- `RegisterReachability` withholds (clocks at zero) the ids in `_known_nodes`: filled from `_nodes()` at each release head (register_reachability.cpp:199), kept in memory only.
  `_nodes()` is this node's id and Dannan's `Nodes::roster()` (node.cpp:552-556), which is `Membership::all()`. Dannan drops a node from it, and from `known-nodes.bin`, once it
  is not heard of for `forget_after` (30 days; membership.cpp:372-389, called from node.cpp:1683), and at an identity reset (302-318). `Nodes::retire()` does not touch it:
  it takes the node out of the agreed roster (`Nodes::members()`, `agreed-nodes.bin`), which otherwise never loses one. Dannan 0.14.1 and its develop are the same here.
- So: a peer wrote under its own id in both spaces (0.5.0), was gone 30 days, this node restarts, only the register space is open and its head still clocks that id: neither line 257
  nor 255-256 withholds it, and the release clock covers the claims that id made here for the tree space. This node's own id is always withheld. No test covers it:
  `TheRegisterSpacesWithholdEveryNodeEverKnown` covers an id forgotten within one process only.
- **The coordinator's order (04:30Z):** (1) the fifth form first, Dannan's own forgetting, time stepped, and on 0.8.4's code too (is 0.8.5 better, the same or worse there);
  (2) the gate's release build and suite finish, no later stage starts until it has decided (armed on build node E: `run.sh` is stopped after its release step, so docs, clang and TSan are still to
  run); (3) if red, the mend's design and size to it before code; (4) who can meet it: which hosts open one register space while another, with claims under a node's id, is still closed.
  It leans to having the mend in 0.8.5.
- **Queued on build node E (04:33Z), `/root/collect/fifth-run.sh`:** after the crash forms, the forgotten node's case on 0.8.5's code (`feature/author-crash` 9a623d79 and its parent's fixture) and on
  0.8.4 (`forgotten-084` a612256f, `build/wt-r084`), then the restored-node cases on 0.7.0 and 0.8.2. Results in `/root/collect/fifth/` (`steps.log`, `done`, `all-done`). The restored
  node's three counts, with and without the marker, are written on `feature/restored-node` (`build/wt-restored`), not run.
- **The fifth form is written; its run is queued:** `ANodeForgotten` in `node_maintenance_test.cpp` on `feature/author-crash` (`build/wt-crash`), two forms, `ItsTreeSpaceOpenedLate` and
  `ItsTreeSpaceNeverOpenedHere`, with a fixture option `network_wall` (Dannan's wall clock, stepped 31 days). Next: `W=<tree> bash build/syntax-probe.sh <file>`; run on build node E in the
  tree `/root/gate-084/docs/src` after the crash forms and BEFORE restored-070/082; then the same test on 0.8.4 (54bdcb1f), a branch of its own, as that version's fixture allows.
- **Why two forms:** a commit's claims go to the nodes that store its objects (`retain_objects`), whether or not they have that space. So a peer's claims can be here for a space this
  node never opened, with nothing under its `heads/` naming it. Mend (c) below does not see that one, nor does `listed_elsewhere()`; only the node ids do.
- Mends to weigh if it fails. **(d), the coordinator's, weigh first:** release only an author known, from disk or the head, to be a space's own; withhold every other; needs no memory.
  Open: can a head or the store tell the two apart for a peer's author? Read so far: both are 16 random bytes (`NodeId`), a head's clock lists only those, and `Record` holds no
  writer (heads/record.h:85); this store's own authors are in its `author.meta` files (current, and `past`, which includes the node's id); an author replaced since 0.8.1 is random
  (replica.cpp:390, 412). For a peer's author nothing found yet marks it; a register's version does name its writer by NODE id (`version.node`, context_test.cpp:443), which is
  positive evidence the other way, only while such a register stands. (a) withhold `Nodes::members()` too: one line, misses a retired or reset id. (b) known ids in a sealed file:
  misses ids forgotten before the upgrade. (c) release nothing while a space with a directory under `heads/` is not open: misses a space never opened here, and one given up for good
  stops release. Not decided.

**Second finding, RUN (build node E, 0.8.5's code, 2fbf7ce7, 04:26Z):** the restored-node cases. `...IsNotTakenForOneItsPeersHold` failed as designed. The author-chain-broken case passed: the
  remedy works on 0.8.5's code. **But `...UnderTheSameNumberIsMerged`, expected to pass, failed too, and worse:** with as many commits after the restore as after the backup, the nodes
  settle on one head that has NEITHER the commit made before the loss NOR the one made after it, on both nodes. Likely cause, not proved: the clocks are equal, so each head's clock covers
  the other's item and the merge takes each as deleted by the other side. So an acknowledged write made on a healthy cluster can go too. CHANGELOG.md and restore.md on
  `release/0.8.5` now say so, and that the step is tried on 0.8.5's code only (committed, notes only). To do: the same in `2026-12-11-restored-node.md`; the test's
  comment ("expected to pass") is wrong, the case itself is right and stays red until the guard. Ilmarinen and Ath are told (Ilmarinen also that its script's line
  "with as many after, the heads are merged and nothing is lost" is wrong).
  **The cause, by reading (04:36Z):** `accepted_head_is_ancestor_locked` (heads/replica.cpp:926-935) drops a head
  whose clock another's covers and passes: fewer commits since the restore and the restored node's go, more and the PEERS' head goes on every node. Equal clocks are merged by the
  space's own merge: one that goes by the clock loses both sides (Macha's, Ath's merged/merge.cpp:136-149, the neutral fixture's, run red), the register merge (register_map.cpp:506-514)
  and the lease merge keep what one head lacks, so Ilmarinen's line is right for its registers (it has been told to leave it). Twelve cases on `feature/restored-node` (three counts, marked
  and not, tree and registers), queued by `/root/collect/counts-run.sh`, results `/root/collect/counts/` (`done`); then the notes and `2026-12-11-restored-node.md` say it by kind of space.
  **The coordinator's order on it:** prove the cause before the notes give one; add the THIRD case, more commits after the restore than were lost (by its reading the writes made before the
  restore may then go at every node); each of the three with and without the marker, on 0.8.5's code first; after the fifth form; it does not hold the tag, the notes do: until the
  third is run they say that acknowledged writes from before the restore can be lost too, on nodes never restored, and that a node is not started from a copy without the marker.

**Order on build node E (claim `collect`; `build/late-run.sh`, results `/root/collect/late/steps.log`, `done`, then `all-done`):** the crash case's four forms green (dac4d16a), red-a (1081f23c),
red-b (020e1821), then the restored-node cases on 0.7.0 and 0.8.2. The coordinator's condition: all four green on the release's code; with line 257 out the fourth fails at the claims or
objects and the first three pass; with both out the first three fail, and (said before the run) the fourth fails too, at claims and objects, since nothing then withholds the node's id.
The gate record says which protection each form proves, and that the first three do not prove line 257.

**In progress:**
1. **0.8.5's gate, once, on a3921e37** (build node E, claim `gate`, `/root/gate-085/`, branch `gate-085` in `dagda.bundle`): `run.sh gcc check release docs` restarted 04:04Z.
   The first start, on 494e3d1b, was void: a test case built the register provider without the node ids (the collector check and the shared author merged with no text
   conflict and did not compile together). Since then `build/syntax-all.sh` (W= the tree) checks every source file after a merge, before cores are claimed;
   clang and TSan follow as `run.sh clang clang` and `run.sh tsan tsan`. The list of changes went to the coordinator first (`build/changes-085.md`).
   **The gate record must say:** the permission step ran 3 cases and TSan's second run 2, counted by hand (`tools/ci.sh` names them in a filter, and a renamed case
   would pass as nothing run: made a failure in the script after 0.8.5); four cases owe no red run, since 0.8.4 lacks what they call (the three `HeadsReplica` ones and
   `TheRegisterSpacesWithholdEveryNodeEverKnown`); the first pair of wider repair runs and D's first two tries are void, and why; D does not cover a roll with heads on.
   Also: C tried 0.7.1, not 0.7.0, which the live forge runs. The coordinator read the list whole; nothing comes out.
   **Owed before the tag (the coordinator):** the rekey at a read error is settled (accepted). **A crash while a space takes its own author: no test shows claims and objects kept.** `HeadsReplica.ACrashBeforeTheNewAuthorIsRecorded...`
   covers the author record only. **Written, not run yet:** `NodeMaintenance/ACrashWhileSpacesLeaveTheNodesId.LosesNoClaimAndNoObject`, three forms (both spaces cut, the
   tree space only, the register space only), on `feature/author-crash` (local, `build/wt-crash`). It puts the state a crash leaves on the disk back (the old record, half
   a new one beside it); it cuts no power. **Run on build node E (04:22Z):** green on the release's code (6aa40384, 3 of 3). With the node ids not withheld (`crash-red-a`) it stayed
   **green**: the tree space, being open, lists the node's id, and `listed_elsewhere` (register_reachability.cpp:255-256) covers it. With that out too (`crash-red-b`) 3 of 3
   failed at the claims and the objects. So line 257 alone is needed only while the tree space is not open when the collector runs. **A fourth form does that**
   (`BothAndTheTreeOpenedLate`, the tip of `feature/author-crash`; red branches now 1081f23c and 020e1821). Queued on build node E behind the restored-node runs
   (`build/late-run.sh`, results `/root/collect/late/`, claim `collect`), with `TheRegisterSpacesWithholdEveryNodeEverKnown`. Expected: green; red-a fails in the fourth form
   and that case; red-b in all. Red on the real code: no tag. Then tell the coordinator, the first red-a's green included.
   **The tag's conditions (the coordinator):** the gate whole on a3921e37; the crash case green; both red runs failing at the claims or the objects, not earlier. The crash
   case goes into the tagged tree: a tag later than the gate's commit may differ in tests, notes and LLMS.yaml only, and it gets the list of files. The gate record says
   that no process was killed and no power cut, that 494e3d1b never had a release build, so this gate is the first to prove the collector's and the shared author's mends
   together, and names both suites with their counts, none skipped for want of the fixtures.
2. Then: merge to main and develop (CHANGELOG.md conflicts), tag, push to both servers, the packages, stage, report. At the tag check the limits in the notes again
   (packing 128 MiB, extents 1 to 128 MiB, claims 1 to 1,000,000 a batch).
   At staging the coordinator wants: the path, sha256s for both architectures, the gate's counts with the 3 and the 2, and whether the step by hand after a restore is
   still "not tried" in the notes as shipped. If its runs end before staging and change the text, change the notes only.
3. **The restored-node runs** (build node E, claim `collect`, `/root/collect/crash/`, running since 04:22Z): below.

**Two findings, by reading, no run yet, both with the coordinator (2026-12-11, from Ilmarinen's question); for 0.8.6, tests first, then the design to it:**

- **A restored node loses acknowledged writes (0.5.0 on). First in 0.8.6, ahead of everything there (the coordinator).** It reuses commit numbers its peers have seen;
  `accepted_head_is_ancestor_locked` (heads/replica.cpp:923-935) takes its head for an ancestor by the clock and drops it, silently, while it has made fewer commits
  since the start than after the backup. Cure: the author design (with the lease records); for 0.8.6 a smaller guard, its design to the coordinator before code.
  It must cover: commits acknowledged before any peer's head is seen; the new number already past the old one, so two commits bear one number; what a majority
  commit's evidence says when the peer drops the head.
  - **Design drafted: `TODO/2026-12-11-restored-node.md`.** The node sees that its files are a copy (a file that holds its own inode and birth time) and takes a
    new author before its first commit; clocks stop deciding ancestry where history can. Its "to check" list and the red run come before it goes out.
  - The design must also say (the coordinator, from Ath's inode numbers): the sign the host gets that this node was restored and took a new author, per space or
    per node, readable after a restart, and what it means for commits already acknowledged; when it can come at the earliest, and whether a host can ask at start if
    its peers' heads have been seen (`caught_up` with `peers_compared` is the likely answer; Dagda refuses no commits); whether the host's values stay byte for byte
    the same when the node's commits are written again under the new author.
  - Red test written, syntax checked, not run: `feature/restored-node` (local, `build/wt-restored`), three `HeadsReconcile.ARestoredNode*` cases
    (3 commits against 1 must fail; 1 against 1 and the `author-chain-broken` step are expected to pass).
    The same commit on `restored-070`, `restored-082` (syntax checked against their own headers) and `restored-050` (not checked: no Dannan 0.12 headers here), all in
    `build/restored.bundle`; worktrees `build/wt-r070`, `wt-r082`, `wt-r050`. `heads/sealed_file.h`, which gives a space's directory, is the same file from 0.5.0 to 0.8.4.
    **Queued on build node E behind the crash case** (the same script and claim, results in `/root/collect/crash/`): the fix branch, then 0.7.0, then
    0.8.2. On each the first case must fail and the other two pass. 0.8.5's gate goes before it: stop the script if the gate is cleared and no other cores are free.
    0.5.0 is not in it: that tree needs Dannan 0.12 (the `dagda-probe` images on build node C have it).
  - **Prove the step by hand** on 0.7.0 first (Ilmarinen's way back), then 0.8.2 and 0.5.0, each with its own directory layout: an older copy restored, the loss
    seen without the file, none with it. After the 0.8.5 runs in hand; it holds neither the gate nor the tag. Until it passes 0.8.5's notes say "by reading, not
    tried". Then tell the coordinator, Ilmarinen (it waits for the 0.7.0 result; it has the steps that make the loss certain: peers down, 20 commits against 1) and Ath.
  - **Promise to Ath: a head's clock never loses an author's entry** (its merge deletes by it). Nothing drops one today; no change that does lands before Ath is told.
    Ath is to decide coverage through `clock_covers` only, and is sent the new clock form before it lands.
- **Asked by the coordinator (2026-12-11), for after 0.8.5's tag: a check of a stopped store before an upgrade.** Macha 0.98.0 and Ilmarinen 0.1.1 (from 0.7.0)
  need it: a refused start has already changed the store (pack tails, accounting, markers). Not started; nothing of it goes into 0.8.5.
  - In dagda-tools: the same checks as open, through the same code (layout, markers, packing limit, all three journals decoded, read errors); names every refusal and
    every cut with its bytes; reads no objects, opens read-only, makes no lock file, refuses if a daemon holds the store; exit status says would open, would open but
    cut, would refuse, could not tell; runs beside an older installed libdagda without replacing it.
  - Tests first: one store for each refusal, compared file by file before and after the check, then really opened, so check and open are shown to agree.
  - To check, Macha's reading of 0.8.4: `dagda-migrate --write-manifest` copies the claims journal's frames undecoded (manifest.cpp:1291), so it passes a journal open
    refuses (sealed_journal.cpp:156, from retention.cpp:301), and it reads every object; `--dry-run` may leave lock files.
  - **Owed to the coordinator at the tag:** its size; whether open's checks come apart from its writes with open unchanged; whether it can be built on 0.8.5's own
    code; a simpler way if there is one. Its preference: second in 0.8.6, after the restore guard, or a release of its own if small.
- **Owed to the coordinator once 0.8.5 is tagged and staged, before the repin to Dannan 0.15.0:** the answer on the hybrid clock, written:
  `TODO/2026-12-11-hybrid-clock.md` (check its line numbers at the tag, then send). Registers alone are ordered by a stamp. **Manannan's case is so:** the stored head's stamp
  never reaches the clock, and the node acknowledges writes that no peer takes until the wall catches up, with a debug line only. It goes beside the restore guard in 0.8.6,
  design first; open: whether such a commit is refused, which needs a way to write the registers again under right stamps.
- **A state older than a register space's tombstone window can bring removed keys back** if the node has commits its peers never saw (before it stopped, while cut off,
  or before it caught up). A head the peers' clock covers is dropped and revives nothing. The same for a running node cut off that long. After the repair of what
  nothing names. The design must say: what a node with a wrong wall clock does; that nothing of the old node's own commits is deleted and the operator is told which
  space, how old and what to do; that nodes all equally old start normally.
  Draft: `TODO/2026-12-11-tombstone-window.md` (the common base cannot answer it: its tree is not kept; the cure is
  each register naming its writing commit, in the change of stored form; 0.8.6 gets a notice only. A recommendation, not yet sent).
- Leases have no such fault today: no product code removes a name, so no epoch starts again (read; the draft's section on leases). It is a condition on the lease records'
  change: a name taken out must not let its next taker start at an epoch given out before.

0.8.5 states both limits (notes, restore.md, registers.md); its scope stays closed.

**After it, in order:**
- **0.8.6:** repair of what nothing names, DATA and CONTROL (last section; draft
  `2026-12-11-repair-unnamed.md`; the survey's cost to the coordinator before the fix is built); the
  truncation bound for a node never idle; the way out for claims under a node's id, with counts (last section), **on a condition** (the coordinator,
  2026-12-11): the design first shows that no claim a commit to a non-register space made is released when nothing names its object, the space not
  open or without a usable head there included (`listed_elsewhere` skips such a space; today the known nodes clocked at zero cover it). Tests first:
  no owner, one register space and another space with DATA claims, nothing of the other released or swept; the same with it not open; the same on a
  node restored from an older backup. Each runs with the other space writing under the node's id, as in a store 0.5.0 made, and is seen to fail once
  with the known nodes' clocking taken out (`register_reachability.cpp:257`) and nothing in its place; a random author, whose claims are never
  released, is the second case. If the design cannot show it, the rule stays out; a status key for both owed counts;
  **damage in the middle of a journal refuses** (draft: `TODO/2026-12-11-journal-damage.md`; to the coordinator first: after a power cut a later unsynced frame can be on the disk and an
  earlier one not, which is an ordinary crash and must open; show where the journal syncs, refuse only for damage before something synced; the damaged
  trie node taken for a tear, `ledger/object_trie.cpp:449`, goes with it); then the stuck holder's stale survey (`availability.cpp`: it surveys again
  only when the peers change, a peer's used space shrinks, it loses something or its inventory is rebuilt). To answer for Ilmarinen: a debt that
  cannot be recorded is only logged and the write stands; still so for both kinds (`note_owed`, `note_control_owed`). Should the evidence say it?
- **No attempt of a commit stamped after its deadline (Lir's need, by the coordinator, 2026-12-11), in the first release after 0.8.6 that touches
  commits (DurableStore's).** Lir's reading is right, and the first attempt is open to it too: `Context::Heads::commit` (`context.cpp:411`) answers
  the caller at the deadline while the work still queued or waiting on the space's mutation lock goes on, and `Space::commit_path`
  (`heads/space.cpp:369`) is never told the deadline. More than a check: the deadline has to reach `commit_path` (a parameter of `Space::mutate`
  and `mutate_delta`), checked before each attempt's stamp, after the test that finds an earlier attempt accepted. Test first, stepped clock: an
  attempt due after the deadline is not made, the caller gets today's answer. Goes with G8's typed reason for a commit that never started.
- DurableStore with `feature/clock-growth`, its own release on Dannan 0.14.x (Mimir's live nodes hold every key in memory and Dannan 0.15.0
  restarts all three at once). Ath's lone-node read ships with it, or alone if it is held up. After it, measured first: 7.4 syncfs a commit and
  joining concurrent commits (Lir's measurements, `lir/build/ci/stall/`, and "The 25 ms" in its `TODO/2026-12-11-joined-claims.md`: the calls rise
  with the tree nodes written, 8 for one new register and 3775 for 5000 in one commit, not with the commits).
- Lease records, head clock and author rule, in one change of stored form; Manannan's pair; 0.9.0.
- With G8's typed reason: a commit whose deadline passes before it starts never runs, yet its evidence says it may yet land (in 0.8.5's known limits).

**Hosted CI is green** on main (run 48677444745) and develop (48677478037), and so is `deb` (48677561229), 2026-12-11.

**For the maintainer, at 0.8.5's staging:** sign and upload it; drop the `pull_request` trigger; a number of holders asked for
per commit; range erase as a general feature.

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
comes from the head held, never the number reserved. That a head is kept before a peer is sent it is checked in the code. The pure clock
(`dagda/heads/clock.{h,cpp}`) is written with its tests (syntax checked, not built); next the fence's (epoch, author, tag). Left for later: tests
through the real exchange of a wiped store and of a chain that cannot be fetched. It ships in the leases' change of stored form.
**Gaps found for Ath (2026-12-10):** no range erase on a tree; `Space::changed` works the whole difference out again each
page; a register space's collector pass walks its whole tree. Ath is told. The fourth, a delta past the 128 MiB message
limit lost to peers, was wrong and is withdrawn with Ath and the coordinator: a delta is kept only when smaller than the
full record (`heads/space.cpp:450`, `heads/exchange.cpp:1121`), which in a register space is the head alone. The lease space's
record holds all its entries and could pass it: bounded on `feature/lease-records` (below).
**For the maintainer's next round of questions, range erase (Ath's decision 41: a large erase is atomic):** one change
whatever its span, in the tree update and the delta, composing with upserts in one commit. The fold shows the caller's
merge the erase as a change, with its range and side; a key is otherwise judged on its own, as today. The commit and
delta cost log n and two edges; the fold and the collector still grow with the span, outside the commit, which Ath
accepts. Ath needs no special rule for a write beside a range erase: judged per key is right for it. Not promised until
answered; Ath builds on a fake meanwhile and deploys large truncates only on its release.
**Extent sizes that differ between nodes:** a node is to take a peer's larger object instead of refusing it (Open items), before
Ath deploys. Agreed with the coordinator, not in 0.8.4. Written on `feature/extent-sizes`; its three tests seen failing without the
code, and with it the store's tests pass (build node E, release, 22:43Z: 183 passed, 1 skipped as root). Left: the whole suite.
**Branches, part of every merge:** the forge holds every commit GitHub does; a branch merged on both servers, squashed ones
after a check, is recorded by name and tip in COMPLETED.md, then deleted on both. The squash-merged ones were done on
2026-12-10; `feature/repair-bound` and `feature/replicator-rounds` are kept, not proved landed.
**The design is:** `TODO/2026-12-10-lease-records.md` on
   `feature/lease-records` (worktree `build/wt-lease`, pushed). Each record carries the dot of its commit and the head's clock
   judges a deletion, so a release leaves the table at once; one epoch floor for the table keeps any epoch from being reused;
   an epoch for a name with no record is set at commit; the bound refuses a new name, never a fold.
   **State (the branch's tip, syntax checked, nothing built or run):** the fold, the commit rules, the codec, the tests (the two through the
   contract and the real exchange among them), the fuzz corpus, the changelog and the guide (all but the fence) are written; so is `heads/clock.{h,cpp}`, used by nothing yet. Two faults of our own found
   on 2026-12-10 and closed there: 65,536 of the longest names come to 270 MB, past the 128 MiB a message may be, so a new name is also
   refused past 16 MiB of entries (`LeaseSpace::has_room`); and the list of unconfirmed claims kept a lost claim's name for ever.
   **Next:** build and run `HeadsClock.*` and the lease tests when cores are free (each rule seen failing with it taken out); then the clock's users, the fence's (epoch, author, tag) and the ledger's rule, best after
   DurableStore has brought `feature/clock-growth` in. Then Lir is sent the design: it builds nothing on leases for wills until then.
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

**1. 0.8.4 is tagged (54bdcb1f, 2026-12-10)**, on main and develop, both servers; Lir's heal test 10 of 10. The record is in COMPLETED.md. Left:
- amd64 packages: live on apt (run 48677561229), see above. Hosted CI on main and develop: report both runs to the coordinator.
- **0.8.5, before DurableStore (the coordinator, 2026-12-10):** branched from the 0.8.4 tag, two things only: repair's credit fix
  (`feature/repair-credit`) and the collector's fix. Gate once on the final commit: check, release, clang, TSan. Lir's heal test only if head
  convergence changes. DurableStore then goes on top. The coordinator has the answers on repair (below); it waits for the runs' figures.
  **The 8 of 9 was the case's fault (2026-12-11):** it left `store.extent_size` at 1 MiB, and a store refuses a pushed object past its extent: 26
  pushes to one node, none landed (`/root/gate-084/credit-diag`). With the stores' extent right the fix reaches 9 of 9 (`credit-diag-extent`). Folded
  into the branch (c4193c24) and told to the coordinator. **The old code with the right extent (`credit-red-extent`, build node A,
  2026-12-11): 6 of 9 in both cases, and stuck:** no pass ran at all, 307 of 307 s at 1 MiB and 100 KiB/s, 160 of 160 s at 16 MiB and 3 MiB/s,
  each refused for credit of one extent. To work out for the notes: what would free it, and from which speed and window it starts. A cluster of nodes with different extents does this on real nodes: `feature/extent-sizes`.
  Read, not traced: pushes and pulls share one queue, a push past the bank stops the whole step, pulls included, and the survey is not asked again when
  a peer pulls the object itself, so the holder keeps a stale list until an inventory or membership change, or a restart. Told the coordinator
  (2026-12-11), with: 8 of 9 is one lacking node, so "never sticks at one extent" is not to be relied on until the runs are read.
  **A second repair fault, ours (read, 2026-12-11; test written, not run):** a pass ended complete with objects still waiting on a retry (a pull a
  peer promised to send, a deferred push, a failed pull), so `Repair` rested and no pass looked at them until an event or a new list. Live nodes run the
  same `pass()`. Fixed on `feature/repair-credit` (local): `RepairResult::retry_in`, and a resting repair wakes then. Test:
  `StoreRepair.ARetryLeftWaitingWakesRepairWithNoEvent`; it must be seen failing without the `repair.cpp` and `distributed_store.cpp` change.
  Not the cause of 8 of 9.
- **The release branch:** `release/0.8.5` (`build/wt-085`, from the 0.8.4 tag, local): both features squashed, changelog by hand, version, LLMS.yaml
  (`versions: ["8"]`, the faults that remain, checker passes). Not built. It holds the two branches as they are now: a change on either is brought
  over. Next, when the runs pass: the figures into the changelog, then the gate with `build/gate-085/run.sh` (as `/root/gate-084/run.sh`: a bundle
  `dagda.bundle` whose branch is named `gate-085`), the 3 permission cases as nobody, docs, tag, debs (`build/gate-085/deb-in-trixie.sh`), amd64 by `deb`.
- **The collector's fix:** `feature/collector-check` (`build/wt-collect`, on the 0.8.4 tag, local). Both faults need an object past the grace whose
  claim has not arrived. Written: the register spaces' stamp covers every usable head (a head this node cannot read makes the inventory incomplete),
  and both sweeps ask whether the inventory is superseded before each delete, the CONTROL one outside the owner's epoch, and end deferred.
  - Tests: `LedgerCollector.AHeadArrivingDuring...` (two), `NodeMaintenance.ASecondHeadAtTheSameGenerationMovesTheRegisterStamp`,
    `AHeadDuringANodesSweep.KeepsWhatTheHeadNames` (child and sibling; the head is stood once the DATA gate has opened, with no claim made).
  - Running (2026-12-11): red then green on build node E, `/root/collect/out` (`collect-run.sh`), with a scratch measurement (`MEASURE` lines, branches
    `collect-measure` and `collect-red-measure`, never merged): the stamp's cost with 1, 16 and 64 spaces, and the inventories built over 20
    concurrent commits. The figures go to the coordinator before the design is settled. Guide, changelog and contract wording are written.
  - What no check can close: an object past the grace may go before the head that names it again arrives at all. Name only bytes just written or still named.
- **To ask the maintainer:** sign and upload 0.8.5; the `pull_request` trigger; holders on a commit (Lir's and Aonbharr's, below); range erase (above).
- Waiting on it: Mimir, Ath, Lir, Ilmarinen 0.1.1. **Install hold:** neither 0.8.3 nor 0.8.4 on a Pi itself until the coordinator lifts it.
- Open, not the cause: a peer that missed an ask stays set aside for `dead_after` (30 s) after the heal (`_stalled_until`), so the first
  push after it is refused here. Should an answer clear it?

**GitHub CI** (the maintainer, 2026-12-10: "There absolutely should be Github CI. But it should work properly"; the order is
the coordinator's `github-ci-order.md`). The latest runs on develop and main passed; the old failures were the heal test
(above), a test race fixed in 0.7.1 and a compile error fixed in 0.8.2.
Written, not run or pushed: `build/wt-ci`, branch `feature/ci-packages` (a745a8c): `ci.sh` and `ci.yml` install Dannan's
package at the exact pin, for every job but `sanitizers`, which stays on a source build until a sanitized Dannan is
packaged (0.16.0). After the 0.8.4 tag: run the jobs' commands in a trixie container on a claimed Pi (docker is on
build node C), merge to develop, and report develop's and main's runs to the coordinator.

**2. In progress: DurableStore** (`2026-12-01-acceptor-store.md`; its last two sections are what was settled with
Mimir). On the 0.8.x line, Dannan 0.14.1. Branch feature/durable-store, worktree `build/wt-durable`, not pushed; the
gate commit 5fc3567e is merged into it (dcfdda09, not built), `feature/repair-credit` still to come. The
code is written and its 21 tests (`AgreeDurableStore.*`) pass on build node B (release build, 2026-12-10), the three for the
damaged last write seen failing without the note. The whole suite with them: 1340 ran, 1337 passed, the 3 permission cases
skipped (rerun them as nobody). Dannan has the results of the note and the listing
test, and Ilmarinen the restore test's. Dagda 0.8.x does not use `dannan::agree`; Dannan's `recover()` fix is in 0.15.0. **It merges after the
0.8.4 tag** (the coordinator). It now holds 0.8.4's first candidate (d9b486c2; merge 5fc3567e too) and `feature/clock-growth`, merged
2026-12-10, conflicts in docs only, syntax checked, not built; so what is left is its suite and squashing it onto develop. Values: Mimir now wants 512 MiB (Redis's limit), in place of 256 MiB; the format allows it.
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

- A node cannot go back below 0.8.0 after owing a CONTROL copy, even paid. The changelog is corrected. 
- Status does not publish the two owed-copies counts, so an operator cannot see when the next node may be taken. Add
  `dagda.store.owed` and `owed_control`: written with their tests on `feature/owed-counts` (syntax checked, not built). For
  DurableStore's release, with the page.
- **Docs gate, found 2026-12-10:** 0.8.4's docs step failed on two undocumented options in `store/availability.h`; fixed in
  1d9ab558 (comments only) and the step passes. The gate reads only the headers listed in `docs/CMakeLists.txt`, so a branch can
  pass with a new header unread. The headers each branch changes are now listed (durable: `agree/durable_store.h`,
  `ledger/retention.h`, `store/messages.h`; credit: `store/repair.h`; extent: four; lease: four), and their public declarations
  need comments before those releases: durable's, repair.h's (on feature/repair-credit) and the lease headers' are
  written, each checked against the code, and those three branches pass docs-check.py; extent's other four are written too, and it passes
  once repair.h's comments reach it with the credit branch. Check from `build/` with `python3 docs-check.py wt-<name>` (the Mac's Doxygen, a second).
- The upgrade page is written on `feature/durable-store` (`docs/guide/upgrade.md`, listed, docs-check passes). No test runs two
  versions together, and the page says so.
- It carries the re-claim step Ilmarinen was given: a holder calls `Claims::retain` with `Scope::every_node`
  under the dot of the commit that first named the index. `Scope::everywhere` stops at
  `metadata_write_copies` nodes despite its name; its comment now says so, and the name stays (renaming it breaks callers).
- A CONTROL claim answered `held_here` true with nothing named when it had dropped an object it could not fetch. Fixed on
  `feature/durable-store`: `ClaimEvidence::unheld` names them. Syntax checked, not built or run; its case in
  `context_test.cpp` is still to be seen failing on the old code. The owed counts are merged there too.
- Decided: the owed-copies journal is not compacted when its last CONTROL debt is paid. It would only serve going back below
  0.8.0, and the guide says to use the backup.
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
  **Aonbharr asks the same (its G9, 2026-12-10):** an upload answered as durable can lose its register entry with the one node that took
  it. It wants the choice per commit, the count in the evidence, and "stands here, short of the holders" apart from "refused". It is told
  the recommendation and no release. A confirming node holds the head and the tree's nodes, not the DATA named (placement answers for that), and only
  nodes that keep stored copies count, so an edge member does not. With it, a fault in SimStore that leaves a commit unfinished: there is none.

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
- **Extent size** (small; before Ath deploys; not in 0.8.4). Nothing makes nodes agree on `extent_size`, and a peer refuses (413) an object
  larger than its own. Design, what assumes one size, and the tests to write: `TODO/2026-12-10-extent-sizes.md` on `feature/extent-sizes`
  (pushed, worktree `build/wt-extent`). Three tests written at 1cba1021: repair's push past the bank, an object past its
  class's budget, two nodes of different extents. All three were seen failing, each for its own
  reason (2026-12-10). All the code is written after them, the pulls included (the largest object each node may answer with is kept in its state and advertised), syntax checked. Every test, the guide and the changelog are written too. Left: its first build and the store's tests (running on build node E, `/root/extent-red`), then the suite.
  - **Decision (2026-12-10):** the arbiter keeps its refusal of what a class can never hold, because a test moved from Macha pins it. The
    store's one way in, `store::admit_data`, charges such an object the class's whole budget instead.
  - **Decision (2026-12-10):** repair owes only for an object started past a full bank. What pulls in flight cost past the credit stays
    forgiven, as today: charging it would slow a rejoin, and needs its own measurement.
  - **A fault of the releases, proved by a red test (2026-12-10): repair never pushes an object that costs more than its credit can
    bank**, and pushes nothing queued behind it. The cost is the size times the owners lacking it, the bank the larger of an extent and five
    seconds of the link, capped by the window and the transfer pool. **Narrower than first said (read from the code):** it needs two or more
    lacking owners and a small bank (16 MiB extents, two owners: a link under 6.4 MiB/s or a window under 32 MiB). Every node queues in one
    order (fewest copies, then id), so owners that repair pull the object themselves and it clears; it lasts only where the lacking owners
    cannot or do not pull (maintenance off, no device, the reference not known there), as in the red test, where only the writer repairs.
    **Decision (the coordinator, 2026-12-10, replacing the release of its own): it ships with DurableStore**, if a test of three nodes that all
    repair over slow links sticks on the released code, so 0.8.5 is back on. The release notes
    say how a node shows it: `repair.gate.last` is credit and `repair.gate.credit` rises while the copies stand still and
    `repair.last_credit_bytes` stays at the full bank.
    Branch `feature/repair-credit`, 3c99e501 on the candidate, worktree `build/wt-credit`: the fix, and tests for its four
    conditions, the three nodes, and owners that do not pull (the red test).
    **On the released code all five fail (build node A, release, 2026-12-10), the three nodes too: 6 copies of 9 after 307 s of repair's time.** By
    the code it is for good while the cluster is quiet, which corrects the above: a node asks its peers again when they shrink, when membership
    or its inventory changes, not when they gain (`AvailabilityService::refresh`), so one whose owners have pulled the object still counts it owed twice
    and waits. An ordinary commit changes the inventory, so a cluster being written to gets past it by steps: slow when busy, stuck when idle.
    **On the fix (8622b18a, build node A, release) all five pass, and `StoreRepair.*` with them: 96 passed, 1 skipped (a permission case, root).**
    Added since, 4374009f: the three nodes at 16 MiB extents over 3 MiB/s (Ilmarinen's links), run on the fix and the old code on build node A:
    `/root/gate-084/credit-live-{green,red}`. **It fails on the fix (8 of 9); see 0.8.5 under "Resume here".**
    It starts where size x lacking owners passes the bank: the larger of an extent and five seconds of the link, under `max_window_bytes` and the
    buffer pool less four extents. Two lacking owners and 16 MiB: below 6.4 MiB/s, or any speed with a pool under 96 MiB.
    A new object's first spread does not go this way: prompt replication sends the second copy, and from 0.6.0 the owed-copies thread the rest.
    Repair's push is left with copies lost later, objects from before 0.6.0, and debts whose record was lost. Say so in the release notes.
  - Also there at equal extents: the arbiter refuses for ever what is larger than a class's whole budget (`data_work.cpp:155`).
  - The maintainer set the largest piece of Ath's first volume at 1 MiB, to be measured. Ath is told: supported, every node set the same,
    not gated, and G1's cut undecided.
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

## Repair covers only what something names (found 2026-12-11, by reading; no test yet)

Two holes, one fault of ours; no host is to register a provider or make claims to get round it.
- **DATA:** the survey drops every id no provider lists and no register's `refs` names (`ledger/availability.cpp:74`, `:98`).
- **CONTROL:** survey, pushes and pulls are DATA only (`store/availability.cpp:122`).

What does bring an object back: the owed-copies thread; the claim walk (`ledger/claim_walk.cpp`, DATA and CONTROL), where this node
claimed the object and kept its state; a foreground or read-ahead read, at best effort, into the cache and not the store where
a block cache is on; and `ensure_local`, which returns true only once the store holds it. Neither read nor `ensure_local` claims.
So a node that lost objects and state together (Ilmarinen keeps both under one directory) does not refill. Commits do claim
(`Space::claim`, `heads/space.cpp:490`, from `introduced()`); the earlier note here that Ilmarinen makes no claims was wrong.

**0.7.0 against 0.8.4, by reading, for Ilmarinen 0.1.1.** The claim walk, repair's step and the claim store are the same files. The
survey differs only in how it calls its peers. The owed-copies journal gained CONTROL debts in 0.8.0, so a node returns to
0.7.0 only with `control_owed_count` at 0. New for a host without a provider: since 0.8.1 the collector runs where a register
space is open. With no provider it sweeps no CONTROL, and DATA only if claimed here and fully released. The owed thread's DATA side is the
same; CONTROL is better (what an offer or claim missed is owed and paid).

**Fault in 0.8.1 on: two spaces sharing an author lose live data (by reading, 2026-12-11; no test yet).** The release clock is by
author alone (`heads/register_reachability.cpp:173`), and a claim does not say which space made it. In 0.5.0, the first with register spaces,
a new space wrote under the node's id, so a register space and a tree space of one node share an author, and an upgraded store
keeps its author file (`heads/replica.cpp:366`). The register space's clock then releases the tree space's claims, on every node
that holds them, and the DATA goes after the grace. Spaces first written by 0.5.1 or later are safe. Decided by the coordinator: the fix goes
in 0.8.5 if the test shows the loss, whatever version the live stores began on. It asks every host which version made its stores.
Which hosts (answers 2026-12-11): Ilmarinen no (stores by 0.5.1-19); Manannan no (by 0.6.1, register spaces only); Macha no, by
reading (heads off, so no space of Dagda's and the owner alone is asked); no store at Ath, Kvasir, Lugh, Aonbharr, Mimir. Lir and Louhi to
answer. The lease space, one on every node with heads on, claims nothing and is not counted.
The mirror, in every version: a provider's clock that lists an author another space also writes under releases that space's claims
(`ledger/union_reachability.cpp:121`; 0.5.0 asks the provider alone). The fix covers both directions.
Asked of the fix by the coordinator: it holds for existing stores as they are, matches by space (Aonbharr and Ath will have many register
spaces a node), and is tested with a store 0.5.0 wrote, with a provider, and with heads off.
To establish: whether anything claims again a live object wrongly released.

**The coordinator's rulings (2026-12-11):** (1) the log line at open goes in 0.8.5: it names the space, says in plain words what it means, and
is tested on the store 0.5.0's code wrote; (2) the mirror is covered, its own test red first; (3) 0.8.5's notes say how a host finds a wrong
release (walk its heads, check each object is there), and whether anything claims it again; (4) **new, it decides Macha's install:** read what
changed from 0.5.0 to 0.8.2 for existing data (`ledger/retention.cpp` first, then the claim store, the journal, every stored format): does a
0.5.0 store open unchanged, is anything released or pruned that 0.5.0 would keep, can 0.5.0 open it again after; a provider registered and
heads off. Order: the collector tests, 0.8.5's fix, then (4), or (4) while a test runs. Ilmarinen 0.1.1 waits only for the own-authors test
and 0.8.4's arm64 packages: tell the coordinator as each is done.

**A count of 0 does not make a return to 0.7.0 safe (Macha found it, 2026-12-11; confirmed by reading `ledger/owed_copies.cpp`).** Paying a
CONTROL debt appends operation 4 and the journal is rewritten only past 1,024 frames (:88, :151), so operations 3 and 4 stay in
`ledger/owed-copies.bin`; 0.7.0 refuses any operation but 1 and 2. For 0.8.5: rewrite the journal when the last CONTROL debt is paid, and at
open when none is owed but such frames are there (a crash or a failed rewrite, and stores 0.8.0 to 0.8.4 left). Test first: the journal
opened by 0.7.0's own code, seen to refuse, then to open. Correct the advice: `docs/guide/objects.md:72`, `CHANGELOG.md:112`, LLMS.yaml if it
says so, 0.8.4's notes, `build/answers-after-083.md`. Until then, by hand and untested: no writers, both owed counts 0, stop the node, move
the journal aside. Ilmarinen 0.1.1's rollback rests on it.

**Notes for the next steps (2026-12-11, 01:30Z).**
- **0.8.4's arm64 packages were built and lost.** Tag 0.8.4 in trixie on build node A: 1261 passed in the package build, lintian clean, installed. The copy
  out of the container then failed and the script hid it: that machine's Docker maps the container's root to a user that may not write to
  root's directories. Before any package run: make `out/` writable to it, prove a write before the build, and never hide the copy's error.
  Not built again (the coordinator). The script for 0.8.5 is mended: `build/gate-085/deb-run.sh`, sha256s inside and again after the copy.
- **Runs.** build node E: `feature/shared-author` is now cd99148e (tests) and e6ac3a01 (fix), `feature/owed-journal` 0987fa07 and 4442a98e, both local;
  outputs `/root/collect/{author,journal}`. The first author run did not compile (an unbraced assertion); nothing was tested by it. build node A:
  `/root/gate-084/credit-{retry-red,retry-green,red-extent}`.
- **The coordinator accepts the five points and 0.8.6's way out, and the journal's second fault is in 0.8.5's scope.** One store opened by each version
  in turn is enough if one process cannot hold a mixed cluster; the notes say which was run. 0.8.5's notes also say: going back to 0.8.1 to
  0.8.4 brings the author fault back; going back to 0.7.0 needs nothing owed, and how an operator reads both counts. (No status key carries
  them: a host reads `owed_count()` and `control_owed_count()`; an operator reads the open's two lines, `N objects still owe copies` and
  `N CONTROL debts still owed`, neither when nothing is owed.)
- **0.8.6, one case added to the narrower rule, test first:** a register space is opened, or a peer whose head lists the id comes back, after the owner
  has begun to release. No release made on the old view may be possible where that head still needs the DATA; if one is, say what stops it.
- **Macha's reading, 0.5.0 (13ae9ff5) to 0.8.2 (9b6a42c7): finished and sent (2026-12-11), from the diffs, no test yet.** With a provider
  registered and heads off: a 0.5.0 store opens unchanged; nothing is released or pruned that 0.5.0 would keep (no register space open, so the
  union passes everything to the owner; the one new collector condition applies only with no owner and keeps more); 0.5.0 can open it again by
  its formats, and ignores `owed-copies.bin`. New refusals at open: a journal frame that decrypts and cannot be read; a pack threshold, extent
  size or claim batch past its limit. A release clock drops zeros before it is written. The store 0.5.0's code wrote tests it, back to 0.5.0 too.
- **0.8.6 also gets a status key for both owed counts**, with the count and bytes of claims kept per node id (the coordinator).

- **Macha 0.98.0 goes out on 0.8.5 (the coordinator, 2026-12-11), after its own upgrade test.** So this must pass before 0.8.5's tag: a store
  0.5.0 really wrote, an owner registered, heads off, collector passes past the grace, then opened by 0.5.0 again. 0.8.5's notes get, for
  who comes from 0.5.0: the two cases in which opening is now refused, limits as numbers and what an operator does (pack threshold at most
  128 MiB, `local_format.h:70`; extent size 1 byte to 128 MiB, claim batch 1 to 1,000,000 ids, `store/messages.h:83,86`; a journal frame that
  decrypts and cannot be read); and that 0.5.0 ignores owed copies. One node on 0.5.0 beside 0.8.5 is tested before the gate.
- **The probe, how old stores are really written (designed, not written).** Apt has libdagda-dev 0.5.0, 0.7.1, 0.8.0 and 0.8.2 (arm64), each with its own
  `dagda/test/fixtures/cluster.h` installed (the same file from 0.5.0 to 0.8.4) and its own Dannan (0.12.4, ..., 0.14.1). So one source,
  `build/probe/probe.cpp`, compiled in a trixie container against each version's packages and against 0.8.5's build, run in turn over one
  kept directory (`Cluster(kept, dead_after)`). No old version is built. Steps: (A) heads off, owner: 0.5.0 writes DATA and CONTROL under
  the node's id; 0.8.5 opens, passes past the grace, nothing named or ahead of the clock is lost, what was let go goes; 0.5.0 opens it again.
  (B) a tree space beside a register space: 0.5.0 writes; 0.8.2 loses the piece on a copy of the store; 0.8.5 keeps it and logs each space once.
  (C) after 0.8.5: 0.8.2, 0.7.1, then 0.8.5 again over the same store. The cases are those of `node_maintenance_test.cpp` on
  `feature/shared-author`. The three debs are in build node E:/root/collect/probe/debs.

**Lir's truncation, closed (2026-12-11): no fault of Dagda's.** The test writes on node 1 and watched node 0, which takes commits in batches: 246, 248 and
218 records in the failing runs, under the 256 at which history is cut. Why 0.8.2 never failed is not shown. It holds nothing in 0.8.5.

**Our own fault, in every version:** truncation is skipped on a busy pass (`node.cpp:1033`), so a node whose foreground never rests for
`foreground_quiet` keeps all its history, with no bound. Wanted: past some multiple of the threshold it runs busy or not. Which release: to
ask the coordinator.

**The shared author's fix, settled (2026-12-11; replaces the proposal (a) to (c) above; on `feature/shared-author`).** Read for it: a release clock
entry of 0 releases nothing (`ledger/retention.cpp:59`), and the union takes the lower of two clocks, so one entry of 0 covers the mirror too.
1. `heads::RegisterReachability` takes a function for the nodes known (`Nodes::roster()` and this node). With a register space open, `release()`
   clocks at 0: every node id it has seen since the process started (the roster drops an absent node after `dead_after`, so the set is kept),
   and every author listed by a usable head of an open space that is no register space, where a register space's clock lists it too. The
   authors withheld are found in `release_head()` and are part of its digest, or a published release would outlive a node's return.
2. `Replica::leave_node_author(node)`, called by `Space`'s constructor: an author record under the node's own id takes a fresh author, the node id
   kept among the past ones. It only looks when the record is not the node's (nothing is loaded or created), and runs before any commit, so
   nothing is in flight. Without it point 1 would keep every later claim for ever: growth with no removal. `Space` logs it, naming the space.
   So the log line at open says a space wrote under the node's id until now.
3. What stays for ever: claims made before the upgrade under a node's id, each bounded by what was written then. Say so in the notes.
4. Not covered: a node absent since this node started, whose other space is not open here, sharing its id with a register space open here.
The tests' shared author is then made so: open, write the author record, commit (the load is lazy), stop, start, and let the collector pass.

**Rulings by the coordinator (2026-12-11, second set).** (1) 0.8.5 is the next version any host moves to; 0.8.4's running arm64 build is let finish,
staged and reported, and goes on apt with 0.8.5; no new 0.8.4 job. (2) 0.8.5's scope is closed: repair credit, the retry wake-up, the collector with
shared authors and the mirror case, the log line at open, the owed-copies journal rewritten at the last CONTROL debt and at open. (3) The truncation
bound goes in 0.8.6 (test first: foreground work that never pauses, history stays under the bound), unless Lir's figures show it is why its test
fails on 1d9ab558, then in 0.8.5; that cause is known before 0.8.5 is tagged. (4) Moving `owed-copies.bin` aside is not published until Ilmarinen's
rehearsal has shown it; the docs say a return from 0.8.0 to 0.8.4 to 0.7.0 is not supported once a CONTROL debt has existed. (5) The full list
of 0.8.5's changes goes to the coordinator when its head is fixed, before the gate.

**The shared author, the coordinator's five points (answered 2026-12-11, by reading; 1 to 3 to be tested before the gate).**
(1) The fresh author is persisted by a file replace before the space finishes opening; add a test of a crash before that replace.
(2) `heads/replica.cpp` is the same file in 0.5.1, 0.7.0, 0.8.2 and 0.8.4, and 0.5.0 reads the same record, so a return goes on under the new
author. On 0.8.1 to 0.8.4 the old fault returns with it; 0.5.0 to 0.8.0 have no collector over register spaces. Open one store with each
in turn. (3) Nothing checks a claim's author against the nodes known, so old nodes take the new one; an old collector reaches only what a
register clock lists. Run a mixed cluster if one process can hold it, or say it was not run.
(4) and (5), **proposed for 0.8.6:** while a register space is open, whatever an owner claims under a node's id stays for ever, past and future,
so Macha must open no register space before 0.8.6 (its move to Ath would). Way out: withhold a node's id only while a register space lists it,
or while this node cannot show its head of that space is up to date; otherwise the owner answers alone. Claiming again and retiring is
needed only where a register space really wrote under the id, which no known store has. With it, a count and bytes per node id: a claim
names no space, and the count needs a walk of the claim ledger, so not at open.

**The owed-copies journal, a second fault (found 2026-12-11, in 0.7.0 too):** a compaction with nothing held wrote no `.next`, so its rename failed and
the journal grew for good after about 512 debts owed and paid one at a time. Same mend, same branch; the coordinator is told.

**0.8.6, decided by the coordinator (2026-12-11)**, ahead of DurableStore because it decides whether a replaced node gets its data back.
Test first: no provider, three copies, one node replaced with an empty disk, repair alone brings back every DATA and CONTROL object;
state kept and state lost. Likely fix for DATA: where nothing can say what is garbage, everything held counts; cost not known. Draft for
CONTROL: each node pulls what its inventory names and it lacks (`ControlObjectFetch::pull`), with no new message. Open: whether
CONTROL's copies are every member or the object's set, and its pace, as it is outside the DATA credit.
