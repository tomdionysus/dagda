# Repair of what nothing names (0.8.6): the design, and what its survey costs

A draft, by reading the 0.8.5 tree. No code and no measurement yet. The coordinator gets the cost before the fix is built.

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
   *By reading the contract (context.h, `Objects::remove` and `Claims`), to check in the code:* a node that has never published an inventory
   removes nothing, neither by its collector nor by a delete, so there everything HELD is kept for good, claimed or not. The rule to
   propose is then: without a provider here, everything held here counts; with one, what is named and no more, as now. It needs no
   claims lookup (points 3 and 5 fall away) and the held trie is what the survey compares already. Open: a peer that does have a
   provider sweeps what this node would push again, for ever; say what stops that (hosts register alike, or the peer's answer).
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

## Tests first

Branch `feature/repair-unnamed` from `release/0.8.5` (`build/wt-unnamed`), written, not run yet. The two cases are at the end of
`dagda/test/store_repair_test.cpp`, on its `repair_alone(3, 3)` options, each node's passes run by `run_maintenance_once()` within 90 s
as `converge()` does, in two variants: the DATA disk alone lost (`remove_all(backend())`), and the whole Dagda store (`state()` and
`backend()`; the node id and custody are in `_dir/node` and stay). Objects claimed and unclaimed, DATA (`objects().write`, ack
`replicated`) and CONTROL (`control().put` then `offer`, `claims().retain(control)`). Beside it a control case with the DATA named by
`publish_inventory`, which must be green today, so that a red is the naming's.

- No provider, three copies, one node given an empty disk: repair alone brings back every DATA and every CONTROL object.
- A provider registered, an object released by the owner and swept at one node: repair does not bring it back.
- A peer of an older version, which refuses the CONTROL question: its DATA is still surveyed and repaired.
