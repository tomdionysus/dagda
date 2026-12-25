# Claims owed to peers are journalled (item 9)

Ruled by LDC, 2026-12-25: a durable debt, not a strict claim before the answer, and the debt is the member's (B). The five conditions are in
`TODO/ACTIVE.md`, item 9. Branch `feature/owed-claims`, worktree build/wt-peerclaims, on 1468f9db9.
Status: from reading the code. Nothing here is built or run, and no mend is written.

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

## Open for the mend

- A member that is present needs the mark too: a writer that stops before the replicator runs is loss path (a). To
  write it for each commit and clear it after each claim costs a sync a time, so: set once, kept while commits go on,
  cleared when every claim made since has landed. To be checked against condition 1 (a second commit writes nothing).
