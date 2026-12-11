# Repair of what nothing names (0.8.6): the design, and what its survey costs

A draft. No code of the fix and no measurement yet. The coordinator gets the cost before the fix is built.

**Red on 0.8.5's code** (`feature/repair-unnamed` 883aeca6, build node B, arm64, Clang Release, 07:33Z; three nodes, three copies, no provider, no register space, one node replaced, 90 s of passes
on every node). `StoreRepair.AReplacedNodeGetsBackWhatNothingNames`: its whole store replaced, 4 of 4 DATA and 4 of 4 CONTROL stay missing; its DATA disk alone, the 2 nobody claimed stay
missing and the 2 it had claimed come back, fetched by the node itself. The control, the same with the DATA named by a provider
(`...GetsBackTheDataAnInventoryNames`), gets all 4 back in both: green. Three runs before it are void, each stopped in the test's own setup.

## The hole

Repair copies to other nodes only what the node's inventory names, and only a `ReachabilityProvider` (the owner's, or from
0.8.1 the register spaces') makes an inventory. Without one `AvailabilityService::refresh` returns at once
(`store/availability.cpp:132`) and `repair_step` has nothing to push. CONTROL is in no survey at all. So a disk lost for good
leaves everything else one copy short until the host writes or refills it.

## What the survey already pays for

The survey compares this node's whole record of held DATA with each peer's, trie against trie (`ledger/trie_diff.h`). The
inventory is not what is compared. It only filters the differences (`ledger/availability.cpp:74`, one lookup for each) and gives
the list of what this node should hold and does not (`not_held`, one pass over the named ids when something changed).

So widening the filter from "named" to "named, or claimed here" asks a peer nothing more:

| Part | Today | With claims |
| --- | --- | --- |
| Questions to a peer, DATA | by the difference between the two held tries | the same |
| Lookups here | one in the inventory for each difference | one more, in the claims trie, where the first says no |
| What is missing here | a pass over the named ids | a second pass over the claims, when the claims changed |
| Nothing differs | one root question a peer | the same |

On a host with no provider the survey itself is new: one root question for each peer and survey, then the difference.

**CONTROL.** The store of CONTROL already keeps a held trie (`ledger/control`), and a question on the wire already names the trie
it asks about (`TrieName`, one value today). A second name gives CONTROL the same diff: one more root question a peer, then the
difference. An older node refuses the name, so it counts as not answering for CONTROL, and must not fail the DATA survey with it.

## To settle before building

1. **What a claim entitles an object to.** A claim on this node says an object is kept here. Repair that pushes it must not bring
   back what the owner is letting go: with a provider registered, an object claimed and no longer named waits for its release, and a
   peer that has already swept it lacks it. Pushed again it stays there unclaimed until the peer's grace has run, and is swept
   again. Either claims count only where nothing that could name the object is registered, or the collector's marks are
   consulted first.
   **What may remove an object, read in the code (release/0.8.5).** The collector's gates and an instant delete both need a complete inventory (`remove_here`, store/remove.cpp:76-85),
   and repair drops a copy only where enough others hold it and none here claims it. `DistributedStore::erase_all` deletes without one, but `Context` does not offer it and no host
   calls it (Macha does in one test). So there are three cases, not two:
   - *No provider, no register space open:* there is no inventory, and nothing is ever removed. Everything held counts.
   - *No provider, a register space open (0.8.1 on):* there is an inventory, and it names the registers' objects only. DATA goes only if it was claimed here and every claim is
     released (`data_sweepable`, node.cpp, `ensure_collector_locked`); DATA never claimed here stays for good. So everything held counts except what was claimed and released.
   - *A provider:* what is named, and no more, as now.
   **What follows for the fix:**
   - The holder decides and pushes. Only it knows whether its own claims on the object were released; a node that pulls what a peer holds would fetch what that peer is about to sweep.
   - A copy has to bring its claims. In the second case a bare copy on the new node has no claim and no release, so that node never sweeps it: each repaired object would be
     kept there for ever after its release. Read: today's pushes carry none (a bare `put_object`,
     store/distributed_store.cpp, the repair step's `send_now`). The message that claims on a peer exists (`retain_objects`, one dot and its ids), so no new wire form is needed.
   - **A leak that is there already, shown by a test.** No provider, a register space open: an object a register names is repaired onto a node that never had it. The register
     then moves on, the claims are released and the other nodes sweep their copies; the repaired copy was never claimed, so `data_sweepable` keeps it for ever. Space is lost, no
     data is. The test asks: nodes, a register naming DATA, one disk replaced, repaired, the register overwritten, grace passed: no node may hold the old object.
     `NodeMaintenance.ARepairedCopyGoesWithItsRegistersClaim` (`feature/repair-unnamed` 7cdd0820; two nodes, the second replaced whole; 0.8.5's code; build node B, arm64, Clang Release,
     07:24Z): red. Three hours on, with a grace of two, the first node has swept the object and the repaired copy still stands after 90 s of passes on both nodes.
   - A holder that was away while a claim was released still shows the claim, and may push to nodes that have swept the object. With the claim carried, they release and sweep it again.
     Without it, it stays on them for good. `NodeMaintenance.AHolderBackAfterTheReleaseLeavesNoCopyBehind` (29046346, build node B, 07:35Z): green today, so it guards the fix. It does not
     show whether the returning node sent anything; with the fix in, it must be seen to fail once with the claims left off the copy.
2. **Who pushes.** Every holder sees the same peer lacking the object. Today's order of owners must hold for claimed objects too.
3. **The claim travels with the copy, or not.** A pushed object nothing names and nobody claims at the receiver is never swept while
   that node has no provider, and is swept after its grace once it has one. Repair claims nothing today.
4. **What starts a survey.** An inventory's generation does today. Claims need a stamp that moves when they change and is cheap
   to read. A host that claims all the time must not survey all the time: the duty share bounds it, as for a changed inventory.
5. **The lock.** The claims ledger's lock is held across its journal's sync. A lookup for each difference, against an empty new disk,
   is one for each object held. It has to read a snapshot, not the live ledger.
6. **CONTROL's places and pace:** every node, as `Context::Control::offer` has it, and how its bytes share the link's credit.

## To measure, on a Pi

A node holding N claimed objects and nothing named, N at 10,000, 100,000 and 1,000,000, DATA and CONTROL: a survey where nothing
differs, where one object differs, and against a peer with an empty disk. For each: time, questions asked, bytes, memory, and how
long a claim made meanwhile waits.

**Measured** (`survey-cost` 9b737bb3, build node B, arm64, Clang Release, one peer, its trie answering in process, so no network in the times; tries opened again for each step, the kernel's
page cache warm). One run of each, 07:39Z to 07:45Z:

| Objects | The peer | Diff alone | With a claims lookup for each difference, live / snapshot | Questions | Reply bytes |
| --- | --- | --- | --- | --- | --- |
| any | holds the same | 0.1 ms or less | no lookup | 1 | 40 |
| 10,000 | lacks one | 0.1 ms | 0.1 / 0.1 ms | 3 | 12,486 |
| 100,000 | lacks one | 0.2 ms | 0.2 / 0.2 ms | 4 | 18,964 |
| 1,000,000 | lacks one | 0.2 ms | 0.3 / 0.3 ms | 4 | 21,580 |
| 10,000 | holds nothing | 6.4 ms | 11.9 / 12.7 ms | 3 | 1,074 |
| 100,000 | holds nothing | 0.51 s | 0.99 / 0.97 s | 107 | 206,434 |
| 1,000,000 | holds nothing | 1.44 s | 3.05 / 2.93 s | 134 | 263,230 |

A claim made every 5 ms during the survey of a peer that holds nothing, p99 and longest: at 100,000 objects 4.1 and 10.9 ms live, 0.8 and 0.8 ms snapshot; at 1,000,000 3.3 and 49.2 ms
live, 9.9 and 17.8 ms snapshot (with nothing surveyed about 1 ms p99). The two sizes disagree on p99, so one run each does not choose between live and snapshot. Peak memory at 1,000,000:
about 84 MiB above the start for the diff alone; the later steps share the process, so theirs is no clean figure. Not measured: the network, a cold page cache, CONTROL apart (its trie is
of the same kind and records).

## Tests first

Branch `feature/repair-unnamed` from `release/0.8.5` (`build/wt-unnamed`); the first case and its control have run (above). They are at the end of `dagda/test/store_repair_test.cpp`,
in two variants: the DATA disk alone lost (`backend()` and the state's `backend-identities`, without which an empty directory is taken for a disk not mounted), and the whole Dagda store
(`state()` and `backend()`; the node id and custody stay). DATA is written at `durable`: `replicated` answers at two of three, and the third copy is owed, paid within `owed_retry`.

- No provider, three copies, one node given an empty disk: repair alone brings back every DATA and every CONTROL object.
- A provider registered, an object released by the owner and swept at one node: repair does not bring it back.
- A peer of an older version, which refuses the CONTROL question: its DATA is still surveyed and repaired.
