# Tests that rely on repetition or timing (read-only review, build/wt-develop)

Rule: a test runs once; a race is shown by a forced interleaving. delete_stress_test.cpp is skipped (handled separately).

## Relies on repetition

### A. Hammering or N iterations

| Test | file:line | Race it is meant to catch | Forced replacement |
|---|---|---|---|
| HeadsReconcile.ConcurrentReadsDuringDivergenceProduceOneReconciliation | heads_reconcile_test.cpp:595 (threads :616) | Two concurrent converged() calls on a diverged space each run a reconciliation, which makes two merges. | Hold the first reader at a stage hook inside the reconcile (Gate), start the second reader and confirm it is waiting on the in-flight reconcile, then open the gate; expect one merge. |
| HeadsReconcile.TwoNodesFormingAtOnceConverge | heads_reconcile_test.cpp:1371 (spin start line :1385-1399) | Two nodes commit from the same base at once and must fork, then merge into one history. | Hold each node's commit at a stage hook after it has read its base and before it publishes (one Gate each), confirm both are entered, then open both; the fork is then certain. |
| HeadsReconcile.NodesSeekingDifferentCopyCountsForkAndMerge | heads_reconcile_test.cpp:1432 (threads :1440) | The same fork, on nodes with different copy counts; plain threads and nothing pins that they fork. | The same two-gate hold as above, so both writes certainly fork before the merge is checked. |
| HeadsReplica.ADeltaChainReusesABoundedMaterializedHead | heads_replica_test.cpp:1228 (8 readers :1254-1265) | Concurrent misses on one head must share one reconstruction; sequential readers pass the same counts. | A hook in the materialization holds the first computing reader (Gate) until the other seven are counted as waiting on the in-flight computation, then release; expect 1 reconstruction. |
| HeadsCommit.MutationsGoOneAtATimeAndACommitHoldsNoReader (second half) | heads_space_test.cpp:629 (4 writers :645-656) | Writers queued behind a held commit must each commit once, none lost; `done == 0` is read before they can have started, and nothing proves they queued. | Before opening the gate, wait until four writers are entered at a mutation-entry hook or counted as waiting on the mutation lock. |
| LedgerReferenceCounts.TotalsAreReadWholeWhileTheCensusSetsThem | ledger_reference_counts_test.cpp:262 (reader loop :272, 59 updates :283) | A status read sees half of a reset (entries and extent_count from different updates). | A test seam inside ReferenceCounts between storing the two totals runs totals() there (or holds the writer at a Gate while the reader reads); red without the lock. |
| LeaseKeeperTest.ConcurrentTakersLeaveOneStanding (not on the known list) | lease_keeper_test.cpp:256 (8 callers :262-269) | Takers racing for one vacant lease must leave exactly one standing; the interleaving of joins is left to the pool. | Hold every taker at the records' join (a gated MemoryLeaseRecords) until all eight have proposed, then release them in a set order. |
| LeaseFence.ConcurrentActionsNeverLowerTheFloor (known) | lease_fence_test.cpp:94 | 8 threads x 2000 admits. | Already listed elsewhere. |
| LeaseKeeperTest.OneKeeperDecidesFromManyThreads (known) | lease_keeper_test.cpp:293 | 8 threads x 500 decide(). | Already listed elsewhere. |
| LedgerObjectTrie.ASnapshotIsFrozenThroughWritesAndRewrites, threaded half (known) | ledger_object_trie_test.cpp:542 (readers :576-597) | 4 readers loop while 30 rewrite rounds run. | Already listed elsewhere. |

### B. A sleep or timed wait orders the threads

| Test | file:line | Race it is meant to catch | Forced replacement |
|---|---|---|---|
| StoreDataWork.ACreditWaitSurvivesGenuineContention | store_data_work_test.cpp:71 (sleep 150ms :84 against a real 400ms window) | A release inside the no-progress window resets it and the waiter is admitted. | Use SteppedTime as the siblings do: wait until loader_waits == 1, advance under the window, release, then expect admission. |
| StoreDataWork.ACreditDeadlineIsOnTheInjectedTime | store_data_work_test.cpp:93 (wait_for 50ms :99) | The deadline is computed on the waiter's thread; if that thread starts after the advance, the deadline moves and the case goes red. | Compute the deadline before starting the thread, and wait until loader_waits == 1 before advancing. |
| StoreDataWork.ControlWorkIsAdmittedWhileDataSaturatesTheDevice | store_data_work_test.cpp:235 (waiter :243, real 300ms timeout, EXPECT_LT 100ms :249) | Control is admitted while DATA is waiting; nothing confirms the DATA waiter waits before try_control runs. | Wait until io.stats().data_waits == 1 before try_control; put the waiter's timeout on stepped time. |
| StoreDataWork.AWaitingControlRequestIsServedBeforeData | store_data_work_test.cpp:275 (data waiter :287, reset :288) | The freed slot goes to the control waiter and not to the DATA waiter beside it; the DATA waiter may not be waiting yet when the slot frees. | Wait until data_waits == 1 before data_a.reset(). |
| StoreDataWork.StoppingRefusesEveryWaiter | store_data_work_test.cpp:300 | stop() wakes a waiter that is already waiting; "before or after" is left to chance, so each run covers one path. | Two pinned halves: stop before any wait, and stop after control_waits and loader_waits each read 1. |
| DistributedStore.ACancelledPutFailsEvenWhenACopyLanded | store_distributed_store_test.cpp:244 (sleep 300ms :255) | The cancel arrives after the local copy landed, while the put waits on the held peer. | Set the cancel flag once gate.wait_for_entries(1) shows the peer's put held, not after a sleep. |
| DistributedStore.ConcurrentReadersShareOneFetchAndBuffer | store_distributed_store_test.cpp:886 (sleep 20ms :920, code says "it has no signal to wait on") | The second reader joins the fetch in flight and does not start its own. | Add a joined-fetch counter or read trace in the store, and wait until it reads 1 before opening reply_gate. |
| DistributedStore.AReadHoldsItsClassMemoryUntilTheLastReaderLetsGo (cancel step) | store_distributed_store_test.cpp:1017 (wait_for 200ms :1063) | A cancel ends a loader read that waits for memory; the read may not be waiting yet when the flag is set. | Wait until the memory ledger reports one loader waiter before setting the flag. |
| StoreClaimLocks.AControlClaimInProgressHoldsTheSweepsCheckBack | store_distributed_store_test.cpp:2108 (wait_for 200ms :2127-2128) | The sweep and a peer's claim block on the held stripe; neither is shown to have reached it before the claim lands. | Expose the stripe's waiter count (or a hook on contention) and wait for 2 waiters before retain_batch. |
| NodeSeams.AStopWhileCompactionWaitsForTheWalkComesThroughAndTheNextRunFinishes | node_seams_test.cpp:617 (wait_for 100ms :635) | The stop wakes compaction while it waits for the accounting walk; it may still be short of the wait when the stop is requested. | Wait for a trace line or stage hook saying compaction is waiting for accounting before request_stop(). |

Real clock with no thread ordering (noted, not counted): NodeLocalMaintenance.CpuElsewhereShrinksTheCredit sleeps 20ms (node_local_maintenance_test.cpp:339) for credit to accrue on the steady clock, on one thread. Some tests check that a call did NOT finish within a bounded wait after a Gate has fixed the state (Node.AStopWhileTheStoreOpensWaitsForTheOpenWhichEndsRefused :289 at 500ms, StoreDistributedStore.MachasFormsSeekWriteCopies :1839 at 300ms) or check an upper bound on latency (HeadsExchange.RepairStalledOnASilentPeerDoesNotBlockLocalWrites :854, HeadsSurvey cases). These can only pass falsely on a slow host; they cannot go red falsely.

## Seeds

Every mt19937 in the files asked about has a fixed seed and builds deterministic model data on one thread:

- ledger_object_trie_test.cpp: 11 to 19, 21, 22, 23, 18. The one exception is the reader threads at :581 (seed 100+r, fixed), which belong to the known threaded case.
- fixtures/ledger.h: takes the caller's generator and seeds nothing itself.
- ledger_reference_counts_test.cpp: 23, 29, 31, 41. The generator at :264 builds ids on the main thread only.
- ledger_held_ledger_test.cpp: 21, 31, 32, 33.
- scale_test.cpp: 1, 7.
- ledger_trie_diff_test.cpp: 22, 23, 24.
- lease_claimed_collection_test.cpp: 5, 7.
- store_local_store_test.cpp: 1.
- ledger_trie_union_test.cpp: 25.
- ledger_availability_test.cpp: seeded with ids.size(), which is deterministic.
- heads_replica_test.cpp:2777 and heads_replica_bytes_test.cpp:965: 9153011.
- heads_reconcile_test.cpp:379: 2026.
- heads_census_test.cpp:116: 34.
- bench_heads_test.cpp:275: 7 (a disabled benchmark).
- lease_fence_test.cpp:101: seed t, fixed per thread, in the known threaded case.

Values that vary per run but are not mt19937: NodeId::random() makes node ids and dots in heads_reconcile_test (new_dot :196), heads_replica_test and others. Which sibling hash is greater, and so which wins a merge, changes from run to run. The tests read it through min/max, so the assertions hold either way, but each run covers one ordering. Pinning those ids would make each case cover one ordering, the same one every run.

Round loops:

- store_repair_test.cpp: the `pass < N && !done` and per-round loops (:409, :420, :881, :970, :3499-3512, :3843) are bounded, sequential progress steps or one round per batch. Deterministic.
- heads_tree_test.cpp: :396 (a fixed LCG, seed 99) and :628 (a fixed xorshift) are model-based change sequences. Deterministic.
- store_storage_pool_test.cpp: :960 and :967 are a single-threaded has() baseline that prints a BENCH line. Deterministic.
- heads_census_test.cpp: :117 is a model sequence on seed 34. Deterministic.

None of these loops is repetition for a race.

## Forced or incidental (one line per file)

- store_data_work_test.cpp: FORCED (stepped time plus wait_until on arbiter stats): AWaitWithNoDeadlineIsReArmedByAnyRelease, AWaitWithNoDeadlineFailsAfterAWholeWindowWithNoRelease, ACallersOwnDeadlineIsNotReArmedByARelease, AHundredYearWindowDoesNotOverflow, ASlotWaitWithNoDeadlineEndsAtTheWindow, TheForegroundReserveHoldsAndALoaderIsServedBeforeSpeculation. The other five are under B.
- heads_reconcile_test.cpp: FORCED: AMergeDoesNotWaitForAPeerToTakeItsClaims (Gate), CollectorBesideAFold x2 (TreePause hook), ASameGenerationSiblingNoticeTriggersReconciliation (stage-hook Gates). Three cases are under A.
- node_test.cpp: FORCED (startup_stage or trace Gate, stepped time), all four threaded cases.
- heads_replica_test.cpp: FORCED (WriteHold): ACheckpointWriteHoldsNoReader, AJournalCompactionHoldsNoReader. One case is under A.
- fixtures/sim_nodes.h: INCIDENTAL. The world thread plus a stopper thread. run_paced paces the fixed-seed World to real time, so the schedule is not fully deterministic (its own comment says "racy until Dagda's threads run on the world's schedule").
- heads_exchange_test.cpp: FORCED (Gate on a stalled message type plus SteppedTime), all five threaded cases.
- bench_heads_test.cpp: INCIDENTAL. Three DISABLED benchmarks that assert nothing.
- node_local_maintenance_test.cpp: FORCED: AReloadDoesNotWaitForAMaintenancePassInProgress (stage Gate). The 20ms real-clock sleep is noted under B.
- maintenance_steps_test.cpp: INCIDENTAL. In ATurnKeepsThePeerReadingItBeganWithWhenAsked, a load thread reads until telemetry shows it, and the turn is ordered by wait_until on paced_by.
- ledger_held_ledger_test.cpp: FORCED (promises hold the seed open).
- heads_space_test.cpp: FORCED for the holder (Gate). The four-writer half is under A.
- heads_node_test.cpp: FORCED (Gate in the codec, Gate in the edit).
- store_distributed_store_test.cpp: FORCED: ClaimsGoToEveryHolderAtOnce, AClaimPlacesAShortObjectOnEveryHolderItSeeksBeforeItClaims, MachasFormsSeekWriteCopies (interpose Gates), ABatchHoldsOnlyPartOfTheGuardAtATime (held guard plus wait_until). INCIDENTAL: APutReplacesAReplicaThatFailsAtOnce (watchdog bound), ALocalControlObjectIsFoundWithoutAskingAnyone (bounded wait). Four cases are under B.
- sim_store_test.cpp: INCIDENTAL. A thread is started and joined at once, to make a call off the world thread.
- node_seams_test.cpp: one case, under B.
- ledger_reference_counts_test.cpp: one case, under A.
- heads_survey_test.cpp: FORCED (a Gate on the silent peer, wait_for_entries).
- fixtures/store.h: INCIDENTAL. wait_until is a bounded poll on observable state, and barrier_through_window steps time until the barrier returns.
- fixtures/cluster.h: INCIDENTAL. The four-thread io pool.
- context_test.cpp: INCIDENTAL. It starts no thread and only records std::thread::id.
- lease_fence_test.cpp, lease_keeper_test.cpp, ledger_object_trie_test.cpp: the known cases are confirmed, and lease_keeper_test.cpp adds ConcurrentTakersLeaveOneStanding.
