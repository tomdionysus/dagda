# Claims owed to peers are journalled (item 9)

Ruled by LDC, 2026-12-25: a durable debt, not a strict claim before the answer, and the debt is the member's (B). The five conditions are in
`TODO/ACTIVE.md`, item 9. Branch `feature/owed-claims`, worktree build/wt-peerclaims, on 1468f9db9.
Status: the class is built and tested (8584dfb21, 20 of 20 with g++, one run; its cases were written with it, not seen red).
Nothing calls it yet. The four reds of `SimStore` are queued on build node C (`claims-run.sh`). The heads half of the interface is declared
with its reds (2150ccc24, syntax checked only). The wiring is at the end of this file.

## What the reading settled

- **Repair's copies get no claim (condition 4).** The ledger's `retain_batch` is reached in the store only from
  `retain_data_here` (distributed_store.cpp:1002), `retain_on` (:3376) and the server's claim handler
  (storage_server.cpp:449-468). `put_on` makes none, so neither does repair's push or pull, the owed pass
  (`settle_owed`, :2246), `catch_up` (:2190) or prompt replication. So the journal must cover their copies too.
- **A majority commit's evidence counts nodes that hold the commit and the tree nodes it added**
  (docs/guide/registers.md, "A commit that outlives its node"). It says nothing of DATA copies or their claims.
  Read in the guide; `MajorityOffer Exchange::` (heads/exchange.cpp:946) is still to be read against it.
- `retain_control` with scope `every_node` already journals what it falls short of, as `ControlDebt`s (:3921-3937), but
  only once it runs, which is after the answer; `note_control_owed` logs a failed write and goes on.

## The shape: owe the member (B, ruled by LDC, 2026-12-25)

A durable mark, "this member is behind on claims", written before a commit's answer. On the member's return this node
walks its own claims ledger and makes the claims on what the member holds. Entries by object are kept only for objects
this node does not hold itself. The size follows the number of members, so one away member never stops writes.
Copies placed by repair, the owed pass, catch-up and prompt replication carry the claims the placing node's own ledger
holds for the object (`RetentionStore::claims`); accepted, with a forced red.

LDC's conditions on it, all before the 0.9.0 tag:

1. The mark is durable before the acknowledgement: a crash shows a mark with no acknowledgement, never the reverse.
   Idempotent: a second commit while the member is away writes nothing new.
2. The walk is bounded per step, has a deadline, resumes after a restart from where it stopped, and clears the mark only
   when finished. Forced: a restart mid-walk, then the walk completes and every claim is on the member.
3. A commit while the walk runs is neither lost nor restarts the walk: claimed directly, or covered by the walk. Show
   which, forced.
4. A retired member's mark is cleared. One that rejoins under a new id is a new member, owed nothing.
5. The entries by object keep the refusal at their bound. Say how they can reach it in practice; a status line has the count.
6. The guides describe B and keep A under "Rejected", with the cliff as the reason.

The five first conditions (`TODO/ACTIVE.md`, item 9) stand, read against B: a red for each loss path, no drop anywhere.
The debt is made in `Space::claim`, before `accept_locally`, and for a merge before `publish_commit`.

## Rejected: A, a journal entry for each object

Live objects named while a member is away add up until it returns or is retired. 32 MiB is about a million ids, and at
the bound every commit on the node that owes a claim is refused: one absent member stops writes.

## The reds

- (a) and (d): written, ccea64e1e, `SimStore.AClaimOwedToAHolderThatWasAwayOutlivesTheWritersRestart` and
  `SimStore.AClaimOwedToAHolderThatWasAwayIsMadeWhenItReturns`. Local syntax check only: not built with g++, not run.
- (b), written (b013ae76b), `SimStore.AClaimWhoseAttemptFailedIsMadeOnceThePeersCanBeReached`: as (d), but the peers stay up and listed
  (`dead_after` 600 s) and node 2's messages to them are cut (`block(2, 0)`, `block(2, 1)`); the commit answers, the
  attempt ends unmade, the link heals, and both peers must come to hold the claim.
- Repair's copy, written (b013ae76b), `SimStore.ACopyRepairPlacesOnANewMemberIsClaimedThere`: two members found and commit a register that names an object; a third joins for the first
  time, so it is owed nothing (condition 4), and a maintenance pass places a copy there: that copy must be claimed.
- (c) and the crash case need the mend's interface: they come with its declaration. The two cases that pin the drop
  (heads_space_test.cpp:768, heads_exchange_test.cpp:1367) change to no drop and a refusal; neither is deleted.

## The mark, designed (2026-12-25)

A new class in ledger/, beside OwedCopies and built as it is (a SealedJournal under the node-local key), held by
`DistributedStore` and reached from `Space::claim` through `ClaimBarrier`. One record for each member other than this node:

- **Waiting**, or **walking** with a cursor (class, id) and a flag `again`. Durable. No record: nothing owed.
- In memory beside it: `outstanding`, the commits whose direct claims on the member have not ended, and `missed`, set when
  one of those attempts failed, and set at open for every record found.

Rules:
1. A commit that claims, before `accept_locally` (a merge, before `publish_commit`), marks every agreed member but this
   node: no record, write waiting; waiting, write nothing; walking, write `again` if it is not set. Then `outstanding` rises.
   So a second commit writes nothing while a member is away, and one write a pass while it is walked (conditions 1, 3).
2. The replicator claims directly, as today. A failure, or a member not present, sets `missed`.
3. The owed pass, for each member present: `outstanding` 0 and not `missed`, clear the record. That is lazy, at the pass's
   pace, so a run of commits writes the mark once. `missed`: walk.
4. A walk goes over this node's claims, DATA then CONTROL, a bounded batch a step within a deadline. It asks which of the
   ids the member holds, and claims those under their own dots. The cursor is written after the batch it covers.
5. At the end: `again` not set, clear. Set, and every direct claim since the pass began landed (same process, not
   `missed`), clear. Otherwise a further pass from the start. The pass in hand is never restarted.
6. A member no longer agreed: its record is cleared (condition 4).

A crash between the mark and the acceptance leaves a mark with no commit: a walk that finds nothing to do.
An object the member does not hold is skipped: whoever places its copy there later gives it the placer's claims.
**A gap to tell LDC:** the placer may itself still lack the claim. Its copy is then unclaimed until the next claim: kept
for ever where the member never claimed it, never lost by this rule alone. The walk of a third node may have passed already.
Entries by object (condition 5): a commit that brings an object this node does not hold, claimed on a node present.

**What 0.8.6 leaves (seen, 2026-12-25).** In the upgrade journey's copy of the stopped 0.8.6 cluster, `two-named-120` was held
by all three nodes and claimed on a and b alone; c's copy had no claim, live or released. After the upgrade a and b let go
of theirs and c's copy stayed. So the gap is in the released version, on a healthy cluster, and an upgrade carries it over.
Proposed, to put to LDC: a store opened with claims and no journal (its first open on 0.9.0) marks every agreed member as
behind, once. The walk then claims every copy that something still claims elsewhere. It does not reach a copy whose
claims were all let go of before the walk: that one stays until 0.10.0's rule for orphans.

## The class (8584dfb21)

`ledger::ClaimDebts`, dagda/ledger/claim_debts.{h,cpp}, tests in test/ledger_claim_debts_test.cpp, modelled on `OwedCopies`.
It holds the attempts too, under the one lock, so a commit that finds a mark and writes nothing cannot race the pass that
clears it. The local claims are made before `owe`, always: that is what lets a walk cover them.

- `owe(members)` -> ticket. After the local claims, before the acceptance. No record: write waiting. Waiting: nothing.
  Walking: write `again` if unset. The ticket joins each member's outstanding set. One sync.
- `landed(member, ticket)`, `failed(member, ticket)`: the ticket leaves the set; a failure sets `missed`. A ticket not in the
  set changes nothing (a walk covered it, or the member was retired since).
- `next(member)`: no record, nothing. Waiting with nothing outstanding and not missed, clear, nothing. Waiting and not missed,
  nothing yet. Waiting and missed, write walking from the start, `again` unset, and empty the outstanding set and `missed`:
  every commit marked so far has its claims in the ledger already, so this walk covers it. Walking: the cursor.
- `advanced(member, cursor)`: durable, after the batch it covers.
- `finished(member)`: `again` unset, or set with nothing outstanding and not missed: clear. Otherwise waiting.
- `retired(member)`: the record goes, its outstanding set with it.
- At open: `missed` is set for a waiting record and for a walking one with `again`; a walk resumes at its cursor.
- Entries for objects not held here (class, dot, id): written with the marks, walked after the ledger, dropped together once no
  member has a record. Bounded; at the bound `owe` refuses by name and the commit is refused. In practice: a cluster larger
  than the write copies, whose commits name objects held elsewhere only, with a member away for long.

## The first open of an older store (LDC accepted, 2026-12-25)

A store opened with claims and no record of debts marks every agreed member behind, once. Forced cases: a real 0.8.6 directory opened on
0.9.0 is marked and the walk makes the claims; a second open marks nothing new; a crash in the middle of the walk resumes. The mark
must be tellable from a record that is empty because nothing is owed: `ClaimDebts::begin(members)` marks them all and writes a last
frame that says so, which compaction keeps; with that frame there, `begin` changes nothing. Copies whose claims were all let go stay until 0.10.0; docs/guide/upgrade.md says so.

## The wiring, from reading the code (04:05Z; no code yet)

Line numbers are build/wt-peerclaims at 8584dfb21.

- **Where the member is marked.** At the end of `Space::claim` (heads/space.cpp:674-725), after the local claims and before
  `accept_locally` (:641); for a merge, before `publish_commit` (heads/exchange.cpp:1376-1389). A node-local space owes nobody.
  `ClaimBarrier` (heads/space.h:267) gains the call, `OwedClaims` (:289) carries the ticket, and `ClaimDebtsFull` refuses the
  commit by name.
- **No drop in memory (red c).** `queue_owed` (space.cpp:999-1008) keeps its byte bound, but what does not fit becomes `failed` for
  its commit's ticket: the walk makes those claims. The same for an attempt that throws (exchange.cpp:1882). `owed_dropped`
  then has nothing to count: it goes, or stays zero with a test.
- **Landed or failed, for each member.** `retain_on_peers` (heads/spaces.cpp:43-57) ignores both results today. `retain_control`
  names who failed (`given_up`), not who was absent. `retain_data` with a deadline claims on `write_copies` holders at most, so a
  member that holds a copy and was not chosen, or was away, has not landed: only a member on which every id it holds was claimed has.
- **How the replicator makes them (decided 2026-12-25).** For each member the ticket names, side by side: absent, `failed`; present, it is
  offered the CONTROL graph and claims it, is asked which of the DATA ids it holds, and claims those: all made, `landed`; anything else,
  `failed`. Only the DATA ids then found on fewer than `write_copies` nodes go through `retain_data`, which places them again. So every
  holder is claimed on, not `write_copies` of them, and the usual commit costs one question and one claim a member, as now.
  What does not fit the queue in memory fails its whole ticket: `ClaimDebts` gains `failed(ticket)`, for every member.
- **The walk's step** goes into `owed_loop` (store/distributed_store.cpp:2289-2316), which `on_roster` already wakes. It asks
  `have_objects` or `have_control_objects` first: the claim handler refuses a whole message if one id is absent
  (storage_server.cpp:461-467). It needs a bounded public scan of the ledger, the private `scan_locked` (ledger/retention.h:181).
- **Claims are made under their own dots,** and the ledger keeps the dot, not the writer, so the walk claims as this node, as the
  commit's own claims do.
- **Copies placed with no claim:** `put_on` for a peer (:1654; from :2201, :2279, :2682, :3490, :4226, :4253) and repair's push,
  whose landing is a completion on the executor (:5004-5016): the claim after it must not block there.
- **A copy this node places on a peer (decided 2026-12-25).** The peer is marked behind before the bytes go (`owe({peer})`: one write
  a pass, nothing while it is marked), and the id joins a bounded queue in memory. When the copy lands, the owed pass claims it on the
  peer under every dot this node's ledger holds for it. A failed claim, a full queue or a restart becomes a walk. Not a walk for
  every landing: a long repair would then walk the whole ledger without end.
- **A copy repair pulls (decided 2026-12-25).** The puller asks the node the bytes came from which claims it holds on them, records those
  in its own ledger, and only then stores the copy, all in the store's job, never in the completion. No answer: the copy is not
  stored and is tried again as a failed fetch is. So no pulled copy is stored with the question unasked, and a crash between leaves a
  claim with no copy, which the clock that releases it takes away. It needs one new message, `object_claims` (ids in, dots out,
  control lane); 0.8.6 and 0.9.0 never meet, so nothing old hears it. Rejected:
  - the server marking the puller behind when it serves the bytes: it cannot tell when the copy is stored, and a walk may pass first;
  - the puller claiming under a dot of its release horizon: a dot its own ledger has already seen removed adds nothing, and no
    horizon exists while there are several heads.
  A forced red of its own: the red for repair's copy (seed 74) may be placed by a push or a pull, so there is to be one of each.
- Tests' own barriers that change with the interface: `ScriptedBarrier` (test/fixtures/heads_space.h:220), `HeldPeersBarrier`
  (heads_exchange_test.cpp:1323), `PeersRefuse` and `PeersHang` (heads_reconcile_test.cpp:932, :973). A third case pins what a commit
  owes and in what order: heads_space_test.cpp:750.

## The heads half (2150ccc24: declared, its behaviour still to write)

- `OwedTicket` (heads/space.h) is held by each `OwedClaims`, moves and does not copy, and goes to `ClaimBarrier::leave_to_walk` unless it
  was `settled()`. Reason: whatever becomes of a commit's claims (past the bound, a throw, a stop, a commit never accepted), the debt
  goes to the walk by construction, not by each path remembering to say so. Today `leave()` does nothing: that is the red.
- `Space::claim` answers `OwedClaims`. The mend calls `owe_peers(dot, elsewhere)` at its end, only where something was claimed and never
  in a node-local space, and gives `leave()` its body. `StoreClaimBarrier` turns `ClaimDebtsFull` into HeadsNotReady with
  `Space::owed_full_refusal`. Every DATA id not held here is in `elsewhere`, those the parent carried too.
- Status: `claims_owed_dropped` becomes `claims_left_to_walk`: commits left to the walk past the bound, nothing lost.
- Those past the bound are let go outside `_owed_mutex`: leaving one calls the store.
- The cases, in heads_space_test.cpp: `ThePeersAreOwedAfterTheClaimsHereAndBeforeTheCommitIsAccepted`,
  `ACommitWhoseDebtCannotBeRecordedIsRefusedByName`, `AnAttemptOnThePeersIsSettledOrLeftToTheWalk`,
  `WhatACommitOwesThePeersIsItsClaimsInOrderAndTheNewestHead`, and `OwedClaimsPastTheirBoundAreLeftToTheWalk`, which was
  `...DropTheOldest` (tell LDC of the new name). In heads_exchange_test.cpp `ClaimsOwedToSlowPeersStayWithinTheirBound`; in
  heads_reconcile_test.cpp `AMergesClaimsOnPeersAreDeferredIfTheyFail`. All are expected red.
- The walk needs no new ledger scan: `next_retained` with `claims` steps through it, one short lock an object.
