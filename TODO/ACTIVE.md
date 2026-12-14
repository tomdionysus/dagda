# Dagda - Active Work

Last updated: 2026-12-13 21:20Z (the Pis' clock). `COMPLETED.md` is the record; `README.md` says what each dated design file is and its state.
The maintainer: complete the TODO autonomously, flag him for the apt upload. Every hosted system gets up to date on Dannan and
Dagda; nothing outside the 0.8.1-to-0.11.0 line starts (2026-12-07).

## Resume here

**State at ~04:55Z 2026-12-14 (read first after compaction).** Clock audit item 2 mended (6458d0cf). Asks 1 to 5 settled (5: DurableStore is Manannan's AcceptorStore too, its tests take both consumers). In hand, in order: (a) the heal: the like-for-like pair (below) shows the candidate 0.8.6 mends only AChangeIsMadeToWhatThePeersHold; the three cases with a node cut off or down still fail on it (that node's caught_up(fresh) never true afterwards). No 0.8.6 yet. Next: get the CaughtUp::why and generations from Aonbharr's :325 on the candidate, find why our forced tests (green on 0.8.5, the candidate's commits and develop) miss it, then a forced red test; Aonbharr's develop result pending (its Dannan 0.15 fixture moves). (b) the clock audit's real-clock waits; then part 1. Standing order: work continuously; queue with `claim-board wait` in the background; never compile on the Mac; build node A trees /root/dagda-w015 (develop, src/ by scp) and /root/dagda-heal085 (the candidate on Dannan 0.14.2).
- Found (clock audit, 2026-12-13, wt-wrap2; for part 1's "the clock behind a port", report before fixing): node time and the real clock mixed in three places, each wrong only when a node's injected time differs from the real clock (tests; never production today):
  2. **Mended (04:45Z):** the network estimate is learned on the node's clock (writes, reads, offers, control fetches, the repair window), as it is spent; DistributedStore.TheNetworkEstimateIsLearnedOnTheNodesClock red without (7.3 and 8.9 MB/s learned on a frozen clock), green with, 114 passed (build node A, once). The waits below remain.
  Waits bounding node-time work on the real clock: context.cpp:41 (`await`), distributed_store.cpp:1651/1697/1740 (ticket waits, steady_timer), control_objects.cpp:89/138 (`pull_within`, a stated backstop), distributed_store.cpp:3803 (`repair_drain`); mend with node-time slices. Behaviour on the real clock (breaches): replica_selector.cpp:101 (fed by :2903), storage_server.cpp:134, local_store.cpp:1991 (documented), heads/space.cpp:577 (and :546), heads/exchange.cpp:1665 (tests only). About 46 log-only reads are fine.
- **Asks from the coordinator (2026-12-14 ~00:00Z; 2b accepted; Ilmarinen has the go for the fresh caught_up retry and per-notice log, its rehearsal decides the heal; 0.8.6 comes with that evidence; the maintainer ruled Ilmarinen keeps one-node push acknowledgement and documents it):**
  1. Manannan: ClusterNodeOptions has no agreement genesis, so a test cluster's Agreement refuses every change. Add the option (develop now; 0.9.0).
  2. **Answered (~03:55Z, to Manannan):** no cluster-wide condition in 0.9.0, recommended never: it needs a ballot, i.e. Dannan's Agreement copied into Dagda (rule 3). Keys needing compare-and-set go in Dannan's Agreement (a CASPaxos change refusing unless the value read is current); RegisterOptions::majority is durability only; register commits carry no lease epoch (EpochFence is a receiver-side check).
  3. Mimir: DurableStore keep() reports kept only after this node's fsync (copies elsewhere do not matter; the majority is Dannan's agreement). In DurableStore's contract and its test.
  5. **Manannan (04:30Z) and the coordinator:** DurableStore is Manannan's AcceptorStore for `manannan.serials` as it is Mimir's (Manannan does not write its own; without it Manannan's daemon cannot found, its journal is off). DurableStore's tests take both uses: Mimir's slots, and one register space through dannan::agree::Registers; keep() synced before kept, founding and serving surviving a restart (crash and reopen). Manannan answered with the shape (Parts, v2's Suite and max_queued_bytes, `fresh` only from its own record).
  4. **Answered (~03:50Z, to Tir ML):** there is no Durability::majority; Durability::replicated is the majority level on 0.8.5 (installed header :74), tested by DistributedStore.ReplicatedWaitsForAMajorityOfTheReplicas since 2026-11-15; check WriteEvidence::met. Tir ML confirmed with its own forced test on 0.8.5 (e6fc78f, chunks at replicated); its record commit waits on RegisterOptions::majority. Closed.
- **Heal evidence from Aonbharr (~00:05Z):** ATenantIsNotAddedWhileItsNodeIsCutOff, packaged 0.8.5, Dannan 0.14.2, seed 11, faults max_delay_ms 5, SimNodes(world, 2, faults, 0, 0, false), leases.absence 60 s, rank_step 10 s; asserts at :499 (intake never took the tenant within 30 s after the heal: member f6544d46... behind its peers), :325 (node 1's caught_up(aonbharr.tenants, fresh, 10 s) finished with caught_up false), :503 (follows). Difference from our forced tests: a TenantWitness route on each node calls its own heads().caught_up(fresh) and a register read; after the heal node 0's witness opens the space on node 0 through the read path, possibly before the intake's lease take and write. Order to reproduce on node 0: caught_up(fresh) + read, then the lease, the write, then node 1's caught_up. Source: aonbharr 5fccb34 (feature/single-page-app) aonbharr/test/names_tenant_intake_test.cpp:484-504, fixture :150-363; names/tenant_witness.{h,cpp}, names/tenant_intake.cpp (read with git show; a scratch copy may be built). Aonbharr reruns its four intake cases against develop 021e87b3 and reports. **Read 03:58Z (copies in build/aonbharr-5fccb34/):** under the cut node 0's intake makes no store call (it checks partition().unreachable and stops); after the heal it opens the space (first time on node 0), acquires lease/aonbharr.tenants (no collision: lease spaces are "lease/<name>"), then the witness on both nodes runs caught_up(fresh, 2.5 s) + converged read (2.5 s) + get (2.5 s), then commit (put, expect absent), the witness again, then node 1's caught_up(fresh, 10 s). SimStore.ANodeThatOpensASpaceJustAfterAHealAndCommitsIsCaughtUpWith (sim_store_test.cpp:540) already has this order minus the witness reads, GREEN. SimStore.ANodeThatOpensASpaceJustAfterAHealIsCaughtUpWithUnderAWitnessesReads adds them: GREEN on develop (build node A, once, 3.6 s). So the gap is 0.8.5 vs develop (44ec823 + 843787d) or Dannan 0.14.2, which Aonbharr's rerun on develop settles. **Coordinator's ruling (04:05Z):** a green run on develop shows something mends it, not what; an 0.8.6 must carry the mend, proven. Build the candidate (0.8.5 + 44ec823 + 843787d, on Dannan 0.14.2) and run Aonbharr's case on it: green means those two are the mend and the evidence for 0.8.6; red means Dannan 0.15 or something else on develop, found before any patch. Our transcriptions are green on 0.8.5 too, so only Aonbharr's own case discriminates. **Candidate built (04:15Z):** candidate/0.8.6 at 788fb8d0 (both remotes, worktree build/wt-086) = 0.8.5 + 23c09674, 50457d4e, 44ec8231, 843787dc (all develop's heads/lease commits not on Dannan 0.15; 44ec8231 needs 50457d4e). Its suites build on build node A /root/dagda-heal085 (Dannan 0.14.2 installed); Aonbharr asked to run its four cases on it. The candidate's own head, lease and heal suites: 81 passed (build node A, once). **The pair (Aonbharr, 04:50Z; build node A, Dannan 0.14.2, same tree, ldd checked, once each): 0.8.5 passes 0 of 4, the candidate 1 of 4** (AChangeIsMadeToWhatThePeersHold OK). Still failing on the candidate, same assertions as 0.8.5: ATenantIsNotAddedWhileItsNodeIsCutOff (:499, :325 never caught_up, :503), AnIdRetiredWhileItsMemberWasDownIsNotAddedAgain (:903), NamesTenantIntakeOfThree.AnAddIsNotSaidToBeMadeAfterASplitBeforeItsWrite (:971, :975, :325). The pattern: a node cut off or down never reaches caught_up afterwards. **Next (the coordinator, 05:00Z):** Aonbharr reruns CutOff once on the candidate printing the whole CaughtUp (behind, unheard, generations); write down what differs between our forced test and its run (sim or real network, Dannan version, ports and timers, fixture order, the down node restarted vs reconnected); the forced red test carries it, red on 0.8.5 and the candidate at Aonbharr's assertion; mend; fresh pair on the same node: 0.8.6 needs 4 of 4 on the candidate with both mends, red on 0.8.5. **First difference found (05:05Z):** Aonbharr's :496 reads the space on node 0 (converged read + get) DURING the cut, before node 0 ever opened it. SimStore.ANodeThatReadsASpaceItHasNotOpenedWhileCutOffIsCaughtUpWithAfterTheHeal carries it; running on the candidate (heal085, develop's sim_store_test.cpp copied in) and develop. Aonbharr's probe (every CaughtUp field for both nodes at :325, both converged heads, NodeOptions spaces) is patched into its build-086 and runs once when its build node A cores free. **Result (05:20Z): the cut-read test is GREEN on the candidate (3.3 s) and on develop (3.4 s), as are the three earlier heal tests: the read during the cut is not the cause.** Next: Aonbharr's probe numbers, then list the remaining differences (its intake/witness traffic, TenantWitness route, lease absence 60 s and rank_step 10 s, max_delay 5 ms, a WorkerPool on the world's events, the 30 s run_paced bound). **Aonbharr's probe (05:30Z):** :325 passed; the intake wait failed instead: node 1's witness caught_up(fresh, 2.5 s) said node 1 lags node 0 for the whole 30 s loop, and a converged read on both then found both at 2/9de40a6f, caught up. **Three more forced tests GREEN on the candidate and develop:** ANodeThatOnlyAsksWhetherItIsCaughtUpAfterAHealCatchesUp, ANodeWhoseCutOffPeerTriedTheSpacesLeaseCatchesUpAfterTheHeal (lease tries in the cut, taken after). Code read: CaughtUpTracker learns uncovered heads but never prompts the exchange to fetch; fetch is driven by notices, adverts and membership (exchange.cpp:1540, 1769). Asked Aonbharr for per-try heads (node 1 at, behind, node 0 committed) and debug lines: node 0 moving every try (a fresh answer can never settle) vs still (never fetched). Lease churn (Aonbharr's retries(): acquire + release every 100 ms on node 0 while node 1 asks) is GREEN too (ANodeIsCaughtUpWithWhileItsPeerTakesAndGivesBackTheSpacesLeaseEveryRound, both trees); leases live in the "lease" space, not the tenants space. No more guessed transcriptions: waiting on Aonbharr's probe 2 (per-try at/behind/node 0 local head, debug lines after the heal). **Possible gap noted:** no public call lists a node's open spaces (Aonbharr, 05:10Z); weigh for 0.9.0, not a heal item. The coordinator wants a like-for-like pair: plain 0.8.5 in the same harness on the same node, run beside the candidate; Aonbharr asked. Bring 0.8.6 with both results.
- **G10 (Aonbharr, ~00:15Z; the maintainer ruled it asks Dagda for an index):** a register space declares orderings over its values (a field from the value's bytes by a function given at open, or a declared layout), kept with each commit; a key range read in that order from a cursor, bounded like the key-order listing, ties by key; an equality filter is a range of the same order. Millions of paths per prefix; scanning per page and path-only order both rejected. General (Lugh, Mimir, Lir listings too), so not one project's reshaping. Plan: a design note (index as a derived tree per ordering, maintained in the commit, its reachability and repair as the register tree's; cost per commit; consistency with the converged read) to the coordinator for placement, after 0.9.0's ordered items unless it rules otherwise. Aonbharr refuses non-path sorts with 400 until then.
- **Step 2c (heal), P0 (gates Ilmarinen's rolling upgrade).** Four forced tests on develop (525f7481, merged 976c5e45), GREEN on develop and on tag 0.8.5, so the first hypothesis is wrong. **Likely mechanism (by reading, 20:20Z):** watch_caught_up is edge-triggered (caught_up.cpp:447-452). Ilmarinen's gate reads on a notice and retries a failed read only on the next notice. A true notice followed by a converged read that misses its 60 s deadline (0.8.5 lacks 44ec823 and 843787d, the read's bound and queueing) waits for ever, nothing in flight, nothing logged. The 'generation=24' line is the metadata plane (exchange.cpp:1965), not a space. Done: guide says a notice is not repeated, retry from caught_up(fresh). Ilmarinen: fix its retry; its next rehearsal logs notices (caught_up, peers_compared, behind, unheard, count per space) and each read's result. Aonbharr: asked for its failing assertion, space, seed or test commit. Open: if the run confirms, the 0.8.6 question (44ec823 + 843787d) goes to the coordinator with the evidence.
- **Shard-space reachability (found 19:10Z via Ilmarinen's repack question; proposed to the coordinator for 0.9.0, after the heal and 2b).** The node's own reachability provider reads only register spaces (node.h:520-522, 865-869), so a non-register head space whose values name objects never feeds the collector: growth with no removal, Dagda's fault. Fix: the node's own provider covers every open head space from its census. Ilmarinen was told: fill EntryValues::references, write no provider of its own, drop AddPack's explicit claims (release the old ones once all nodes run it), and garbage_grace (30 days by default) covers its snapshot readers. **Accepted by the coordinator (19:15Z) for 0.9.0, with a condition first:** a space feeds reclaim only once it declares that its values report their references; until then everything it claims stays pinned (otherwise the live forge's packs, kept today only because nothing collects them, would be deleted). Forced test: an undeclared space with claimed DATA, the collector past garbage_grace, every byte survives. Sweep every dependant's head spaces (Ilmarinen, Tir ML's chunked objects, Aonbharr, Mimir, Manannan) for objects named outside register spaces and list them in the design note (TODO/2026-12-13-space-reachability.md). Design note written with the sweep: only Ilmarinen has a non-register head space; Macha has its own provider; Tir ML's legacy v1 record holds an id in bytes only.
- **Manannan's cross-node CAS (19:30Z, answered via the coordinator):** its root builds Dannan's agree::Registers over its own dannan::Context::agreement() with a TxnClock from hlc(); Dagda does not wrap it (rule 3). Dagda owes only DurableStore for votes surviving a restart; it stays after the heal, 2b and part 1 (the coordinator), Manannan likely gating its release on it.
- **Majority register spaces (proposed 19:40Z to the coordinator, for 0.9.0):** a register commit's `finished` is durable on the committing node only (replica.cpp:753-767); SpaceSpec::majority exists (leases use it) but RegisterOptions cannot ask for it (register_map.cpp:834-867). Add `RegisterOptions::majority`, recorded in RegisterForm, passed to SpaceSpec::majority; forced test: majority commit, every node stopped, a majority restarted, the value read. Manannan's zone-serial journal needs it. **Accepted (19:45Z).** Owed first: the coordinator wants a list of every dependant whose writes are acknowledged on the committing node only (register and head spaces: Ilmarinen's shard commits, a push told done to the git client; Mimir, Aonbharr, Tir ML, Macha), each with what a lost disk loses; before 0.9.0's register work, sooner if Ilmarinen's pushes are affected. **Sent 19:50Z:** Ilmarinen's shard spec sets majority false by design (shard.cpp:603-605), so a push told done can be lost with one disk; Aonbharr, Mimir, Tir ML and Manannan register writes are one-disk too; Macha is its own; leases already majority.
- Owed after both: the size-split tree design note (value, refs, G1/G2, keys incl. the 8 KiB key cap), to the coordinator.
- **Replace-the-disk (Ilmarinen's ask, ruled by the coordinator ~17:20Z): accepted for 0.9.0, step 3 with the operator items, red first.** Today an emptied DATA disk stays offline ("known backend marker is absent", storage_pool.cpp:369-371). The only way to adopt it is to delete `<state>/backend-identities/<sha256(path)>.id` with the node stopped; Ilmarinen has that procedure and its warning. The command (dagda-tools plus a Context/Node call):
  - refuses unless the path is empty and is not the root filesystem, with no exception to either check;
  - refuses a path that is not a mount point, unless the operator types an explicit override, which is logged (for containers and test rigs);
  - retires the old token and its ledger, adopts the disk, and runs a refill with progress that ends in "holds its share again".
  The refill restores the node's WHOLE share, not only what a provider or an open space names. Whether 0.8.5 repair leaves unnamed objects uncopied is a durability gap to settle with "unnamed repair" in part 1. I document it, and Ilmarinen's install guide points at it.
- **Capability (the maintainer, relayed ~16:40Z):** "Dannan / Dagda are special cases. Their capabilities are what other sessions need from them ... they should do all the things you told them." So Dagda audits its limits that reach dependants (the yardstick: what they need), and REPORTS each with cause, what lifting needs, and whether it fits 0.9.0 on Dannan 0.15, to the coordinator; fix nothing until it rules. No CLAUDE.md line. Audit list (Explore agent, 2026-12-13): value_max_bytes 64 KiB (register_map.h:276; Manannan meets it), refs_max 4096 (:278), key 8 KiB (tree.h:77, moves roots), extent_size 16 MiB default / 128 MiB max_object_bytes (messages.h:83), lease table 65,536 x 4096-byte names in one head (lease_table.h:27,56), clock_limit 65,536 origins (record.cpp:23), merge_parents_limit 64 (record.h:39), max_node_bytes 16 MiB (node_pack.h:46), owed_claim_bytes_max 32 MiB drops oldest (space.h:473), retries_max 4096 drops oldest (distributed_store.cpp:717), 256 spaces (Dannan advert cap, recheck), principal/prefix 4096 (owed_copies.h:124). Reported ~16:55Z (with Aonbharr G1/G2/G3/G9, a stable head across pages by a read pin on the root, and Tir ML 16 GiB checkpoints: Dagda has no 4 MiB object bound, asked where Tir ML meets it). **Ruled (coordinator, ~17:00Z):** everything that fits goes into 0.9.0 on Dannan 0.15, red first, AFTER the current order (commit 3, wrap2, caught_up mend, parts 1 and 2, v20 prepare and PQ). Then: (1) items value 64 KiB, clock_limit, the two dropping queues; (2) refs 4096 and chunked objects G1/G2 (leaf splits by size, manifests, ranged reads; Aonbharr, Ath, Ilmarinen, Tir ML wait); (3) lease table, merge parents, principal/prefix; (4) keys as a per-space option (spilled keys need a design note first). **The coordinator, ~18:15Z:** key_max_bytes 8192 (tree.h:77) caps Aonbharr's paths, which are its namespace keys (nginx makes its equivalent configurable; Redis keys go to 512 MB, which matters to Mimir). To be listed with this item, with its cause, what lifting it needs and where it fits in 0.9.0, reported after the caught-up fix and 2b, not before. OWED: a design note for the size-split tree (value, refs, G1/G2) to the coordinator before code; check the 256-space cap against Dannan 0.15 and report (if Dannan's, it goes to Dannan 0.16.0 via the coordinator). Also relayed hard rule: never sign in by pasting a token into a web page. **Standing (the maintainer, relayed ~17:15Z):** "Before any release, LLMS.yaml MUST be updated and rationalised"; format owned by the LLMS.yaml session (../LLMS.yaml/docs/specification.md); siblings' LLMS.yaml may be read to learn them (read only; a disagreement with its code goes to its owner). Updated 9eea586c; again when commit 3 merges and in full before 0.9.0. **Additions ruled (~17:05Z):** G1+G2 with item 4 are one piece in step 2 (alongside or before DurableStore v2, my call); G9 stays after DurableStore; the stable head (read pin with a deadline) in step 3; G3: check whether Dannan 0.15's agree serves, then a design with both options (ballot per key, Dannan agree) and a recommendation to the coordinator, who takes it to the maintainer; G3 follows G9.

**2026-12-13: 0.8.5 is tagged** (1a07de34, annotated, from main; the coordinator accepted it: "tag it"). main and develop (merge e050317b) and the tag are pushed to origin AND the forge (the forge hold
is released by the coordinator's "Push to the forge and GitHub"; both servers level). Board name `dagda-ee`. The gate record is in COMPLETED.md.
- **DurableStore contract v2 accepted** (the coordinator, 2026-12-13; Mimir acknowledged: it passes its Suite, sizes `max_queued_bytes` to its nodes, sets `fresh` only from its own founding record). **Decision:**
  DurableStore releases on Dannan 0.15.0, the AEAD and KDF through `dannan::crypto::Suite` in `Parts`; it waits on 0.15.0's tag (order 87). Owed with it: the per-file salt and key, `max_frame_bytes` and the six refusals
  with their three mends (each test red first), `max_queued_bytes`, the WARN on `fresh`, the wiped-disk known limit, the open time per GiB measured once on a Pi 4 and once on a Pi 5.
- **The nonce finding, placed (the coordinator, 2026-12-13): 0.9.0 part 1 unchanged. The DurableStore release (Dannan 0.15.0) carries the reader for both envelopes, writes v19 everywhere except DurableStore (new envelope
  from its first frame), and adds a seal counter per root key (domain and node-local) in figures and in the status hosts read. A release after the one every member reads it in writes the new envelope (forced: a release after the prepare).** Reason: no live key
  near the limit by the figures; the envelope arrives with the Suite anyway; the counter measures the live rate instead of inferring it.
- **Plan item, no work yet (the coordinator, 2026-12-13):** the domain key comes from a cluster key that never changes, so it has no rotation. To be designed as its own item.
- Sizing as sent: The busiest key is the domain storage key (every object, every member,
  store/sealing.cpp:22-24; Macha's from the cluster key, never rotated), not the node-local key. 2^32 random-nonce seals per key (SP 800-38D, collision odds about n^2/2^97, 2^-33 at the limit): 136 years at 1 a
  second, 1.4 years at 100 a second. Macha's extents are decades away; small-value domains (Lir, Lugh) at 100 writes a second are not. Outline sent: every seal under KDF(root, 16-byte random salt, label) with a random nonce
  (extended nonce, 224 random bits), a versioned envelope carrying the salt, both kinds readable for ever, written in two releases (read both, then write new once every member reads it), tests red first. DurableStore uses
  it from its first release.
- **Ruled (the coordinator, 2026-12-13 ~15:45Z): 0.9.0 is the first Dagda minor on Dannan 0.15.0 (pinned exactly), and it carries DurableStore v2 AND wrap/2 with
  the storage_key_v1 bridge (`feature/wrap2`), so the dependants (Manannan 0.6, Ath, Aonbharr) repin once.** (Part 1 lands on Dannan 0.14 first; no patch release, ruled 2026-12-13 ~16:30Z.)
  The v20 prepare and the rest of the post-quantum work STAY in 0.9.0 after part 2 (the maintainer, "Keep both", 2026-12-13). No repin-only branch. Confirm the number to the coordinator at the squash. If wrap/2
  cannot go in 0.9.0 without reordering the 0.9.0 part 1 mends, tell the coordinator why before deciding otherwise.
- **Plan one minor ahead (the maintainer, relayed 2026-12-13, correcting the earlier relay):** "ALL new functionality planned until the end of time is [the next minor]. We MIGHT descope and leave more for [the one after], but we only plan one minor version ahead." Everything planned is in 0.9.0 by default; leaving anything out is a descope proposed to the coordinator with its reason, which takes it to the maintainer. Settled 2026-12-13 (the maintainer, "Keep both", relayed): the v20 prepare and the remaining post-quantum work STAY in 0.9.0, after part 2 and before the gate (the 15:45Z descope withdrawn). Forced and standing: the v20 cut ships a release after the prepare; nothing needing Dannan 0.16 goes in (0.9.0 stays on 0.15.0). Aonbharr, Manannan and Ath told. Ath (2026-12-13): it is a migration consumer (its merged volume's space: tree, heads, directory shards) and will call migration_done once its volume has moved; repins onto 0.9.0 and Dannan 0.15.0 together once gated. Aonbharr too (its per-tenant path namespaces and the tenants space), and Manannan (zones, keys with threshold shares, update keys, owed writes; wants the calls in its 0.6 before Dagda gates); both get the prepare's design before it lands.
- **A release only for new functionality or a need (the maintainer, relayed by the coordinator 2026-12-13):** "there should only ever be a release if we have new functionality or something needs it." Fixes alone wait for the next release that qualifies; amended: "Or, if there's software in the wild and it's a bug fix - but not 10 patch versions for ten bugs - one patch version for 10 bugs" (a live 0.8.x patch, if ever, batches its fixes and branches from 0.8.5); staged or tagged is no reason to ship; a version ask names the functionality or the need. 0.9.0 passes (contract 9, restored calls, wrap/2, DurableStore v2; Aonbharr, Manannan 0.6, Ath need it).
- **Resume here (2026-12-13, about 17:55Z on the board).** **The forge is a carbon copy of everything (the maintainer, 2026-12-13 ~17:05Z): every push goes to GitHub and the forge; no relayed hold overrides it.** **No 0.8.6 (ruled ~16:30Z, Decisions): its items are "0.9.0 part 1".** **In hand: the
  squash in three commits** (Decisions). `build/wt-squash`, branch feature/squash off develop: 95a4a056 (1, read-by-majority core) and f9b95883 (2,
  the bounded read). **Commit 1 counts (build node E, GCC Release, -j 1, once): build rc 0; 1411 ran, 1339 passed, 71 skipped, 1 failed:
  `HeadsSurvey.ALeaseAcquireIsNotHeldByAPeerThatNeverAnswers` (10363 ms), commit 1's named red: the claim's read waits survey_call on a silent
  peer until commit 2 bounds it.** Report it so: commit 1 does not pass alone by that one test. build node E src holds commit 1 (`build/sync-build-e.sh <worktree>`). Then, in order:
  1. **Commit 2 done (build node E, GCC Release, -j 2, once, 2026-12-13): build rc 0; 1413 ran, 1341 passed, 71 skipped, 1 failed: the same claim test (10593 ms, "failed: no holder; not written: the deadline passed with the join still running"): its mend is commit 3's (B), so the test moved out of commits 1 and 2 into commit 3 (feature/squash now 50457d4e, 44ec8231; each differs from its run only by that test, so each passes alone, no rerun). Stall 1493 ms, single-flight 948 ms green; their reds were taken once each earlier (`:486`, `:516`).**
  2. **Commit 3 is e8877a5f on feature/squash** (made 2026-12-13 from the guard's tree 8999382a: the 30 guard-only files taken as the guard has them;
     the 14 files develop also changed merged three-way from the guard's base f068cc54; four conflicts resolved by hand: space.cpp
     view_taken_locked and space.h ComparedHead take the guard's (the view's time point, alignment beside left_out), node.cpp gains the two
     restore status keys, CHANGELOG merges develop's unreleased entries and the guard's under "0.9.0 (not released)", plus a new entry for the
     bounded read). Build done on build node E (75 steps); its suite running once there (started ~16:08Z). **Later builds go on build node A, build node B or build node C, not build node E (the maintainer, 2026-12-13: the weakest Pi); build/sync-build-e.sh targets build node E only, so a first build elsewhere is cold.** Revocations: Dagda neither subscribes nor reads revocation.node (wrap.cpp:196-200 uses covers() over a list only tests pass; told the coordinator). Was: commit 3 in `build/wt-guard` (feature/restore-guard, WIPs e449fe84 and 8999382a on d7311503, not built yet): the keeper refresh mend
     (`LeaseRecords::read_held`) and the evidence are written: `Acquisition`/`Release` gain `from_held_record` and `record_age`;
     `LeaseRecords::held_age()` (zero by default; HeadLeaseRecords answers `Space::view_age()`, from `_view_taken_at` set in
     view_taken_locked); docs/guide/leases.md says so and states a stale held_elsewhere is a liveness cost. Written too: the forced case
     `HeadsSurvey.AnAcquireOnAHeldRecordThatMissesAClaimWritesNothingAndAnswersTheMajoritysHolder` (`lost`, nothing written; docs table: `lost` is
     "yes, or no"). Owed: build;
     the claim test at survey 8 s green with the mend, red with (B)'s time point out; D's claim test red on commit 2. Then rebase the
     guard's rest onto commit 2 as commit 3.
  2b. **Develop onto Dannan 0.15.0, right after commit 3 (the coordinator, ~17:40Z, for Aonbharr serving on 0.15):** wrap2 gets 0.8.4, 0.8.5 and develop merged; the link-015 shim replaced by the real changes (seven headers take a clock, SimNodes clock hook c976a24) [scope, read 2026-12-13 from link-015 0cfae88a, 18 files: the shim passed Dannan's process globals (system_wall_clock(), steady_time_source(), posix_file_system()) at each site; the real change gives each site its clock or file system from its owner's services (collector.cpp:163 ObservedDuration, local_store.h:66 StorageLock, the fixtures' CallHandle and KeyCustody, tools), and space.cpp:57's own console logger default goes: a component makes no logger; sim_nodes.h:348 must not fix a wall time]; pin libdannan-dev 0.15.0 exactly; build, suite, test/package once on packaged 0.15.0; merge to develop; name the commit and count to the coordinator and Aonbharr. The rest of part 1 then lands on 0.15. Agreed (~17:45Z), with: no default clock left in any header (the IoC mend); a live 0.8.x patch branches from tag 0.8.5, never develop; a merge that resolves conflicts gets the same input read as any change.
  2c. **Aonbharr's caught_up after a heal** (item 3 below), reordered ahead of item 1 by the coordinator (~17:55Z: Aonbharr's merge into develop waits
     on it). Answer Aonbharr's "behind"/"unheard" question for its witness (no code) between steps, copied to the coordinator. No estimates; report each step when it passes.
     The forge's stray `HEAD` branch is deleted (the maintainer's yes, 2026-12-13); GitHub had none.
  3. Item 1 (with the refresh's own named bound, single-flight, counted; forced test N reads then a lease op), then the maintenance-lock
     mend; each its own commit.
  4. Cases, suite once, push GitHub and the forge, COMPLETED.md, the one report (pending list in the design note's last section).
  5. The rest of part 1 (below); then part 2, its first step: feature/wrap2 (7e258901, pushed 2026-12-13) gets 0.8.4, 0.8.5 and develop merged, the SimNodes clock hook (Dannan c976a24), one build + suite + test/package on packaged 0.15.0; then DurableStore v2; the 0.9.0 gate once on packaged 0.15.0, cut on the coordinator's fresh yes.
  build node E scratch dirs /root/port* and /root/sq are mine; the harness refused an rm there, leave them for the maintainer.
  **Dannan 0.15.0 is served** (checked arm64 and amd64): 0.9.0 builds on the packaged libdannan-dev 0.15.0, pinned exactly.
  1. **Item 2 done** (23c09674 on develop, pushed; COMPLETED.md). **The race fix** a325d23c pushed with it. Accepted by the coordinator; owed with the guard's report,
     the input read (done, finds nothing): the stamp's one reader is the head decoder (`register_map.cpp:178`, `in.u64()` then `in.finish()`, a short or long payload a
     DecodeError); item 2 reads only that decoded u64 (`StampWatch::judge`, :600). Every u64 is in range: the physical part is `value >> 16`, under 2^48 ms, so the signed
     difference with the wall cannot overflow; the largest stamp is about 8900 years ahead and is refused, never wrapped; zero is a head no HLC commit stamped.
  2. **The restore guard** (`feature/restore-guard`, `build/wt-guard`, local): 502f18f1 mend 7 (`Replica::accept`: a held head not descended from the own proposal by history
     yet bearing its number in its clock -> leave the author, `Own::author_left`); 2fb73ca0 the seven test corrections (below, each with its reason in the test); 33dac757
     `forget_own` counts by path (the node opens a space of its own, a third own.meta). build node E, GCC release: `HeadsReplica.*:HeadsMessages.*:HeadsCommit.*:NodeHeadsRestored.*:
     LeaseHeads.*:NodeMaintenance.*` 141 of 142, the one `forget_own`, then `NodeHeadsRestored.*` 7 passed. `guard-reds-build-e.py` once: all 15 rules red, rebuilt rc 0.
     Full suite once on build node E: 1449 passed, 3 skipped, 1 failed: `HeadsSurvey.ALeaseAcquireIsNotHeldByAPeerThatNeverAnswers` ran out its 10 s (passes alone and in HeadsSurvey.*, a
     load race). **Own D fault:** D made all three reads in `commit_join` majority reads, and a short `read_by_majority` waits on every outstanding call, bounded by survey_call (60 s on the
     test's patient node), not the caller's deadline. **Scope accepted by the coordinator (13:45Z).** (A) the release read and the post-commit fold back to `converged()`. (B) the claim's read
     carries a time point: `read_by_majority(by)`, `settle_heads(.., by)`, `history_holders` and `import_history_from_peer(.., bound, by)` take each call's bound from `Exchange::survey_bound(by)`
     (the lesser of survey_call and the time left, zero past it, nothing started at zero); short -> `failed` naming "(no answer by the deadline)". `HeadLeaseRecords::join` takes `by = now + deadline/2`
     (Decisions); `joins_running()` counts live joins. The converged path (read_group, reconcile, recover, discover_or_form) is answered at the deadline by run_on_spaces and runs on (shared result).
     **State (2026-12-13 ~14:00Z, uncommitted in build/wt-guard):** the mend and two forced tests (`HeadsSurvey.AClaimShortOfAMajorityIsRefusedByItsDeadlineNamingEachNode`,
     `HeadsSurvey.AReleaseWaitsForNoPeerItCannotRead`, fixture `HeldLeaseSpace`) build on build node E (rc 0). First run: both threw in the fixture's set-up ("the store's completion did not arrive by its
     deadline", about 15 s, from context.cpp's await); Set-up passes; both then hang: gdb on build node E shows a's one spaces worker (spaces.cpp:92) in a lease refresh -> converged -> discover_accepted_heads held at c's gate (survey_call 60 s), the release and join queued behind. **Item 2 finding sent to the coordinator (~14:10Z):** pool of 1, not single-flight, converged read has no overall bound (>= 3 x survey_call; entries x survey_call per holder); pre-existing on develop. Proposed: one forced test, then bound the converged read by now + survey_call through survey_bound(by), and join a second reader to the read in flight. **Ruled (the coordinator, ~14:20Z): yes, and it lands BEFORE the guard as its own develop commit; (A) and (B) build on it.** **Design and state: `TODO/2026-12-13-bounded-converged-read.md` (coded in build/wt-guard, being tested).** PQ inventory and Aonbharr notice are owed after the guard squash. Accepted: one time point bounds the whole converged read (now + survey_call) through survey_bound(by), each stage the lesser of survey_call and the time left, none started past it; short -> the node's own head as read_record does; pool stays one thread. Conditions: (1) two forced tests each red without its half: the fixture on a still stepped clock (release answered with a result, not late; a call on a second space not held), and single-flight (two readers of one space while gated: one result, the gated get_heads called once); (2) the own-head fallback never feeds a claim (claims stay on the majority read, `failed` short); the design names every caller that sees a short converged read and that none writes on it; (3) a short read says so: status count `converged_short`, a why naming peer and stage; a stale view never passes as full; (4) input read: the new longest stall, one survey_call per converged read, N queued reads of different spaces N x survey_call at most, and whether that is too long for hosts' deadlines. Then: then the reds once each (survey_bound
     returning survey_call; the release read and fold to converged_by_majority); the guard's cases and the full suite once; the input read: item 1's plumbing, and for the converged path the stage
     count, longest stall (stages x survey_call), the spaces pool size, and whether a shared read is single-flight (not = a finding, with a forced test before any mend); squash
     onto develop; push; send the coordinator one report: the reds, the suite, the two Macha-premise corrections (TheSetAsideTime..., AnAncestorChangesNothing: history now
     whole there, so given a parent nobody holds), the D error's answer (`lease/head_records.cpp:105`, through `keeper.cpp:135`: `failed`, why "not written: the lease's
     record was compared with N of M active nodes, and a claim needs K; not <host> (<why>)...", from acquire and take_over only; the caller tries again), and item 2's input read.
  3. **Aonbharr's caught_up after a heal** (2026-12-13, asked by Aonbharr and the coordinator): a healed member's fresh `caught_up(25 s)` answers false. Read: within the contract,
     so Dagda's (a). Open branch: (i) `behind`, repair does not bring node 2 up; or (ii) `unheard`, a failed tracker ask backs off 1 s doubling to 30 s and a fresh query waits through
     it (`caught_up.cpp:309`, :326). Aonbharr runs its case once printing finished, peers_compared, behind, unheard; **The check after the mend (Aonbharr, 2026-12-13): four cases, each run once, met behind after heal + acquainted: NamesTenantIntake.ATenantIsNotAddedWhileItsNodeIsCutOff, .AChangeIsMadeToWhatThePeersHold, .AnIdRetiredWhileItsMemberWasDownIsNotAddedAgain, NamesTenantIntakeOfThree.AnAddIsNotSaidToBeMadeAfterASplitBeforeItsWrite (29 of 33 pass). Their merge waits on the mend: tell them when it lands; they repin and run the four once. Their fixture sets LeaseOptions::absence 60 s; nothing owed on the lease clock.** then a forced test and the mend. Also: fill `why` for a finished
     false (each holder behind with its generation, each unheard), in the same mend with a test asserting it. **Placed by the coordinator (2026-12-13): right after the guard lands,
     before the import and compaction mend.** If (ii): mend the cause, not the timing: a fresh query (or a membership event) resets that peer's backoff and asks at once; never shorten the
     schedule. If (i): find why repair after the heal leaves node 2 behind. The forced test drives the heal on the stepped clock, red without the mend. To the coordinator before the
     mend: the design; after: the red line, the gate counts, the input read.
- **Post-quantum, 0.9.0 (the maintainer through the coordinator, 2026-12-13; adds to P0):** "move all encryption that we control both ends of, and all certs we run, to PQE ASAP with minimal fallbacks, then retire the fallbacks." Both ends ours: PQ only in 0.9.0 (X25519MLKEM768 or ML-KEM, ML-DSA, through Dannan's crypto ports); certificates we run: ML-DSA; each fallback a named crypto::Relaxation (WARN on use, a refusing setting, a named retirement step); classical only on external links we cannot change, each listed; what 0.9.0 cannot carry says why (dependency and version, or a live migration needing the maintainer's go). **Owed: one short inventory to the coordinator after the guard squash, not before** (each classical path, both ends ours or not, PQ-only in 0.9.0 or why not, each fallback and its retirement step); the design goes in 0.9.0's plan.
- **0.9.0 part 1, in order (ruled 2026-12-13, Decisions):** (1) the restore guard; (2) the future-stamp refusal (done); (3) `dagda-restamp`; (4) the upgrade check B; (5) **head repair's pass bounded** (the coordinator, 2026-12-13: each get_history_record call at
  `exchange.cpp:540` has call_deadline, but the pass walks broken heads x peers in turn with no overall bound; one time point per pass, forced test: a silent
  peer during repair, the pass ends within its bound). The guard also gains **one time point per operation** (reads, offers, publish retries; the
  worker is held across retries today; `TODO/2026-12-13-bounded-converged-read.md`). **Designs for 2 to 4 accepted by the coordinator 2026-12-13**
  with three points written in (d311e7dd: the remap's room, the tool's stamp at or below the wall, refusal between rewritten and unrewritten holders, tests 9 to 11). 
  **Item 3 goes ahead without Dannan (the maintainer, through Dannan, 2026-12-13: no call to lower the clock ceiling, ever).** A node whose ceiling is ahead waits for real time or rejoins under a
  new identity; the tool reports this node's ceiling (Dannan's `read_clock_ceiling`, or names `dannan-custody ceiling` where it is sealed) and never calls the space clear while it is ahead (test 12).
  The lease space carries no HLC stamps (answered with item 2's code).
- **2026-12-13: signing 0.8.5 was held, and lifted on Ath's clean count (published since; checked as served).** Cause: Ath linked test objects compiled for 0.8.2 against libdagda.so.0.8.5 (valgrind: a write past 3,616 bytes, 0.8.2's
  sizeof(Node); 0.8.5's is 3,864). Not 0.8.5's fault. **The 0.9.0 part 1 reading, done:** an import under repair_turn can meet history compaction, now on the maintenance thread beside convergence.
  It is a real meeting, but nothing is corrupted or answered wrongly: `Replica::import_history` rechecks a delta's parent under `_durable_mutex` (replica.cpp:1633-1638), and compaction holds both locks
  (2019-2048). But compaction clears every entry but the root (2040). A chain import paused between entries (exchange.cpp:470-511) then finds its delta's parent gone, or a head it imported unmaterialisable, and the run
  fails and backs off, which can cost the 10 s promise. Push handlers could already meet it before 7186624e. **0.9.0 part 1 item, test first:** a chain import held between two entries, truncate_history run, the import
  resumed; the run must finish in that turn (red today). The mend: an import in flight marks the replica as `_pending_history` does, and compaction passes while it is set. **The coordinator's bound
  (accepted, placed after item 2):** a scoped guard clears the mark on every exit path, and the mark carries the import's own deadline, so a stalled import never holds compaction off for ever. Second test: an import
  stalled past its deadline clears the mark, and compaction then runs on the stepped clock. Was: Ath on 0.8.5 (Dannan 0.14.1): `MergedNodesTest.FoundersConfiguredAlikeFoundOneVolume` aborts with
  "malloc(): invalid size (unsorted)"; passed on 0.8.2. Suspect 7186624e (convergence thread) against a harness that drives the heads itself. Ath diagnoses on build node E; the trace comes to Dagda and the coordinator.
  Dagda sends its reading of 7186624e: what happens when a host calls the heads path while the convergence thread runs.
  Then: the author-chain test, the survey-cost clock, the writer-loss harm; journal damage (`build/wt-damage`); the head-without-its-tree test; the repetition fixes (`TODO/2026-12-13-repetition-list.md`,
  `StoreDataWork.ACreditDeadlineIsOnTheInjectedTime` first); DeleteStress's nine forced cases (`TODO/2026-12-13-delete-stress-races.md`).
- **Docs, "The problem is Time"** (the maintainer, 2026-12-13): `docs/guide/time.md` (2c4b999e, corrected dda08872 at the coordinator's word: future stamps come only from a clock set ahead; a Pi without its
  clock boots behind). Linked from the README and the guide index. The hosts were asked through the coordinator to order their units after `time-sync.target` with the wait service enabled; Mimir,
  Manannan and Ath have it, and the stopped ones get it when they resume.
- **Sent and accepted 2026-12-13:** the hybrid clock answer, the G3 and G9 sizes (`TODO/2026-12-13-g3-g9-sizes.md`), the answers owed since 0.8.3, and ExactVersion until 0.9.0.
- **Placed (the coordinator, 2026-12-13):** 0.9.0 part 1; the DurableStore release; then **holders per commit**, designed first (Lir's wills, Aonbharr's G9), with the new-envelope writes; then **range erase** (Ath on a
  fake until then); then wrap2, register-gc, the leases. Neither promised to a release number. Each design goes to the coordinator before code, with its tests from the harms. Holders must say what a reader sees
  for a commit standing short of its holders, and what happens when holders later drop below the count. Range erase must give its bound on span and how it meets a concurrent upsert inside the range. Lir,
  Aonbharr and Ath are stopped until the maintainer resumes them.
- **Answered and accepted (2026-12-13), the head held without its tree:** a register commit is answered from its writer alone (heads/space.cpp:452-470), so a lost commit is the known one-copy risk; only the lease space asks a
  majority (lease/lease_space.cpp:283-286) and it has no tree, so no acknowledgement counts a node lacking one. A writer only restarted: commits needing its nodes fail "tree node unavailable" until it is back, then
  `ensure_control_local` (heads/control_node_store.cpp:31-35) fetches them: it ends by itself. In 0.8.5's notes as a known limit (2eedc2e9). 0.9.0 part 1: forced test first (hold the replicator's claims back, read at b, stop a),
  then a head fetched by a read is not this node's commit base until its tree is whole, or the node goes back to the last whole head with a loud line.
- **New finding (the coordinator, 2026-12-13), answered by reading, for 0.9.0 part 1:** Manannan's forge node 1 (0.8.2) logged "metadata author chain cannot be continued (the head lacks a mutation this node had accepted)" two seconds
  after a third node first joined and wrote; no host write at forge node 1 in the minute before. The check is `Replica::reserve_mutation_dot` (heads/replica.cpp:418-429), also called for a merge's claims
  (heads/exchange.cpp:1146) with the merged clock. A newcomer's write cannot by itself trip it; the head built on lacked forge node 1's own last accepted commit. Asked of Manannan, read-only: is forge node 1's last write before
  17:51 still readable (if yes, a false alarm: a merged clock short an entry; if not, a lost acknowledged write). Either way a false rotation adds a clock entry for good (only 64 past authors kept): ours to fix.
  0.9.0 part 1: forced test (a newcomer commits from an older view, then a merge at the old node), beside the restore guard, which changes this check.
- **Order, settled (the coordinator, 2026-12-13, from its decision of 2026-12-10):** 0.8.5, 0.9.0 part 1, then DurableStore (`feature/durable-store`) in its own release, ahead of wrap2, register-gc and the lease work. Why: Mimir's live
  nodes hold every key in memory and tomcully.com needs persistent storage now. The contract was sent 2026-12-13. Older mentions of "the 0.11.0 DurableStore" mean this release.
- **TSan's fourth failure (2026-12-13), a test racing the real clock:** `StoreRepair.ADebtOutlivesAQuietPass` got 2 copies of 4. The survey after an inventory change waits 20 times its last cost
  (availability.cpp:166-170), measured on the real clock (availability.cpp:136, 237), which the stepped passes do not move. Accepted for 0.8.5 (the coordinator): `SlowLink` surveys unpaced (`share = 0`), red with a huge
  share and green with 0 once each on build node B, the case once under TSan; 1a07de34 on `release/0.8.5`, notes name the survey's real clock as known. **Owed in 0.9.0 part 1 (the coordinator: a clock named outside the root, against
  the IoC rule):** the survey's cost measured through the injected time source, and a new test that drives the pacing itself with `share` at its real value (a survey of a set cost falls due at 20 times that cost on the
  stepped clock, not before). Red first.
- **0.9.0 part 1, in order:** restore guard (mend number 7, explain number 8, correct the eight tests only where the specification says the test was wrong, each with its reason; off shared branches until then; no cores from the
  gate), journal damage, repair of what nothing names, then the rest as below, with the two new forced cases above.

The text below was written before the stop.

**0.8.4 is tagged** (54bdcb1f) **and live on apt for amd64 only**, since 2026-12-11 02:44Z, by mistake. Nobody uses it (it has the collector's fault); Intel jobs name their Dagda
version (0.8.2 until 0.8.5 is out); 0.8.5 replaces it, and its notes say so. No arm64 packages of it are built; arm64's newest is 0.8.2 and the Pis stay on it. 0.8.3 and 0.8.4
are installed on no Pi until the coordinator lifts the hold.

**0.8.5 is the next version any host moves to. Its gate runs on a6081514** (`release/0.8.5`, local, `build/wt-085`; the full-disk mend is merged into it). The first gate, on 6d13f0a6, was stopped for the mend and gave only its
check. Reasons and rulings: `2026-12-11-notes-085.md`. 0.8.5 is closed: a new finding goes in only if 0.8.5 causes it or makes it worse. Tag without asking again; only tests, notes and LLMS.yaml may differ from the gated commit, and
the coordinator gets that list.

**The forge hold of 13:18Z is void (the maintainer, ~17:05Z): the forge is a carbon copy of everything.

1. **The gate.** The bundle on all four Pis is a6081514. Scripts and bundle in `build/gate-085/`, on the Pis `/root/gate-085/<name>/` (`steps.log`, `done`).
   - Steps `gcc` (check, release) and `asan` (GTEST_FILTER: `Heads*:NodeHeads*:Lease*:Ledger*:NodeMaintenance*:MaintenanceGates*:MaintenanceSteps*:StoreRemove*:*/Heads*:*/CollectorBesideAFold*`), each with a claim `gate085`.
   - State at 15:04Z: `check` passed (13:27Z). **The release suite passed** (14:10Z, build node B, GCC: 1400 tests from 142 suites, 1397 passed, the 3 permission cases skipped and passed as nobody). **ASan passed** (14:38Z, build node E: 687 tests from 69 suites, then the 3
     permission cases as nobody; the Macha fixture suites ran in it; claim released). **clang passed** (15:03Z, build node B: 1397 passed of 1400, the same 3 passed as nobody, no warning; claim released). **docs passed** (14:33Z, on 590eb56d). **TSan (on a6081514) runs on build node C** since then (claim `tsan085`, `docs-tsan.sh`, `/root/gate-085/docs/` and `tsan/`). The crash case's four forms are in those suites. The repair runs stand.
     `run.sh` and `tools/ci.sh` run each step once and repeat no case.
   - **The gate record must say:** the 3 permission and TSan's 2 cases are counted by hand (a failure in `tools/ci.sh` after 0.8.5: `feature/ci-named-cases` 0c92bc4e, local, `build/wt-named`). Four cases owe no red run, 0.8.4 lacking what they
     call (three `HeadsReplica` ones and `TheRegisterSpacesWithholdEveryNodeEverKnown`). Void, and why: the wider repair's first pair, D's first two tries, the gate on 494e3d1b (a test did not compile after two merges; it never had a
     build, so this gate first proves the collector's and the shared author's mends together: name both suites with their counts). D does not cover a roll with heads on. C tried 0.7.1, not 0.7.0, which the live forge runs.
     The crash case's first three forms prove lines 255-256, not 257; the fourth proves 257 (lines before the mend). No process was killed and no power cut.
   - **The text is in** (590eb56d on `release/0.8.5`, local): reading at a named head and following notices, two nodes behind a third, the lease release fault and the head faults as known faults, the word on 0.8.4 for amd64. It differs from
     the gated a6081514 in CHANGELOG.md, LLMS.yaml, docs/guide/leases.md and docs/guide/registers.md only. Docs check and LLMS.yaml check pass on the Mac; the gate's docs step runs on 590eb56d, not on a6081514. Read against the coordinator's last ask (14:30Z): notes and guide name both
     lease faults, the release and the dead end, and say to check `standing()` before each action. Nothing is owed.
2. **Release.** Order for amd64 (the coordinator): the tag, the arm64 packages staged, the hosted x86-64 job runs the whole suite on the tagged commit and every failure is read (it stands in for `-fsigned-char`), only then the
   amd64 packages are built and their sha256s sent. Only Dannan's own amd64 packages wait for its mend. Both packages of Dannan are pinned at 0.14.1 in `deb.yml` and `gate-085/deb-in-trixie.sh`; check on the built debs that they
   admit `libdannan0.14` 0.14.2. The steps: docs check; LLMS.yaml check; merge to main and develop (CHANGELOG.md conflicts); tag; push both servers; packages (`deb-run.sh` on a Pi, the `deb` workflow for amd64); `release.sh -n`; stage; report by `build/staging-085.md`,
   then `build/answers-after-083.md`. The report names the path, the sha256s of both architectures, the counts with the 3 and the 2, and that the step by hand after a restore is tried on 0.5.0, 0.7.0, 0.8.2 and 0.8.5. At the tag
   check the notes' limits again (packing 128 MiB, extents 1 to 128 MiB, claims 1 to 1,000,000 a batch). Then the two answers owed (below), and a size each, no design, for Aonbharr's G3 (a register condition decided
   cluster-wide, or a write with an older lease epoch refused elsewhere) and G9 (a register commit that waits for a majority).
3. **Then 0.9.0 part 1. Both designs are accepted (about 11:20Z), in this order:**
   - **The restore guard** (`2026-12-11-restored-node.md`): A, B, C and D with the state-directory mark. Every case in the notes first, each seen red. The four answers to the host stay apart, and "cannot tell" is never shown as "not
     restored". An ancestor decided by the clocks alone never counts towards a majority. The birth-time reading is a function handed in. **Before D is merged the coordinator gets the exact error, when it comes and what a caller does.**
     **Started** (`feature/restore-guard`, local, `build/wt-guard`, 2fa4a158, on the mended 0.8.5, with the red tests of `feature/restored-node`). Part C's walk is written (WIP, syntax checked, not run): `history_is_ancestor_locked` says whether a
     link above the sought head is cut, and `accepted_head_is_ancestor_locked` answers no, by history or by clock. **The peer's answer is written too** (866f5365, WIP, its test before it,
     `HeadsMessages.AHeadBehindByItsClockAloneIsNotAnsweredAsHeld`; not run): `Replica::accept_commit` and `Space::accept` say when a head was dropped by the clocks alone, and only the frame's handler turns that into a no. Their bool
     stays, since imports and a node's own commits use it. No change on the wire. The no does not last: the repair round reads the peer's head and falls behind it or merges. **Next in C:** the whole case, a majority space with a restored
     node and peers whose history is cut. Ath's three asks are in the design's last section (late mark as an event; versioned enum; C's rule).
     **D is written** as the design's last section says (2fa4a158, WIP, syntax checked, nothing built or run): `Exchange::read_by_majority`,
     `Space::converged_by_majority`, `HeadLeaseRecords::commit_join`. Cases: three `HeadsSurvey.AReadByMajority...`, `LeaseHeads.ANodeAloneTakesALease`, and the restored node's now asks for the refusal's words.
     **The error is accepted by the coordinator** (about 14:45Z) with three points, now written (29f7ce57, WIP, syntax checked, not run): (1) a peer's head that moves during the read: the head it answered with is in the view, so it
     counts, and no second read is needed (`HeadsSurvey.APeerThatCommitsWhileItsHeadIsReadStillCounts` forces the commit between the answer and the fetch); and through `acquire`, `.ALeaseAcquireSucceedsWhileAnotherLeaseIsTakenInBetween`; (2) the read goes on at a majority and ends the calls still out, with no log line and no setting aside (`.AReadByMajorityGoesOnWithoutTheNodeItDoesNotNeed`, and
     `.ALeaseAcquireIsNotHeldByAPeerThatNeverAnswers` with `survey_call` at 60 s); `commit_join`'s other two reads use it too; (3) short of a majority the error names each node left out and why (`ComparedView::left_out`).
     **Public calls, decided (14:55Z):** the watch sits in `OwnFiles`, told under its lock after the mark is kept, posted in order; `Heads::restored(space)`, `Heads::clear_restored`, `Heads::watch_restored`/`unwatch_restored`, and the
     same read and clear for the state directory on `Context`; four answers in an enum, `cannot_tell` as zero; contract version 9, since a fifth answer may only come with a new one; the peers compared are those whose
     every head `Exchange::settle_heads` took, since the open; status `dagda.restored.marks` and `dagda.heads.<space>.restored_marks`. The SONAME is the whole version, so `NodeOptions`' new member breaks no host.
     The event and these calls are written (543b32f3), their tests and restore.md too (5fe65a5f), C's case of a majority commit by a restored node, and the changelog, lease guide and status list (8a51b71c, with 0.8.5's final text merged in). WIP, nothing built or run. Next: clang-format, then red and green on a Pi. Tell the coordinator the answer to (1) with the merge.
     **Part A is written and wired** (4aca67b0 and after; WIP, syntax checked, nothing run): `dagda/heads/own_files.{h,cpp}` (the self-naming file and the marks) in a replica's directory and in `<state>/ledger/`, through
     `Spaces::Services` and `NodeOptions::file_identity`; `Node::own_files()`. Cases: `heads_own_files_test.cpp`, one in `heads_replica_test.cpp`, `heads_restored_test.cpp` (whole nodes, real copies). **Left for all four parts:** each case
     seen red with its rule taken out, then green, on a Pi.
     **Part B is written** (`feature/restore-guard`; WIP, syntax checked, nothing run): `Replica::accept_own_commit`, `has_left`, `leave_author_of`, and `Space::commit_path`, which makes a commit again under a new author. Acts only
     where an identity reader is handed in. Cases: three in `heads_replica_test.cpp`, two in `heads_space_test.cpp`.
     For B, seen on the way: a node's own new commit found behind another head by the clocks alone is proof too that its numbers were used before, and today it is acknowledged and dropped.
   - **Journal damage** (`2026-12-11-journal-damage.md`), SECOND, between the guard and the repair: accepted, owed copies by (a). To show in it: an old frame of the same journal opens under the same key, so say why a block from before
     a truncation or checkpoint cannot come back after a power cut and be applied by the exception, or tell such frames apart. The reference counts' test first of all.
     **State:** `feature/journal-damage` (`build/wt-damage`, local WIP): the code is 68db2048, its tests follow it; all pass the syntax check, NOTHING of it
     is built or run. The code: one walk (`walk_frames`) under `replay`, `rekey` and `read_only`; `Synced::several` for the owed copies;
     `ObjectTrie::Options::before_emptied`, set by the reference counts (their clean state goes first) and the held ledger (its `seeded` marker goes first), which
     then open empty; claims refuse; `NodePack` refuses a frame whose length is damaged, since it reads nodes back by offset. The tests:
     `ledger_journal_damage_test.cpp` (new, the design's list). Changed, to report: `ADamagedOrRefusedFrameEndsTheReplayThere` (sealed journal; now
     `ADamagedLastFrameEndsTheReplayThereAndARefusedOneRefusesIt`), and the bed of the two reference count cases on a cut journal (now a torn last frame, since a part
     with whole frames behind it is gone past). Left, in order:
     1. The new tests red on 590eb56d's code, once, then green with the mend, and the ledger, heads and migrate suites with them.
     2. clang-format. The search's cost on a log at its bound, damaged at its first frame: measured once. (Guide, changelog and design are written;
        `read_only`'s users agree with the walk, by reading.)
     Found by reading, not shown yet: a claims log that holds frames and no checkpoint, opened under another key, is cut to nothing today. Decided: a first frame
     that does not open and is not the last is refused, because no crash leaves that where each append is synced; not for owed copies, where several
     frames share a sync and a crash can leave it. To tell the coordinator with the design's changes. Needs its own test.
   - **Running at 15:35Z:** TSan on build node C (claim `tsan085`, 873 of 1398 cases passed, no race reported), with ONE FAILED CASE:
     `NodeMaintenance.APeerGivenANewIdReleasesNothingItClaimedHereUnderTheOldOne`, "tree node unavailable" at the renamed node's commit. Cause, by reading: the replicator sends a commit's tree nodes before its head
     (exchange.cpp 1380-1409), but a peer that reads fetches the head from its writer and the nodes only when it wants them; the test waited for the head alone and stopped the only holder of the tree. The test's race, not the
     collector's. Mended in three cases of the same shape with `holds_tree_of` (release/0.8.5, the commit after 590eb56d; `build/gate-085/mend.bundle`); tests only, so the gated code stands. **Before the tag:** when the suite
     ends, build that commit in build node C's TSan tree and build node B's release tree and run the three cases once in each (`APeerGivenANewId...`, `AForgottenNodesLastCommits...`, `ANodeLongAway...`).
     The gate record says so plainly, and the file list for the coordinator gains `dagda/test/node_maintenance_test.cpp`.
   - **New finding, for the coordinator to place (not caused by 0.8.5, by reading only, no test):** a peer that takes a head by reading may hold it without its tree. If the writer is then lost for good, that space's commits and
     reads at the peer that need a missing node fail with "tree node unavailable", with nothing to mend it. Wanted: a forced test (hold the replicator's claims back, read at b, stop a), then either the head is adopted only
     with its tree, or the commit's evidence says the tree is nowhere else.
   - **The guard's first green run (15:28Z, build node B, e4025119 on GCC release with the fixtures): 835 ran, 823 passed, 2 skipped (permission cases), 10 failed.** By reading the failures:
     - *The test's scenario is wrong, the code as the accepted C says (history whole, so the clocks may not decide; the cut must lie above the earlier commit's generation):*
       `HeadsReplica.TheSetAsideTimeOfAHeadNoLongerHeldIsForgotten` (give `merged` a previous nobody holds), `.AnAncestorChangesNothing` (`old` at generation 3 on a missing parent, `covered` at 2, `now` at 4),
       `HeadsMessages.AHeadBehindByItsClockAloneIsNotAnsweredAsHeld` (`lost` at generation 7, not 8), `NodeHeadsRestored.ACommitUnderANumberUsedBefore...` (two commits after the backup, so that the peer's cut is above
       `again`). The first two are Macha's assertions with changed premises: report them.
     - *Test helper:* `opened()` in heads_restored_test.cpp opens a space twice (find it first); three `own.meta` files with heads on, the lease space's the third.
     - *Wrong expectation:* `LeaseHeads.ARestoredNode...` gets `lost` ("released at epoch 2; stands for <b> at epoch 3"), since a decides on its own record and the join finds b's: expect `lost`, then `held_elsewhere`
       at the next acquire. To be said in the guide and to the coordinator.
     - *The code's fault:* `HeadsCommit.ACommitWhoseNumberAPeersHeadAlreadyBears...`: equal clocks, so neither head is behind and both stand, but the commit is acknowledged under a number another commit bears. The mend:
       `Replica::accept` for an own proposal none of whose attempts stands: a held head whose clock already covers its dot is certain evidence; leave the author (replica.cpp, before the ancestor loop; it takes the place of
       the by-clock check there).
     - *Not yet explained:* `HeadsSurvey.ALeaseAcquireIsNotHeldByAPeerThatNeverAnswers` (the join ran past 10 s: what in `commit_join` waits for c's heads?), and
       `NodeMaintenance.APeerGivenANewIdReleasesNothingItClaimedHereUnderTheOldOne` (on the guard it fails for another reason: `renamed` is given the old author with too low a reserved number, so the guard rightly finds it restored; the helper `both_author_as` must give a number past the head's).
     After the mends: those ten and the suites they are in, once; then `python3 /root/gate-085/guard-reds.py`, once. Then the damage run: `damage.bundle` and `damage-run.sh` are on build node B in `/root/gate-085/`;
     `sh damage-run.sh /root/gate-085/gcc/src`; results in `/root/gate-085/damage/{steps.log,red.log,green.log,done}`.
   - **Repair of what nothing names, where the code changes (read 2026-12-11, nothing written):** `Repair::Restorer::restore` (store/repair.cpp:26-40) charges `_extent` for each object;
     `AvailabilityService::refresh` (store/availability.cpp:118-259) returns at 132 without an inventory and stamps the lists with `inventory->generation()` at 186, 199, 202;
     `survey_by_diff` (ledger/availability.cpp:57-104) filters at 74; `DistributedStore::repair_step` (store/distributed_store.cpp:4011, generation at 4061) is still to be read. First the
     charge, as it stands alone.
   - **Repair of what nothing names** (`2026-12-11-repair-unnamed.md`): the filter at the push, claims sent after the copy, CONTROL with one sender and the message bound. A copy left unclaimed when the holder stops between the two is
     accepted and documented; no wire change. The claim walk charges what came, not an extent. The returning-holder case is seen to fail once with the claims left off.

   - **A cancelled majority offer is taken for a silent peer** (accepted; by reading, 0.7.0 and 0.8.5 alike). Once a majority stands, `Exchange::confirm` stops the other calls; `push_history_to_peer` reads its own cancellation as
     "did not answer within 2500 ms" and sets a healthy peer aside for 30 s. Most such lines at Ilmarinen's B and C are this. Conditions: the third node still gets the commit, by push or the next round, within a stated time and with no
     further write; and every other place that cancels its own call and counts the missing reply against the peer (survey, object fetch, claims) is listed and goes into the same mend. The warning names space and generation. Test:
     three nodes, one slower, a majority commit; no warning, no setting aside.
   - **Small calls behind a bulk copy:** three nodes in a row, the ends never connected: a commit at one end reaches the other (the middle node carries it), and an entry sent while a large copy runs through the middle is
     answered inside its deadline. The cure is not a longer deadline.
   - **DATA credit held while waiting for memory** (by reading, 0.7.0 and 0.8.5; nothing is lost for good, so not for 0.8.5; told 14:08Z). A local read (`read_stages`) takes the credit, then waits in `read_memory` for an extent of
     Dannan's retained memory, up to `call_no_progress` (300 s) where the read has no deadline. Four background reads fill the 4 background leases, 64 of 128 MiB, and everything behind them waits. Mend: memory first, then credit.
     **Accepted for 0.9.0 part 1** with two conditions: every path that takes both is listed and takes them in that order; and it is said what a read holding memory does while it waits for credit, so the wait is not only turned round. A
     read with no deadline does not wait 300 s unseen: the line names who holds the memory, as the credit's line names its holders. Paths found that hold credit while waiting for memory: `read_stages` in distributed_store.cpp
     (about 2615, 2636, 2659). **All callers read at 0.7.0 (14:50Z):** only `read_stages` (both halves) takes both; every other one (writes, server, repair, removal, checks, local copies) holds credit for local disk work alone,
     and none across a call to a peer. `data_work.cpp` is the same file in 0.7.0 and 0.8.5. To repeat on 0.8.5's `distributed_store.cpp` when the mend is written.
     Test: the budget filled by held buffers, four such reads, and background work that needs no buffer is still admitted.
     **Ilmarinen's eight lines, whole** (site C, 0.7.0, 2026-12-10 18:20:47 to 18:20:52Z): each 120000 ms "with no release anywhere", used 64 of 128 MiB, `lower_active` 4/4, no viewers; asked by loaders and speculative reads
     of 16 to 24 KB and of 16 MiB. The slots refused, not the bytes. The four need not be large or transfers: a read is charged a whole extent whatever its object's size. They waited for memory or on the disk; slow links can be
     behind it through the memory that messages in flight hold, not through the credit. Not proved: no line says who held the memory. None since. The window is already measured against progress (any release starts it again), so it is
     no longer deadline that is wanted. **To weigh in the mend, the coordinator's:** a small loader must not wait behind four speculative reads (one slot never speculative). Mine first: memory before credit, and a read charged what the
     index says its object is, not an extent; the slot rule only if the forced test still shows a loader kept out (agreed by the coordinator). Two additions of his: the line says what each holder waits for (memory or disk); and a local copy refused for want of credit
     says so, not "503 stopping" (distributed_store.cpp:1182 in 0.8.5), which is free to change: no caller compares the text, here or in ten peers (searched 14:52Z; tell him with the mend).
   - **Louhi's two** (accepted; a design note to the coordinator before the code). 1: a head a read or a notice names can be let go between two pages. Hold it, bounded by number, age and bytes, with a typed "head not held". 2: a notice
     can arrive before the view has moved. Post it after, queued in order under the watch lock. Conditions: a reader's hold outranks a notice's, tested by a paged load under writes that fill the bound; the cost in memory on a 4 GB node
     is stated, and the bound answers, never waits; no handler runs under the lock, with tests that read `current()`, commit and close the space from one; a hold ends with the space and the node's stop; a held head named in the
     inventory moves the generation numbers, or the note says why not. Also a test of two branches: the notice names the peer's, `local` gives the own, `get_register_at(after)` sees the key and `changed` lacks it.
   - **Tests that rely on repetition: the full list is `TODO/2026-12-13-repetition-list.md`** (the sweep of 2026-12-13; each entry has its race and the hook or latch that pins it). Ten rely on repetition, the three below and seven more:
     `HeadsReconcile.ConcurrentReadsDuringDivergenceProduceOneReconciliation`, `.TwoNodesFormingAtOnceConverge`, `.NodesSeekingDifferentCopyCountsForkAndMerge`, `HeadsReplica.ADeltaChainReusesABoundedMaterializedHead`,
     the four-writer half of `HeadsCommit.MutationsGoOneAtATimeAndACommitHoldsNoReader`, `LedgerReferenceCounts.TotalsAreReadWholeWhileTheCensusSetsThem`, `LeaseKeeperTest.ConcurrentTakersLeaveOneStanding`. Ten more order their threads by a sleep or a timed wait
     (store_data_work, store_distributed_store, node_seams). **One can fail falsely, so it comes first:** `StoreDataWork.ACreditDeadlineIsOnTheInjectedTime` reads `time.now() + 10s` on the waiter's thread (store_data_work_test.cpp:98).
     A thread that starts after the step gets a deadline past it. Mend: take the deadline before the launch, and wait for `loader_waits == 1` before stepping (confirmed by reading). Every mt19937 seed is fixed.
     `NodeId::random()` varies which sibling wins a merge from run to run; the assertions hold either way.
     DeleteStress's races: `TODO/2026-12-13-delete-stress-races.md`. Earlier text: `LeaseFence.ConcurrentActionsNeverLowerTheFloor`, `LeaseKeeperTest.OneKeeperDecidesFromManyThreads` and the threaded half of the object trie's snapshot
     case become forced cases. `DeleteStress` is not deleted: list the races it was meant to meet, write each as a forced case, and the name then holds those cases. **After the gate and the tag, not before:** read and report the other about 20 files
     that start threads, and the seeded model tests.
   - **A release of a lease that missed its majority can end another node's live claim** (Aonbharr's finding, confirmed by reading 0.8.5; no test yet). H releases at epoch + 1 without a majority; the commit stays in H's head and is
     offered at the heal; N has claimed that epoch meanwhile, a little later, and `beats()` (lease.cpp:12) lets the earlier time win. The same for a claim that missed its majority against one that has it. Ilmarinen's case is the
     likelier: a run at B or C that ends while A is away. Nothing in Dagda acts under a lease, the collector included, so it does not hold 0.8.5. **Beside it:** after such a release the node's own `read` answers nothing, and its
     next `acquire` proposes epoch 1 and is `lost` each time, until another holder is recorded or the node restarts (head_records.cpp:71-125). **Accepted for 0.9.0 part 1** (the coordinator, about 14:20Z), in one design note with Louhi's two: no change of the merge, since
     old and new nodes would then fold one pair into two different heads; a release is written with the greatest time, so any claim of that epoch beats it in every version. Check first who reads `since_unix_ms` (the removal
     mark in `standing_lease` compares with it). Claim against claim waits for the lease records. Forced tests, red first: release without a majority, claim across, heal, the claim stands; release so, then acquire at the same node.
     **The note must answer five points:** (1) the readers of the time field in 0.7.0 to 0.8.5 too: anything that refuses a time far ahead, takes an age from it, carries it into a clock or overflows on it; (2) a claim that missed its
     majority will then always beat a proper release of that epoch: who ends it, when its node was told it got nothing, and what that node does on finding its own name in the record (a third forced test); (3) the next acquire starts
     from the highest epoch the node has seen, never from 1, and whether a claim or a renewal that missed its majority meets the same dead end (by reading, the claim's path is sound); (4) what a release answered as done by a majority
     of the active nodes tells its caller, that it is not a majority of the members included; (5) what `standing()` promises: it reads this node's own record and asks nobody. It says plainly that claim against claim waits for the
     lease records. Lir, Ath and Louhi use no lease in code (the coordinator searched); Manannan is asked about its coordinator.
   - **Guide and LLMS.yaml on registers** (the coordinator, for Manannan): a value made from an earlier read is written with `RegisterExpect` for the version read, or absent; on a conflict the whole decision is made again from a new
     read; the condition does not cover two nodes committing at once, until G3. A removed and remade register never shows an old version: `next_stamp` is above the highest stamp the head has carried (told Manannan; no test yet).

   - **To consider:** a register space's `known_generation()` sees only a peer at a HIGHER generation (register_reachability.cpp:141), not one at the same or a lower generation whose head is known and not accepted. Claims and the
     grace protect its objects then, not the gate. Found while answering Macha's counter (13:08Z: one number that moves with the accepted set, plus one while a peer is ahead, is sound for the gates, the sweeps and the union).

   - **A released CONTROL object given back** (Macha's question, answered by reading 13:00Z; costs space and traffic, loses nothing): a release or a sweep does not drop the CONTROL debt, whose target counts absent nodes, so
     `settle_control_owed` (distributed_store.cpp:2193-2291) fetches a swept object back from a peer and claims it again, a full grace starting over, until the absent node returns or Dannan forgets it. Offer debts the same. Test first:
     three nodes, one away, an object released and swept on both others stays gone. The debt must end with the release or the sweep here, without dropping the debt of a commit whose object has not arrived yet.

4. **0.9.0 part 1's "repair what nothing names", tests seen red on 0.8.5's code** (`feature/repair-unnamed`, local, `build/wt-unnamed`, c5dc921b; results and rule in `2026-12-11-repair-unnamed.md`):
   `StoreRepair.AReplacedNodeGetsBackWhatNothingNames` red, its control green; `NodeMaintenance.ARepairedCopyGoesWithItsRegistersClaim` red, the leak of a repaired copy that carries no claim, now in 0.8.5's
   known limits. Sent to the coordinator 07:34Z. The holder-away case is written and green today: a guard for the fix. The case with a provider
   (`StoreRepair.AReplacedNodeIsNotSentWhatTheOwnerLetGo`, c5dc921b) passes on 0.8.5's code (build node B, Clang Release, 07:50Z, 2 of 2 with its control case). Its first form (9d1d2170) failed by
   a wrong expectation, not a fault: a node brings back what its OWN claims name (requirement L23, `ledger/claim_walk.h`), and the loss of a DATA disk leaves those standing. The older peer's case waits for the CONTROL question to exist.
   **The survey's cost is measured** at 10,000, 100,000 and 1,000,000 objects (scratch branch `survey-cost` 9b737bb3, `build/wt-survey`, never merged) and sent to the coordinator.
   **The design's points are settled by reading**, in `2026-12-11-repair-unnamed.md`: the filter is asked at the push, so the survey costs the comparison alone; claims follow the DATA copy
   where only register spaces are open; CONTROL held counts whenever there is no owner. CONTROL's share of the link is settled too
   (the same credit, window and queue; one sender; a bound on messages). A holder that stops between copy and claims: accepted, documented.
   Found beside it: the claim walk charges a whole extent for each object it brings back, however small; `SmallClaimedObjects.ComeBackForWhatTheyWeigh` is **RED for that
   cause** (f434d2ad, build node B, Clang Release, 09:59Z): nine extents of credit bring back 9 of 64 objects of 4 KiB, DATA and CONTROL alike. The run at 3928b320 (0 back) is void: the case's link was
   100 KiB/s, so it never earned an extent.

5. **For 0.9.0's port, from the link check against Dannan 0.15.0** (done, `COMPLETED.md`): a `SimNodes` configure hook reads its node's wall clock from `nodes.clock(i).unix_ms()` (Dannan c976a24);
   the scratch branch `link-015` (`build/wt-015`) is never merged, and no gate of 0.9.0 counts on it.

**The forge is publicly readable.** A fix for a fault that an outsider could use stays on this machine, with a bundle under `../backups`, until its release. The full-disk mends are not of that kind.

**Waits:** the coordinator's word on the install hold. Ilmarinen's three questions no longer matter: its store was made by fc97bdc, which takes a random author where
there is none (confirmed in the code). Dannan waits for nothing of ours.

**Findings for 0.9.0 part 1 (2026-12-11, from Ilmarinen's question):**

- **A restored node loses acknowledged writes (0.5.0 on). First in 0.9.0 part 1, ahead of everything there (the coordinator).** It reuses commit numbers its peers have seen;
  `accepted_head_is_ancestor_locked` (heads/replica.cpp:923-935) takes its head for an ancestor by the clock and drops it, silently, while it has made fewer commits
  since the start than after the backup. Cure: the author design (with the lease records); for 0.9.0 part 1 a smaller guard, its design to the coordinator before code.
  It must cover: commits acknowledged before any peer's head is seen; the new number already past the old one, so two commits bear one number; what a majority
  commit's evidence says when the peer drops the head.
  - **The design, accepted: `TODO/2026-12-11-restored-node.md`.** The node sees that its files are a copy (a file that holds its own inode and birth time) and takes a
    new author before its first commit; clocks stop deciding ancestry where history can. All its red runs are in.
  - The design must also say (the coordinator, from Ath's inode numbers): the sign the host gets that this node was restored and took a new author, per space or
    per node, readable after a restart, and what it means for commits already acknowledged; when it can come at the earliest, and whether a host can ask at start if
    its peers' heads have been seen (`caught_up` with `peers_compared` is the likely answer; Dagda refuses no commits); whether the host's values stay byte for byte
    the same when the node's commits are written again under the new author.
  - The tests: `feature/restored-node` (local, `build/wt-restored`, 3b15de3c: twelve `HeadsReconcile.ARestoredNode*`, the two further harms, the two on cut history, the lease); the first three also on `restored-070`, `restored-082` and
    `restored-050`. Results: `COMPLETED.md`, "0.8.5's runs before the gate".
  - The step by hand is proved on 0.5.0, 0.7.0, 0.8.2 and 0.8.5's code.
  - **Two further harms, red on 0.8.5's code** (f3815f00, build node B, Clang Release, 07:10Z, 2 of 2 failed, each at its own assertion): a majority commit of the restored node is answered as
    held by a peer that dropped it, and is lost; a claim at a covered number is collected at a peer, and its DATA object with it, before the head arrives.
  - **Two more red** (3b15de3c, build node B, 07:12Z; 2 of 4 failed as expected): a head that whole history does not join is dropped by its clock; and two nodes are told they hold one
    lease at one epoch, which any node with an old view can do, restored or not. That one has its own mend (the draft, "Leases").
  - **The design is accepted** ("Resume here", item 3).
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
  - **Answers written, by reading: `TODO/2026-12-11-upgrade-check.md`** (the real open over an overlay recommended; open takes every pack for writing, which must change first).
  - **Owed to the coordinator at the tag:** its size; whether open's checks come apart from its writes with open unchanged; whether it can be built on 0.8.5's own
    code; a simpler way if there is one. Its preference: second in 0.9.0 part 1, after the restore guard, or a release of its own if small.
- **Owed to the coordinator once 0.8.5 is tagged and staged, before the repin to Dannan 0.15.0:** the answer on the hybrid clock, written:
  `TODO/2026-12-11-hybrid-clock.md` (check its line numbers at the tag, then send). Registers alone are ordered by a stamp. **Manannan's case is so:** the stored head's stamp
  never reaches the clock, and the node acknowledges writes that no peer takes until the wall catches up, with a debug line only. It goes beside the restore guard in 0.9.0 part 1,
  design first; open: whether such a commit is refused, which needs a way to write the registers again under right stamps.
- **A state older than a register space's tombstone window can bring removed keys back** if the node has commits its peers never saw (before it stopped, while cut off,
  or before it caught up). A head the peers' clock covers is dropped and revives nothing. The same for a running node cut off that long. After the repair of what
  nothing names. The design must say: what a node with a wrong wall clock does; that nothing of the old node's own commits is deleted and the operator is told which
  space, how old and what to do; that nodes all equally old start normally.
  Draft: `TODO/2026-12-11-tombstone-window.md` (the common base cannot answer it: its tree is not kept; the cure is
  each register naming its writing commit, in the change of stored form; 0.9.0 part 1 gets a notice only. A recommendation, not yet sent).
- Leases have no such fault today: no product code removes a name, so no epoch starts again (read; the draft's section on leases). It is a condition on the lease records'
  change: a name taken out must not let its next taker start at an epoch given out before.

0.8.5 states both limits (notes, restore.md, registers.md); its scope stays closed.

**After it, in order:**
- **0.9.0 part 1:** repair of what nothing names, DATA and CONTROL (`2026-12-11-notes-085.md`; draft
  `2026-12-11-repair-unnamed.md`; the survey's cost to the coordinator before the fix is built); the
  truncation bound for a node never idle; the way out for claims under a node's id, with the count and bytes of claims kept per node id (`2026-12-11-notes-085.md`), **on a condition** (the coordinator,
  2026-12-11): the design first shows that no claim a commit to a non-register space made is released when nothing names its object, the space not
  open or without a usable head there included (`listed_elsewhere` skips such a space; today the known nodes clocked at zero cover it). Tests first:
  no owner, one register space and another space with DATA claims, nothing of the other released or swept; the same with it not open; the same on a
  node restored from an older backup. Each runs with the other space writing under the node's id, as in a store 0.5.0 made, and is seen to fail once
  with the known nodes' clocking taken out (`register_reachability.cpp:257`) and nothing in its place; a random author, whose claims are never
  released, is the second case. One case more: a register space is opened, or a peer whose head lists the id comes back, after the owner has
  begun to release; no release made on the old view may be possible where that head still needs the DATA. If the design cannot show it, the rule stays out; a status key for both owed counts;
  **damage in the middle of a journal refuses** (draft: `TODO/2026-12-11-journal-damage.md`; to the coordinator first: after a power cut a later unsynced frame can be on the disk and an
  earlier one not, which is an ordinary crash and must open; show where the journal syncs, refuse only for damage before something synced; the damaged
  trie node taken for a tear, `ledger/object_trie.cpp:449`, goes with it); then the stuck holder's stale survey (`availability.cpp`: it surveys again
  only when the peers change, a peer's used space shrinks, it loses something or its inventory is rebuilt). To answer for Ilmarinen: a debt that
  cannot be recorded is only logged and the write stands; still so for both kinds (`note_owed`, `note_control_owed`). Should the evidence say it?
- **No attempt of a commit stamped after its deadline (Lir's need, by the coordinator, 2026-12-11), in the first release after 0.9.0 part 1 that touches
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

**Asked at 0.8.5's staging and answered (2026-12-13):** see Decisions.

## Later work, in order

Nothing here starts before 0.8.5 is tagged, unless "Resume here" names it.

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
(`dagda/heads/clock.{h,cpp}`) is written with its tests, and the fence takes (epoch, `GrantId`: author and start's tag) since 2026-12-11 (c2e4a491). Left for later: tests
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
   **State (the branch's tip b5a17f76, pushed; 93 of 93 lease, clock and claimed-collection cases pass at a70393dd, build node E, Clang Release, 11:02Z; since then formatting only):** the fold, the commit rules,
   the codec, the tests (the two through the contract and the real exchange among them), the fuzz corpus, the fence, the changelog and the guide are written; so is `heads/clock.{h,cpp}`, used by nothing yet.
   Two faults of our own found on 2026-12-10 and closed there: 65,536 of the longest names come to 270 MB, past the 128 MiB a message may be, so a new name is also
   refused past 16 MiB of entries (`LeaseSpace::has_room`); and the list of unconfirmed claims kept a lost claim's name for ever.
   **Each of the 18 rules taken out once fails a test** (`build/lease-broken.py`, build node E, 11:05Z). Next: the clock's users, a holder handed its `GrantId` (`Acquisition` and `read` carry it, the guide's
   "Fencing" says to send it) and the ledger's rule, best after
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
- **Answered (2026-12-13, Decisions):** holders per commit (Lir's and Aonbharr's, below) and range erase (above) are both accepted as general features.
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
Mimir). On the 0.8.x line, Dannan 0.14.1. Branch feature/durable-store, worktree `build/wt-durable`, not pushed, tip 4a247983: the gate commit
5fc3567e, `feature/clock-growth` and `feature/owed-counts` are merged into it, 0.8.5's work still to come. **Its first build since those merges,
and the suites they touched, pass:** 226 of 226, none skipped (build node B, Clang Release, 4a247983, 2026-12-11 10:27Z, fixtures set; agreement, context, retention,
SimStore, DistributedStore, messages, owed copies, clocks, registers). Four rules taken out in turn, each
failing its one test and no other of the five run (10:29 to 10:31Z, `/root/collect/durable-broken/`): the old CONTROL claim's answer (`Context.EachNounCompletesOnTheCallersStrandOnATwoNodeCluster`), `whole_cluster()` answering
false, `founder` ignored, the rosters ignored (the three lone-node cases). The whole suite waits until it stands on 0.9.0 part 1. The code is written and its 21 tests (`AgreeDurableStore.*`) pass on build node B (release build, 2026-12-10), the three for the
damaged last write seen failing without the note. The whole suite with them: 1340 ran, 1337 passed, the 3 permission cases
skipped (rerun them as nobody). Dannan has the results of the note and the listing
test, and Ilmarinen the restore test's. Dagda 0.8.x does not use `dannan::agree`; Dannan's `recover()` fix is in 0.15.0. **It merges after 0.9.0 part 1** (the coordinator). What is left is its suite and squashing it onto develop. Values: Mimir now wants 512 MiB (Redis's limit), in place of 256 MiB; the format allows it.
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
format change). Mimir marks and sweeps nothing. **Its crash and fault rules, each taken out
once** (build node B, Clang Release, 4a247983, 10:33-10:46Z; 30 rules, `build/agree-broken.py`): about half had no test that failed without them, the whole full-disk path among them. Tests written
(`feature/durable-store` 34242a42, local): `AFullDiskRefusesTheKeepAndNothingElse`, `OneFailedSyncAmongGoodOnesStopsItAndWhatTheNextOpenReadsIsDurable`, `ABatchWithAHoleInItIsCutWhole`,
`AFrameAfterOnesWrittenLaterIsLostState`, `AnOlderMarkerIsLostState`, and three made stricter; 26 of 26 pass (build node B, 10:46Z). Then the rest of the missing tests and
the two faults below: **30 of 30 pass at c7747f26 (build node B, Clang Release, 10:59Z), and every rule taken out fails a test but the three below.** Claim `agree` is released.
Rules that stay without a test, and why: the directory sync after a new segment (the marker's own directory sync follows; only a disk that keeps a rename and not the earlier create needs it, which
the simulated disk cannot do), the sync after a cut batch (needs a disk that writes back unasked), and a name whose value is gone (any missing frame is a gap first; a guard against our own compaction).
One rule was dropped as dead: a gap before the newest segment, which the marker's synced number always catches.
**Two faults at open, found by reading (2026-12-11), mended on the branch, green, and each seen red without its mend (10:57Z):**
1. After a failed sync Linux may mark the pages clean and keep them cached, so the next open's sync succeeds and writes nothing; a vote read from the cache is answered from and lost at a power cut.
   Open now writes again the frames after the last sequence vouched for, then syncs, and refuses to open if that sync fails (`WhatAnOpenReadsAfterAFailedSyncOutlivesAPowerCut`, over a cache of
   the test's own, by the byte). Dannan (10:50Z) agrees, has no such log, and proposes a `sim::Disk` mode for 0.16.0.
2. A process that died between the marker's rename and the directory's sync left a name nothing made durable: a power cut then brought the older marker back beside a segment it does not know, and the
   store refused to vote over nothing lost. Open now syncs the directory (`AMarkerReadAtOpenOutlivesAPowerCut`). Read through and sound as they are: the marker's own bytes (always written whole),
   the floor (an old segment goes only after the marker's directory sync), the note (claims less when lost).
Then the same bench for keeps a second, one space and eight, beside
the device's own sync rate (its directory on the disk to measure, nothing else running there), to Dannan, Kvasir and Ath
(Kvasir asks that no shared log be built before the figures). The changelog entry is written. Squash the WIP commits
before the merge.

- Status does not publish the two owed-copies counts, so an operator cannot see when the next node may be taken. Add
  `dagda.store.owed` and `owed_control`: written with their tests on `feature/owed-counts`, built and passed in the run above. For
  DurableStore's release, with the page.
- **Docs gate, found 2026-12-10:** 0.8.4's docs step failed on two undocumented options in `store/availability.h`; fixed in
  1d9ab558 (comments only) and the step passes. The gate reads only the headers listed in `docs/CMakeLists.txt`, so a branch can
  pass with a new header unread. The headers each branch changes are now listed (durable: `agree/durable_store.h`,
  `ledger/retention.h`, `store/messages.h`; credit: `store/repair.h`; extent: four; lease: four), and their public declarations
  need comments before those releases: durable's, repair.h's (on feature/repair-credit) and the lease headers' are
  written, each checked against the code, and those three branches pass docs-check.py; extent's other four are written too, and it passes
  once repair.h's comments reach it with the credit branch. Check from `build/` with `python3 docs-check.py wt-<name>` (the Mac's Doxygen, a second).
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

**Ath's finding on 0.8.2 (2026-12-10, via the coordinator), a defect: written** on `feature/durable-store`, as its own
commit so it can ship alone: in a cluster of one, a read of an object the node does not hold ended unavailable, never
not_found. Dannan 0.14.1 has the roster the fix needed (`Nodes::members()`: persisted, only a retire shortens it). With no
peer asked, not_found now needs that roster and the known nodes to be this node alone, and the host's word
(`DistributedStoreOptions::founder`, Decisions). Three tests (`DistributedStore.ANodeThatIsTheWholeCluster...`,
`...ThatMayHavePeersItHasNotMet...`, `...WhosePeersAreDown...`), passed in build node B's suite, and each seen failing
with its rule out (2026-12-11). Ath is told (10:32Z) that it must set `founder`, and that it is in no release yet. The same branch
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
   (`register_migration_consumer(name)`, `migration_done(name)`, `2026-12-06-layout-v20.md`). Then the v20 cut (forced: a release after the prepare), on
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
- **Dannan 0.15.0's atomic commit, for DurableStore at 0.9.0** (Dannan, 2026-12-11; feature/crypto-ports ebdc4da, not tagged). The store keeps
  `AcceptorState::set_version` with the state; one stored before 0.15.0 has none and is given its slot's `served` version (DurableStore ships first on 0.14.x, so such stores
  will exist). **Given once, durably, and to every name of the slot before that slot's record can change** (settled with Dannan, 2026-12-11; not at a name's first load: a
  name nobody loads before the slot moves would get the later set's version, and a forgotten name could come back). So at the first open on 0.15.0, before the store
  answers anything, the `served` version is written down once per slot, and a state without a version reads as having that one. Test first: a store the 0.14.x release
  wrote, a name never loaded since, the slot moved to a newer set, then the name loaded: it has the old set's version. A state older than the serving set's is answered as never accepted. `AcceptorState::replaces`:
  where it comes with a value, the value replaces what the store holds, is not merged into it, and the flag is never stored; a test for each.
  Also: wire version 3 only, so a cluster restarts together (for 0.9.0's notes); an own HlcClock supplies `out_of_bounds()` and `now()` can refuse more than 5 s ahead of
  the machine's clock (with the hybrid clock answer); every component's logger needs a sink (`status::NullSink` for none); a failed `advance_counter` moves nothing.
  Being built: libdannan exports only what is marked `DANNAN_API`, and Boost.JSON; `dannan/listen/detail.h` and `dannan/http/head.h` go. Dagda names nothing in a
  `detail` namespace of Dannan's (searched, 2026-12-11); a link of all targets, tests and fuzzers against that build is the real check
  ("Resume here", item 7). Also in its changelog: custody v2 with `dannan-custody upgrade`, cluster key v2 (`cluster_key_v1` for 0.15.0 only), `Nodes::stand_down`, the library package libdannan0.15.

Owner Dagda unless named; each waits on nothing but its turn unless stated.

- **IoC fixes** (audit with the coordinator, 12 items): after the mission, but items 2-6, 8, 9 with the lease secret.
  Item 13: Dagda's own threads and timers run on real time, so `test::run_paced` (`test/fixtures/sim_nodes.h:39-64`)
  holds simulated worlds to real time in every consumer's suite; fix with injected executor and clock ports stepped
  by the test, which also puts Dagda's threads and disk on the SimNodes schedule. Item 14 (found 2026-12-13): five library
  headers default a parameter to a process clock, a process-global default the rule forbids: `heads/space.h:392` (`SpaceServices::wall`),
  `heads/register_map.h:260` (`steady_time_source()`), `ledger/collector.h:70`, `node.h:337`, `store/local_store.h:212`. Mend: no default,
  the root passes the clock; the check test below must fail on each. Then an IoC check test (port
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
- **Mimir holds values whole in DurableStore (its own release after 0.9.0 part 1; once called 0.11.0), at most 256 MiB** (the maintainer, 2026-12-08, relayed by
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
