# Head convergence on its own thread (0.8.4)

**The fault.** `Node::maintenance_loop` (`node.cpp:1253`) runs every space's `Exchange::repair_turn`, then the collector, then
`_repair->pass`, whose availability survey (`store/availability.cpp:75`) waits for each peer's trie diff. A peer cut off mid-call
holds that thread for `AvailabilityOptions::call_no_progress`, 30 s, and no space converges meanwhile: 26 s measured from heal to
agreement, where `docs/guide/registers.md` promises 10 s and a pass.

**The fix.** Convergence runs on a thread of its own, `dagda.convergence`, with its own lock. The survey's limit stays.

## What the rest of maintenance assumes about the heads (read in the code, 2026-12-10)

Folds already run beside the collector today: `Exchange::read_base` calls `read_group` on a caller's thread
(`heads/exchange.cpp:1249`), as a mutation does, and a peer's push is applied in its handler. So nothing the collector keeps may
rest on sharing a thread with `repair_turn`, and by reading, nothing does:

1. **An object a running fold is about to reference.** A commit claims what it references before it is accepted
   (`ClaimBarrier::retain_*_here`, `heads/space.h:223`). The collector asks for claims again just before each delete, under the
   object's claim lock (`claim_locks().deletion`, `ledger/collector.cpp:343`; the pool's `gc_step` for DATA): a claim that came
   first keeps the object, and one that comes after finds it absent, so the fold fails and is tried again rather than referencing
   what is gone. Before the claim, an object just staged is kept by its touch (`older_than`, `remove_if_older_than`), the CONTROL
   epoch, and the grace.
2. **Claims released.** `release_unreferenced` releases only dots the sole accepted head's clock dominates
   (`collector.cpp:155-174`). A fold in progress has a dot no accepted head's clock covers. With several heads there is no
   release head and nothing is released.
3. **Tombstones** (`garbage_due`) wait for `metadata_dirty` to be false. That is read once a pass, and a push that lands after it
   is read is already possible. The erasing goes through the owner's own commit, which folds like any other.
4. **The inventory** is rebuilt only when metadata is not dirty, and is never used destructively in the pass that built it. A
   move of any committed generation, or any event, starts the quiet window (`maintenance_gates.h`).
5. **Repair and the survey** read the published inventory, never the heads.

Shown by test too: a collector pass with no grace, run at every point a fold pauses at, removes nothing the fold then references
(`CollectorBesideAFold`). It does not rest on the thread.

## The shape

- `_convergence` (a jthread made where `_maintenance` is, only when `maintenance.automatic`), and `_convergence_mutex`. Lock
  order: `_maintenance_mutex`, then `_convergence_mutex`. The convergence thread takes only its own. `repair_turn`'s one owner
  becomes the holder of `_convergence_mutex`; `metadata_repair()` and `run_maintenance_once()` take it for their turns, so forced
  passes stay serialised.
- The thread runs the turns, then publishes to a leaf: `hold_pass`, `metadata_dirty`, the next `turn_due`, and the event count its
  round began at. Maintenance reads that. Before the first round it reads held and dirty, so nothing is collected before the heads
  were looked at once. A metadata or membership event newer than the published count reads as dirty: the round that would have
  absorbed it has not ended.
- `head_repair` and `history_truncate` stay on maintenance: they take the space's mutation lock themselves.
- `wake_maintenance` wakes both.
- Stop order: every exchange's and the store's `begin_stop()`, the survey's calls cancelled, then convergence joined, then
  maintenance joined, then the collector, then the spaces as today. Nothing convergence uses is closed before it is joined.

## The same fault one level down

Turns run one space after another. `survey_call` bounds a survey at 2.5 s, but the peers set aside are kept for each space, so
one cut peer can cost each space its own 2.5 s: with many spaces, more than the bound. Measure with eight spaces, then either
share what is known of an unanswering peer among the spaces' exchanges, or give the turns a round that a cut peer holds once.

What bounds each wait of a turn on a peer (read 2026-12-10):

- The survey, and the ask for who holds a missing head: every peer at once, `survey_call` (2.5 s) each (`exchange.cpp:955`, `:986`).
  Histories are then imported only from peers that answered.
- A missing tree node: every peer at once, `tree_node_call` at most, the first good copy kept (`BoundedTreeNodeSource`,
  `heads/spaces.h:84`). The unbounded `ControlObjectFetch::pull` is **not** on this path, only its `pull_within`.
- A joiner's checkpoint survey (`recover_from_committed_checkpoints`, `exchange.cpp:1184`): `call_deadline` with the no-progress
  watch, so 30 s for a cut peer, and every other space waits behind it. It must stay complete (a joiner may not form a space that
  exists elsewhere), but incomplete after `survey_call` is the same answer, "waiting", and is tried again. To be bounded.
- `repair_once`'s offers (`exchange.cpp:1476`), one peer after another: a peer that moves nothing for `write_stall` (2.5 s) ends
  `commit_call`, and is set aside **in that space only** for `dead_after` (30 s).
- So one cut peer costs each space a survey (2.5 s) and once an offer (2.5 s), in turn: eight spaces, 40 s for the first round and
  20 s for each after, past the 10 s promised. This is the same fault one level down, and the eight-space test shows it.
- A merge's claims on peers (`retain_on_peers`, `spaces.cpp:39`) were made inside `reconcile`, under the space's mutation and
  reconciliation locks, each bounded only by the store's control call, about 30 s: the first fault again, on the merge's path.
- `repair_unreconstructable_heads` asks with `call` (30 s a peer and head), but on maintenance and without the mutation lock: it
  holds no convergence, and stays as it is.

**Decided: a cut peer is paid for once a round.** A peer that misses a space's survey or offer in a round is passed over by the
spaces after it in that round, as one that did not answer (their runs stay incomplete and are tried again). The next round asks
it afresh, so nothing learned in a split outlives the heal, as a set-aside shared for 30 s would.
The set is `heads::PeersPassedOver`, made by `Node::convergence_round_locked` and passed to each `repair_turn`. A peer joins it when
it leaves a survey or a holder ask unanswered, or when a commit call or push of this turn set it aside. What bounds a round is then
one `survey_call` and one `write_stall` for a cut peer, about 5 s, whatever the number of spaces, and a `founding_survey_call` where a
space is being founded.

**Decided: a joiner's surveys are bounded by `survey_call`.** With a peer unanswered it is not ready, as before, and asks again.

**Decided: a merge owes its claims on peers to the replicator** (`Space::owe_claims`), as a mutation does. The order changes: they
were made before the merge was offered. A peer may then hold the merge before its claims, as it already may a mutation's, since a
peer can pull a head on its advert; and a failure there was only logged. Between the two, the peer's own accepted head protects
what it holds.

The survey's calls join a `contract::InFlightCalls` of `AvailabilityService`'s own, with a `begin_stop()`.
`DistributedStore::ensure_control_local` (`pull`) is in no stop registry either; its callers are `context.cpp:957` and
`repair.cpp:35`, so maintenance could wait in it at a stop: covered the same way (`store/peer_call.h` is the one helper).

**Code state (2026-12-10):** written, with its tests, guide and changelog; built on a Pi and its tests run as below. The gate (check,
release, clang, TSan) is not run yet.

| Run (release build) | Result |
|---|---|
| 0.8.4's own sources, before the fix | the tests for the fault fail, 7 of 11 |
| The fix without `Space::owe_claims` | `AMergeDoesNotWaitForAPeerToTakeItsClaims` fails |
| The fix without the round's `PeersPassedOver` | `TwoNodesThatMeetAgreeOnEverySpaceWhileAThirdIsCutOff` fails: not within 15 s |
| The fix | all 36 pass: the nine split moments, the stop, the collector cases, every `HeadsReconcile` case |

Time of the world from the heal to agreement, with the fix, one run each (the bound is 15 s): a space founded before the split 0.4 to 5.5 s; founded
during it 0.25 to 0.31 s; the second-level test 5.2 s.

`TwoNodesThatMeet...` was wrong twice before it showed anything. It split the nodes a second time without a heal, and a partition adds to
the last, so all three were alone. Then it passed with the part left out, because the fixture calls a node dead after 2 s and a dead node
is asked nothing: it now keeps a deployed node's 30 s.

## Tests (in `sim_store_test.cpp`, seen failing on 0.8.4's own sources)

- `AHealConverges`: nine split moments, founded before or during the split, held 0.1 to 6 s, 15 s bound.
- `TwoNodesThatMeetAgreeOnEverySpaceWhileAThirdIsCutOff`: eight spaces, so that a wait each pays in turn shows.
- `AStopDoesNotWaitOutASurveyOfAPeerCutOff`: `_store->begin_stop()` comes after `stop_maintenance()` today, and the survey's
  `call_and_wait` is in neither's registry.
- In `heads_reconcile_test.cpp`: `AMergeDoesNotWaitForAPeerToTakeItsClaims`; `CollectorBesideAFold` (with no grace, and with an
  hour's: a pass at every point a fold pauses at, each in a CONTROL epoch of its own).
- Rewritten: `AMergesClaimsOnPeersAreDeferredIfTheyFail`, and the claims part of `AStopInAMergeGoesThroughAndSetsNothingAside`.
