# Claims owed to peers are journalled (item 9)

Ruled by LDC, 2026-12-25: a journal, not a strict claim before the answer. The five conditions are in
`TODO/ACTIVE.md`, item 9. Branch `feature/owed-claims`, worktree build/wt-peerclaims, on 1468f9db9.
Status: a proposal from reading the code. Nothing here is built or run, and no mend is written.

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

## The shape proposed

1. A journal of its own, `ledger::OwedClaims`: a `SealedJournal`, one frame for a commit's dot, class, writer and sorted
   ids (split past the frame bound), one sync for a commit. Not `OwedCopies`: that has a frame and about 250 bytes of
   memory for each id, and a sync for each id paid, on the path of every commit that adds tree nodes.
2. `ClaimBarrier` gains a call that records the debt, made last in `Space::claim`, so before `accept_locally`, and for a
   merge before `publish_commit`. A commit then not accepted leaves a debt under its dot, as it leaves local claims today.
3. The replicator still tries at once. What it does not finish, or what throws, stays in the journal, and the store's owed
   pass (`owed_loop`) pays it on a member's return and at each retry.
4. A DATA debt is paid when every member of the object's replication set holds the object and its claim. That is
   stronger than the ruling's `write_copies`: a copy past `write_copies` is unprotected in the same way.
5. A debt is void once this node has released the claim (its head covers the dot and no longer names the object), or
   the object is gone everywhere. Without this the journal only grows while a member is away.
6. At the bound, a commit is refused before acceptance with a named reason, and Status says so. `owed_dropped` goes.
7. Copies placed by repair, the owed pass, catch-up and prompt replication carry the placing node's own claims, by the
   dots its ledger holds for the object (`RetentionStore::claims`).

## Open, for LDC

- **A member away for long.** Live objects still accrue debt until it returns or is retired, and at the bound every
  commit on the node is refused. 32 MiB is about a million ids. An alternative with no such limit: owe the *member*,
  not the object, and on its return walk this node's own claims for what it holds; only objects not held here need
  entries by id. To be put to LDC with the answers to condition 4.

## The reds

- (a) and (d): written, ccea64e1e, `SimStore.AClaimOwedToAHolderThatWasAwayOutlivesTheWritersRestart` and
  `SimStore.AClaimOwedToAHolderThatWasAwayIsMadeWhenItReturns`. Local syntax check only: not built with g++, not run.
- (b), (c), the crash case (debt on disk before the answer) and repair's copy: to write. (b) models on `PeersRefuse`
  (heads_reconcile_test.cpp:932). (c) changes the two cases that pin the drop (heads_space_test.cpp:768,
  heads_exchange_test.cpp:1367); neither is deleted.
