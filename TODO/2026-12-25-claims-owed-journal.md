# Claims owed to peers are journalled (item 9)

Ruled by LDC, 2026-12-25: a durable debt, not a strict claim before the answer, and the debt is the member's (B). LDC's two sets of conditions are below. Branch `feature/owed-claims`, worktree build/wt-peerclaims, on 1468f9db9.
Status: the class is built and tested (8584dfb21, 20 of 20 with g++, one run; its cases were written with it, not seen red).
The store does not call it yet. The four reds of `SimStore` are queued on build node C (`claims-run.sh`). The heads half of the interface is declared
with its reds (2150ccc24, being run red on build node A) and mended (e2fb59540, syntax checked only). The wiring is at the end of this file.

## The loss, and LDC's first conditions

A commit claims on its own node before it accepts (heads/space.cpp:704, :716); its claims on the peers are queued after the acceptance (:654) and made later by the replicator (heads/exchange.cpp:1875). Four ways they are lost:
- (a) the queue is in memory, so a stop before the replicator runs loses it; (b) an attempt that throws is logged and not tried again (exchange.cpp:1882); (c) past `owed_claim_bytes_max` the oldest are dropped (space.cpp:1003); (d) a DATA claim on fewer than `write_copies` nodes is owed nowhere (distributed_store.cpp:3564) and heads/spaces.cpp:55 ignores the result.
- It costs a copy when the peer has not heard the head for the whole grace with its gates open: an unclaimed orphan with an owner registered; with none, a copy whose older claims are all released.
**LDC's ruling: the journal, not strict claims before the acknowledgement** (LDC tells the maintainer, who may overrule). Conditions, all before the tag:
1. One forced red for each of (a) to (d).
2. No drop anywhere: a journal at its bound refuses new commits with a named reason, and the status says why. `owed_dropped` goes, or stays zero with a test.
   Two cases pin the drop as Macha has it and change with the ruling, not deleted: `HeadsCommit.OwedClaimsPastTheirBoundDropTheOldest` (heads_space_test.cpp:768) and `HeadsExchange.ClaimsOwedToSlowPeersStayWithinTheirBound` (heads_exchange_test.cpp:1367).
Reds (a) and (d) go beside `SimStore.AWriterRestartedAloneKeepsItsDataDebtUntilItsPeersReturn` (sim_store_test.cpp:2406): the peers hold their copies and go away, the writer commits a register whose `refs` name the object, and the peers must come to hold the claim (`claims().retained(data, id)`); for (a) the writer also restarts before they return.
3. The debt is durable before the acknowledgement, shown by a crash case: never an acknowledgement with no debt.
4. Read and answer: what a majority commit's evidence counts; whether repair's copies get a claim. If they do not, the same journal covers them, forced red.
5. registers.md and the durability section of objects.md state the order (claims on peers follow the acknowledgement and are journalled before it) and what the grace then covers.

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

The five first conditions (above) stand, read against B: a red for each loss path, no drop anywhere.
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

## The heads half (2150ccc24 the interface and reds, e2fb59540 the mend)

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

## The store half (decided 2026-12-25 from the code; to write next, in store/distributed_store.{h,cpp})

- **Held** as `std::unique_ptr<ledger::ClaimDebts>` by the node beside `_owed` (node.cpp:525), at state/ledger/claim-debts.bin, whenever there is a
  node-local key, whatever `owed_copies` says; handed over in `Stores`. The owed thread starts for either record. The simulated store's
  fixture needs it too, or the four reds stay red. With no key: as today, tickets are zero.
- **`owe_claims(dot, elsewhere)`** marks `everyone()` but this node. `ClaimDebts::failed(ticket)` is to be added: every member the ticket is still
  outstanding on.
- **The direct claims, `claim_on_members(dot, data, control, ticket)`.** CONTROL goes through `retain_control(every_node)` as now, which also
  places the graph and journals the graph a member away lacks (`ControlDebt`); a member failed when it is in `given_up`. DATA: each member
  present is asked, side by side, which ids it holds, and those are claimed. Ids then claimed on fewer than `write_copies` nodes, this one
  counted, go through `retain_data`. Members with everything made are `landed`, then `failed(ticket)` for the rest.
- **Placed copies, one rule for every push** (`put_on` to a peer, repair's `send_now`, a write's own sends): before the bytes go, where the ledger
  has a live claim on the id, `owe({peer})`. When it lands, the ledger is read again, and a copy with claims joins the bounded queue.
  A commit makes its claims here before it asks the peers, and a landing looks after the copy is there, so one of the two sees the
  other: a write's straggler that lands after the commit's question is covered. A refusal answered by the peer is `landed` (no copy);
  no answer is `failed` (it may be there). Reason: walking for a refusal would walk for ever against a full node.
- **The queue is drained when woken; marks are cleared only on the paced pass** (`owed_retry`), so a long repair does not write and clear a mark
  for each copy.
- **The walk, at the end of the pass:** members present and behind take a step each in turn, until all are done or failed or `owed_retry` has
  passed. A step takes a bounded number of objects from the cursor (`next_retained`, `claims`), asks which the member holds, claims
  them by dot side by side within the claim bound, then `advanced`. A failed step leaves the cursor. `elsewhere` holds DATA alone, so an id
  is enough of a cursor there too.
- **`batched_have_objects` is not used for it:** it answers a silent node as holding nothing, which would pass a walk over it.
- **`begin(members)` is called in the paced pass** once there is a member other than this node, not at open: the roster may not be known at open,
  and beginning with nobody would mark nobody, for ever. A new store is begun too; its walk finds nothing.
- **Retired:** the pass drops the mark of a member no longer in `everyone()`.

### Settled for the walk and the direct claims by a second reading (written: 85cba88b4 the reds, af167467c the mend)

Written in three commits: the commit path and the walk; placed copies pushed; placed copies pulled (`object_claims`).

- `ControlClaim` gains the list of nodes claimed on. `given_up` alone does not tell a peer that was never tried, because the time had gone,
  from one that was claimed: such a peer must be `failed`, not `landed`.
- After `retain_data` for the short ids, the members in its `given_up` are failed too.
- One question answers "which of these does the member hold", for either class, and says nothing when any part of it had no answer
  (`have_objects` by `retention_check_batch_size`, `have_control_objects` by 4096).
- **A walk's step is bounded by ids (`retain_batch`, 4096 at most) and by distinct dots (64), an id's dots never split.** Each dot is one message and
  one journal frame on the peer: bounded by ids alone, a step of thousands of commits' dots could never end within the claim bound,
  and since a failed step leaves the cursor, the walk would stand still for ever. The dots go side by side (`call_all`), bounded by what is left.
- `next_retained` answers claimed objects only; with none left it sets `complete` and clears the cursor. The dots are `claims(class, id).adds`; whether
  `adds` still lists what `removed` covers is to be read (ledger/retention.cpp) before it is used.
- `Stores` gains `ledger::ClaimDebts* claim_debts`; node.h declares the record beside `_owed` (:858), before the store that uses it. The store's
  tests build through the node, not through a fixture of their own.
- Read: `claims().adds` holds only what no release has covered (`release_changes_locked` erases the rest), so the walk claims every dot in it.
- **The retired rule (decided 2026-12-25).** Dannan holds a join in memory until its roster loop flushes it and writes a retirement at once
  (agreed_roster.h:114-117), so after a crash a marked member may be missing from `everyone()` and never have been retired. A mark is dropped only for
  a member this process has seen in the roster and which has since gone from it. One not seen since the start keeps its mark and the status names it.
  Left: a member retired within one pass of a crash or a stop keeps its mark for good. It holds back no by-object entry, and the status names it apart
  (`claims_unknown`), so nothing grows by it. Tell LDC.
- **A member that runs Dannan alone, and a store not open yet, answer alike** (`unrecognised`: the routes are bound when the store opens). The record tells them
  apart: a Dagda advertises in its node's first record (node.cpp:246). A member heard whose record shows no Dagda is not walked. **Decided: its mark stays**, so
  it is walked if it ever runs a store, and it does not hold back the by-object entries. Rejected: finishing its walk (its debt would be lost if Dagda came on there).
- **The by-object entries go as soon as every marked member has them (decided 2026-12-25), not when no member is marked.** A mark clears only at an instant with no
  attempt outstanding; a node that commits steadily has none, so its record would fill and refuse its commits with every member present: growth with no removal,
  our own fault. Each entry keeps the ticket that made it; it goes once that ticket is older than the first one any marked member may lack
  (`ClaimDebts::drop_covered`, called at the end of each pass). The journal is not told: found again at an open, they are only walked again.
  So the bound is reached only with a member that runs a store away, by 2^18 claims on objects not held here (LDC's condition 5). Tell LDC.
- `ClaimDebts*` is the last member of `Stores`, since node.cpp fills it by position.

### The second commit, copies pushed (written: 63716798a red, 05a61c83e mend)

Line numbers are store/distributed_store.cpp at 60d12ec79. The pushes: `put_on` (:1655-1681), repair's `send_now` (:5223-5259), and the two
other places a `put_object` request is built, :1213 and :4477, still to be read.

- **Two helpers.** `owe_placed(peer, id)` before the bytes go: `owe({peer})` where this node's ledger has a live claim on the id, else ticket 0.
  `placed(peer, id, ticket, outcome)` at the answer, never blocking, since `send_now`'s completion runs on the executor: no answer, `failed`;
  refused, `landed`; taken, the ledger is read again, and with a claim the id joins the bounded queue and the owed thread is woken, with none it is `landed`.
  A full queue is `failed`.
- **A landing with ticket 0 whose id has a claim by then** (a write's straggler and a commit between): the owed thread calls `owe({peer})` before it claims,
  since that writes to the device. Left: a crash between that landing and the owed thread's turn loses the claim on that copy. Garbage kept, never
  data lost. Rejected: marking the peer before every push, claimed or not, which puts a sync of the state device on the write path to close it. Tell LDC.
- **The drain** in `owed_loop` on every wake, before the paced work: the queue taken whole, by peer, each peer's ids in steps bounded as the walk's are (`retain_batch`
  ids, 64 dots). It asks `held_on` first, as the walk does, because the claim handler refuses a whole message for one id absent. The body of `walk_step` after
  it has chosen its ids (:2513-2536) becomes the function both use. All made, `landed`; else `failed`.
- **`owed_loop` runs the walk on every wake today**, so a wake for the drain alone must not run it: a mark is cleared on the paced pass or a member's return only,
  or a long repair writes and clears a mark for each copy. The drain has its own due flag.
- **Red:** `ACopyRepairPlacesOnANewMemberIsClaimedThere` (seed 74; node 2 runs the only pass and holds the copy, so it is a push) is red on af167467c by reading;
  it is to be seen red there. To add: a push refused by a full member clears its mark; the queue full, then the walk makes the claim.

**As written (05a61c83e), where it differs from the above:**

- `owe_placed`, `note_placed`, `claim_placed` (the drain) and `claim_step` (what the walk and the drain share). All four push sites use them: `put_on`, a write's
  own sends, `replicate_all` with a deadline, repair's `send_now`.
- **Every answer goes to the queue, and the owed thread reads the ledger.** `ClaimStore`'s reads are declared to wait on the device, so a completion on the executor may
  not make them. A landing with ticket 0 is therefore queued whether or not the object is claimed. The bound is `StoreOptions::placed_claims`, 65536.
- Any reply that is not `ok`, a busy peer's too, is a copy not taken: `landed`. No reply is `failed`.
- Past the bound: a ticket is `failed`; a landing with none names the peer in a set, bounded by the members, which the owed thread marks.
- A pass runs when it is due or a member returns, never for a landing alone.
- **A copy pushed from bytes read elsewhere** (`catch_up`, `settle_owed`, on a node that holds no copy and so has no claim in its ledger) carries no claim. It is the remaining
  gap already told to LDC: garbage kept, never data lost.
- Cases: seeds 82 (a repeated write), 83 (past the bound), 84 (stopped between the copy and its claim). Not covered by a case: a refused push, and the crash window with ticket 0.

### The third commit, copies pulled (settled from the code at 5ab2e7f50; the reds are 2e11afe5e)

Line numbers are store/distributed_store.cpp at 5ab2e7f50.

- **The message.** `object_claims` = 777, `object_claims_reply` = 778 (775 and 776 are the wrap keys'), both on the control lane in any class, DATA claims only. The request is `encode_ids`, at most
  `max_fetch_batch`. The reply: u32 how many of the ids asked are answered, in order and at least one, then for each u32 n and (origin 16, u64 sequence) x n.
  It is bounded by dots (65536 a reply; the first id always whole), and the puller asks again for the ids left, so no object is ever too much claimed to be pulled.
  The server answers from its ledger (`claims(data, id).adds`) under a control slot, busy otherwise.
- **The puller, one helper** `adopt_claims(source, ids, until)`: asks, then `_claims.retain_batch` by dot under `claim_locks().in_batches`, before the copy is stored. True only when
  every id was answered and recorded. It blocks, so it is called from a store job or a caller's thread, never a completion.
- **Who is asked: the node that served the bytes.** `ReadResult::served_by` has it; `FetchDone` (:3519 calls it) is to pass `fetch->served_by` too.
- **The places a pulled copy is stored:** `fetch_many_from`'s job (:4999; one question for all the ids sent), repair's `fetch_one` (:5503; refused = `try_later`),
  `make_local`'s `keep` after `get_remote` (:4744-4747; within the caller's deadline).
- **Bytes from the cache, or kept in passing** (`make_local` :4742, repair's promotion :5737, `_local_copies` with no cache :3581) have no source: every member present that
  runs a store is asked, and the claims of all that answer are taken. None answering while there are such members: not stored. No such member: stored, since nobody can say.
- **A dot the puller has already released** (its head is newer than the source's): the maintenance pass releases every claimed id that is not live under the clock
  (`release_unreferenced`), so a late claim goes at the next pass. The same holds for a pushed copy's claims and the walk's.
- **Reds:** `ACopyRepairPullsOntoANewMemberIsClaimedThere` (seed 85) must be a pull: node 2, whose repair would push, has the claims; assert on node 0's `pulled_copies`.
  One for `ensure_local` on a new member (seed 86). One where the source does not answer `object_claims`: the copy is not stored, and is once it answers.
  store_messages_test.cpp pins the two messages.
- **Repair's promotion from the cache becomes a job** (settled on reading :5715-5765). It is done inside the step now, and asking the members there would hold repair's thread for a
  whole control call for each cached object while one member is silent. So it takes the pull's path: the offer book's fetch, an extent of the window, marked moving, then a store
  job that adopts, stores and lands it. The cache is looked at before `lists.unavailable`, as now. No answer lands as `try_later`: a fetch would have found nobody either.
- **A copy kept in passing** (`LocalCopy`) carries the node that served it, which `finish_fetch` knows, so only `make_local` and that promotion ask every member. Its claims are asked
  for only when it is to be stored as DATA, between the cache's admission and the store's: no DATA credit is held while a peer is asked, here or anywhere else.
- **The setup of every case where node 0 joins last was wrong until a298a8da7** (seeds 74, 82 to 86): `SimNodes` starts every node from node 0, so the other two never met. They now start from node 1. Any red or green of those cases from before it is void.
- **The reds (2e11afe5e, not yet run).** `StoreMessages.AQuestionOfClaimsIsAnsweredForTheLeadingIdsWithTheirDots`; `SimStore.ACopyRepairPullsOntoANewMemberIsClaimedThere` (seed 85) and
  `ACopyAskedForOnANewMemberIsClaimedThere` (86); `StoreRepair.CopiesFetchedManyToAMessageTakeTheClaimsOfTheirHolder`, `ACopyFetchedAloneTakesTheClaimsOfItsHolder`,
  `ACopyWhoseClaimsCannotBeHadIsNotStoredUntilTheyCan` and `ACopyPromotedFromTheCacheTakesTheClaimsOfTheMembersPresent`. The encoders are stubs there. A read answered from the
  cache queues a local copy as well (`enqueue_local_copy`), with no server to name: it asks every member, on the local writer's thread.

**As written (545f9445a), where it differs from the above:**

- **Many dots, one sync.** `retain_batch` syncs a frame for each dot, and a fetch of 4096 small records may bring 4096 dots. `ClaimStore::retain_dots` writes a frame a dot, in
  the format there is, and syncs once. Case: `LedgerRetention.ManyDotsAreClaimedTogether`; it has no red, being new API.
- `record_claims` is one step apart from the asking: it takes a control slot and the objects' claim guard. A failure there is as no answer.
- A named source that is no longer active is as no answer: the copy is fetched again from another.
- Repair's promotion holds an extent of the window and is charged nothing for the link; it is not counted in `pulled_copies`.
- `cache_local` and `hydrate` write only the cache, and ask nobody.
