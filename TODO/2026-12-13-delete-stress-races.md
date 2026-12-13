# DeleteStress: the races it was meant to meet, each as a forced case (2026-12-13)

By reading `dagda/test/delete_stress_test.cpp` on develop (equal to 0.8.5). The two cases (`DISABLED_AStormOfDeletesOnABusyCluster`,
`DISABLED_HeldTriesThroughCheckpointsAndRewrites`) stay. By the maintainer's rule (a test runs once; a race is shown by a forced test, red
without its mend and green with it), the name comes to hold the forced cases below. The load cases are kept for a bug hunt only.

**Origin.** Macha's live-a heap corruption: a storm of deletes starting at once on a busy node, while the maintenance thread reads held tries.
Nothing was proven; it was Macha's report of timing only. What the load asserts: every claimed object reads back; every removed object stays gone
once settled; the inventory's count equals the head's.

**Each race below is pinned by a hook or a latch in the code under test. No sleeps and no seeds decide the order.** Before writing any of them,
check for an existing forced case that already covers it; where one exists, the list names it instead.

1. **The instant delete against a claim of the same content.** A writer brings retired content back (`write_batch`'s revival, 1207-1213)
   between the retirement commit and `remove` (1319, 1339). Pin: hold `remove` after it has read the claims, commit the revival's claim, release.
   Expect: the revived object reads back and `remove` reports it kept, not removed.
2. **The collector's sweep against a claim made after the inventory was built.** The data step sweeps on an inventory taken earlier in the pass
   (`inventory_step` 711, `data_step` 741). Pin: the inventory's `pause` hook (`NodeOwner::inventory`, 520), with a claim committed while it is held.
   Expect: the object is not swept.
3. **A retirement batch committed during the inventory.** The head moves while the inventory is built (`commit_retire` against `inventory`'s
   pause), and the CONTROL epoch's removal runs `within_control_epoch` (555). Pin: the same pause, with a retirement commit inside it.
   Expect: the sweep's gate stays shut for that pass, and nothing of the new batch is removed on the old epoch.
4. **A held reader across a checkpoint and rewrite of its trie.** `held_view` and `Snapshot::get` are read while the held ledger checkpoints and
   rewrites (TrieChurn, 828-966; `held_reader`, 1397). Pin: a hook between the rewrite's new-file write and the old file's release, with a read
   through a snapshot taken before. Expect: the snapshot reads its own view whole. This is the heap case Macha suspected.
5. **A storm of removals against the held ledger's queued writes flushed outside the lock** (TrieChurn's writers, 851). Pin: queue the writes,
   hold the flush outside the lock, and remove the same keys. Expect: the removals win in order, and the trie's count equals the store's list
   (the check at 1696-1698).
6. **Repair's copy against the instant delete.** Repair's transfer (719) brings a copy back to a node from which `remove` has just taken it.
   Pin: hold the transfer after its source read, run `remove` to finish, release. Expect: the copy is not kept unclaimed past the sweep
   (stays gone once settled).
7. **A stop in the middle of a pass, and a restart with the held ledger missing or unseeded** (`chaos`/`restart`, 1527-1587). Pin: stop at a
   named step (`enter`, 656; the step codes exist), restart with the held ledger removed. Expect: the ledger is rebuilt and the three end
   assertions hold.
8. **A dropped retirement batch still held** (`replace_batches`, 434; counted at 1764-1765, never asserted). This is a finding: decide whether a
   dropped batch's CONTROL copy must go, then pin a replace against the control step. Today the case only counts it.
9. **A strict local read of a claimed object against the sweep** (`object_reader`, 1349). It is covered by 2 if the read is taken during the
   held inventory; add it there as a second assertion rather than as a case of its own.

**Besides, an IoC finding:** the load calls `dannan::contract::steady_time_source()` (681) and `system_wall_clock()` (784, 1308) directly. The
forced cases take the injected stepped time source; the load cases keep the real clock and are disabled.

Order: 1, 2 and 3 first (the delete path's own races), then 4 and 5 (the suspected heap case), then 6, 7 and 8. A case that finds a fault is seen red before its mend. A case of code that is already right says so once and stays. In 0.8.6
after the restore guard, beside the other cases that rely on repetition (`TODO/ACTIVE.md`, "Tests that rely on repetition").
