# Repair of what nothing names (for 0.9.0): the design, and what its survey costs

## What has changed since, read on `feature/space-references` (2026-12-28)

The fix goes on that line, beside the CONTROL refill. Points 1 to 4 stand. Points 5 and 6 are replaced by this:

- **Point 5, DATA: built since.** A copy repair pushes is marked as owing its claims before it is sent (`owe_placed`, distributed_store.cpp:2672, from `send_now` :5929) and its claims are made once it lands
  (`claim_placed` :2702). The mark is on disk, so a holder that stops between the two owes them still, and the open choice at the end of point 5 is gone. All three functions name DATA alone.
- **Point 6, CONTROL: "no claim has to go with it" no longer holds.** Register and declared spaces give a CONTROL epoch now, and CONTROL claimed here and released is swept. So CONTROL follows
  DATA's rule at the push: an owner, what it names; no owner, with an inventory or without, everything but what was claimed here and wholly released. And its claims go with it: `owe_placed`, `note_placed` and
  `claim_placed` take the retention class.
- **Beside the refill, not twice.** The refill is the member's own fetch of what its heads name, with the claims in the reply. The push serves what no head names. An object both would bring is
  sent once: the push asks presence before it sends, and the refill passes over what has arrived.
- **A cluster smaller than its copy count.** `settle_owed` (:2538) ends a debt once every member known is heard, though fewer than the copy count exist. That stays: a member that joins later
  changes the membership, which starts a survey, and the survey finds what it lacks. No debt is kept for a node nobody has met.
- **`claim_placed` writes claims outside the late claimer's rule** (`ACTIVE.md`). When the message that carries bytes and claim together lands, repair's push uses it for both classes and `claim_placed`
  goes under the same check at the write.

**Slice three's shape (28 December, by reading; no code yet).**

- *The survey is a second `AvailabilityService`, for CONTROL.* The class becomes a constructor argument; it chooses `held_view`, `not_held`, `lookup` and `size`, the trie's name and the `Unowned` question. Each
  has its own retries, pacing and published lists, so a peer that refuses the CONTROL question fails that survey alone, with nothing to write for it. The CONTROL one learns no classes, and compares records by
  presence only. The peers asked
  differ by class (read, 28 December): DATA's are those that host extents; CONTROL's are every active member that shows Dagda, since `offer_control` offers to all of them. CONTROL takes no notice of `used_of`, which is DATA's: a peer's DATA sweep must not make the CONTROL survey ask again at once.
- *On the wire:* `TrieName::held_control = 1`; `decode_trie_question` takes both, and an older node refuses it by name. `StorageServer::answer_trie` (storage_server.cpp:177) picks `_control.held_view()` or
  `_data.held_view()` at the root question. A pin carries its trie's name and is found by the name and the root's hash. `pinned_max` stays four
  **for each trie**, not eight in all: `StoreRepair.ATrieDiffPinsAtMostFourSnapshots` holds that a fifth DATA root drops the oldest, and CONTROL's pins must not push DATA's out.
- *The push is a stage of `Repair`, `push_control(turn)`, shaped as `refill_control`:* for each peer in `peer_lacks()`, the ids it lacks that count (an owner: the survey's filter; none: `unnamed()`), this node being
  the first in the object's ranked order among itself and the peers that answered and do not lack it. It asks presence, marks `owe_placed(peer, control, id)`, sends `put_control_object` within a quarter of a
  connection, gives each answer to `note_placed`, and charges the bank the bytes sent. A refusal is retried on the refill's kind of backoff, by the same sender.
- *Order, a small change from point 6:* two turns of that stage about DATA's in place of one mixed queue, since DATA's queue is keyed by id alone and an id may be in both classes. Objects with fewer copies than the
  copy count go before DATA's step; those short only of "every node" go once DATA's step is complete. Told to the coordinator with the report.
- *The push's state, decided while writing it (28 December):* a cursor into the survey's own lists for each peer and each of the two parts, never a queue of ids, so its memory does not grow with what is missing. A list
  published anew starts the cursors again. A refused object is kept for the peer's next try, 1024 for each peer at most; at that number, or when the peer does not answer the presence question, the peer rests
  until its retry (1 s, doubling to 300 s; a change of members ends the wait) and the others go on. An owner's inventory is asked again as each object is sent, so one let go since the survey is not sent.
  `DistributedStore::push_control_to` does one batch to one peer (probe, `owe_placed`, puts at the speculative class, `note_placed`) and sends nothing when the probe fails. `Repair` takes the CONTROL survey as a
  last constructor argument that may be null, so a host that builds its own `Repair` pushes DATA alone until it gives one; `Repair::survey_due()` answers for both surveys. `RepairOwing` gains `push` and
  `push_credit`. `backlog()` counts CONTROL's short copies too.
- *Written so far (28 December, not compiled, a local commit on feature/space-references):* the wire, the server's pins and the survey's class argument (`AvailabilityService`'s last constructor argument,
  `contract::RetentionClass surveyed`). Left: the second survey in node.{h,cpp}, `push_control_to`, `Repair::push_control`, the guide.
- *Who sends one object, changed while writing:* not `data_order`, which weighs by DATA capacity, and a member that hosts no DATA has none though it holds CONTROL. The sender is the holder whose node id is nearest the
  object's id by exclusive or: every holder works out the same one, with no capacity in it. Holders are this node and the peers whose diff was answered that do not list the object.
- *A batch (`push_control_to`):* up to 256 ids to one probe; bytes sent are held to the credit, and to half of what the link carries in `RepairOptions::control_fetch`, one object at least, so a slow link
  does not time every batch out. `control_fetch` bounds the batch, and the turn's push as a whole stops at it between batches. Before each send the object counts when the inventory names it for CONTROL or `unnamed()` says so.
- *`Repair::pass`:* `push_control(turn, short)` after the refill and before `transfer`; `push_control(turn, rest)` after it, only when the step is complete with nothing in flight.
- *Quiet:* the CONTROL survey's lacks join the lists `Repair::quiet_on` compares, its `due()` joins the wake-up, and `begin_stop` reaches both surveys. `settle` takes the stage's end as it takes the refill's.

Tests, red first, none compiled on this line yet: the three `StoreRepair.AReplacedNode*`, `SmallClaimedObjects.*`, `NodeMaintenance.ARepairedCopyGoesWithItsRegistersClaim`,
`.AHolderBackAfterTheReleaseLeavesNoCopyBehind`, `StoreRepair.ANodeThatJoinsASmallClusterGetsWhatNothingNames` (`3f393cc9`), and for the refill
`NodeDeclaredSpaces.AControlObjectRepairBroughtGoesOnceNothingNamesIt` (`3384d5a6`). Written, not compiled: `NodeDeclaredSpaces.AControlObjectAPeersRepairSentGoesOnceNothingNamesIt`, `StoreRepair.OneHolderSendsAReplacedNodeEachControlObject`, `StoreRepair.APeerThatRefusesTheControlQuestionStillGetsItsData`. The last two refuse or count `put_control_object` and must follow the push when it moves to the bytes-and-claim message.

**Accepted 2026-12-11, about 11:20Z** (conditions in `ACTIVE.md`; a copy left unclaimed is documented, no wire change); CONTROL's share of the link (point 6) was settled after. No code of the fix. The survey's cost is measured (below) and the coordinator has it (2026-12-11).

**Red on 0.8.5's code** (`feature/repair-unnamed` 883aeca6, build-host-2, arm64, Clang Release, 07:33Z; three nodes, three copies, no provider, no register space, one node replaced, 90 s of passes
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
     `NodeMaintenance.ARepairedCopyGoesWithItsRegistersClaim` (`feature/repair-unnamed` 7cdd0820; two nodes, the second replaced whole; 0.8.5's code; build-host-2, arm64, Clang Release,
     07:24Z): red. Three hours on, with a grace of two, the first node has swept the object and the repaired copy still stands after 90 s of passes on both nodes.
   - A holder that was away while a claim was released still shows the claim, and may push to nodes that have swept the object. With the claim carried, they release and sweep it again.
     Without it, it stays on them for good. `NodeMaintenance.AHolderBackAfterTheReleaseLeavesNoCopyBehind` (29046346, build-host-2, 07:35Z): green today, so it guards the fix. It does not
     show whether the returning node sent anything; with the fix in, it must be seen to fail once with the claims left off the copy.
2. **Who pushes: settled, by reading.** As now. Every holder plans the object, the owners in ranked order that lack it are offered it, and a peer answers wanted, held or fetching
   (`DistributedStore::repair_step`, `push_some`), so two holders do not both send one copy. Nothing there asks why the object is listed.
3. **Where the filter stands: at the push, not in the survey.** What counts as kept is asked for an object as it is planned, one lookup beside sending it, not for each difference found.
   - *No inventory:* no filter at all.
   - *An inventory from register spaces only:* pass over what was claimed here and released, the test `data_sweepable` makes today. Asked at the push, a list made before a release
     cannot push what has been released since.
   - *An owner:* the inventory, as now, in the survey.
   So the survey's cost is the column "diff alone", and the question of a live ledger or a snapshot goes away: no lookup is made during a survey.
4. **What starts a survey: what starts one today, less the inventory.** The held trie's hash and removals, the membership, the peers and their used bytes (`AvailabilityService::refresh`).
   Claims need no stamp, since the filter is asked at the push. Without an inventory the lists need another mark than its generation to tell one survey's from the next's.
5. **The claims go with the copy, after it.** `retain_objects` is refused for an object the peer does not hold (409 `not_present`, storage_server.cpp:430-449), and `put_object` carries a
   principal and no claim. So: the copy, its answer, then the claims, one message for each dot that claims it. Only the second case needs it: the first removes nothing, and with an
   owner DATA never claimed is swept when no longer named.
   *Open:* a holder that stops between the two leaves a copy with no claim; the next survey finds the peer holding it and sends nothing, so it stays after its release. Space, not
   data, and no more than the pushes in flight. To choose: accept and document it, or let `put_object` carry the dots (a change of wire form). Accepting it is recommended for 0.8.6.
6. **CONTROL: everything held counts unless an owner is registered.** With no owner there is no CONTROL epoch (`ledger/union_reachability.cpp:135`), so `control_gc_step` removes nothing,
   claimed or not, with register spaces open too. So no claim has to go with it. With an owner: what is named. Its place is every node, as `Context::Control::offer` has it.
   **Its share of the link: the same bank, the same window, the same queue** (by reading, release/0.8.5). A push is charged the bytes it sends, not an extent (`push_some`,
   distributed_store.cpp), so small nodes cost what they weigh and no second bank is needed. The queue's order stands: fewest copies first, and CONTROL before DATA at the same number,
   since DATA cannot be found without its tree. CONTROL short only of "every node", with more copies than DATA that is short, waits behind that DATA. What differs from DATA:
   - *One sender.* DATA's offer keeps two holders from sending one copy (`OfferBook`); CONTROL has only the presence question, and every node holds CONTROL, so each of the others
     would send a replaced node the whole of it. So only the first holder in the object's ranked order sends, among the peers whose survey answered. A peer that refused the question
     (an older one) is no holder here and is sent nothing. A first holder whose copy turns out unreadable loses it, its trie changes, and the next survey names the next holder.
   - *A bound on messages as well as bytes.* A 256 MiB window of 4 KiB nodes is 65,536 messages on a lane shared with health and commits. The bound is the one `offer_control_on` has:
     a quarter of what one connection holds.
   - *No new message.* `put_control_object` as it is; only the trie's second name is new on the wire.
   **Found beside it: the claim walk charges an extent for each object it brings back, small DATA and CONTROL alike** (`Repair::Restorer::restore`, repair.cpp:31-38), 16 MiB of credit for a few KiB. At
   32 MiB/s (the rate until one is measured) that is two objects a second, whatever their size. It loses nothing, and a converging head fetches its tree by another way. To mend with this
   item: charge what came. Test first, red (f434d2ad, 09:59Z: 9 of 64 back for nine extents of credit): `SmallClaimedObjects.ComeBackForWhatTheyWeigh`, DATA and CONTROL (`feature/repair-unnamed`): 64 objects of 4 KiB,
   nine extents of credit, all back.

## To measure, on a Pi

A node holding N claimed objects and nothing named, N at 10,000, 100,000 and 1,000,000, DATA and CONTROL: a survey where nothing
differs, where one object differs, and against a peer with an empty disk. For each: time, questions asked, bytes, memory, and how
long a claim made meanwhile waits.

**Measured** (`survey-cost` 9b737bb3, build-host-2, arm64, Clang Release, one peer, its trie answering in process, so no network in the times; tries opened again for each step, the kernel's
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
live, 9.9 and 17.8 ms snapshot (with nothing surveyed about 1 ms p99). The two sizes disagree on p99, so one run each does not choose between them; point 3 needs neither. Peak memory at 1,000,000:
about 84 MiB above the start for the diff alone; the later steps share the process, so theirs is no clean figure. Not measured: the network, a cold page cache, CONTROL apart (its trie is
of the same kind and records).

**Measured as built** (`d68ae862`, build-host-3, arm64, release build, 28 December, 18:33Z to 18:38Z): repair's own survey between two nodes over a real connection, both in one process on one
machine, so a real link's distance is not in it. One run of each, by `bench_survey_test.cpp`:

| Objects | The peer | DATA survey | CONTROL survey | Questions | Reply bytes | List held | Asking of each on the list whether anything names it: DATA / CONTROL |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 10,000 | holds the same | 4.6 ms (the first call) | 0.9 ms | 1 | 40 | 0 | none asked |
| 100,000 | holds the same | 0.8 ms | 0.8 ms | 1 | 40 | 0 | none asked |
| 1,000,000 | holds the same | 1.2 ms | 1.1 ms | 1 | 40 | 0 | none asked |
| 10,000 | lacks one | 4.2 ms | 3.3 ms | 3 | 12,222 | under 1 KiB | 0.1 / 0.1 ms |
| 100,000 | lacks one | 2.6 ms | 2.7 ms | 4 | 18,958 | under 1 KiB | 0.1 / 0.1 ms |
| 1,000,000 | lacks one | 4.8 ms | 4.3 ms | 4 | 21,508 | under 1 KiB | 0.2 / 0.1 ms |
| 10,000 | holds nothing | 15.6 ms | 20.5 ms | 3 | 1,074 | 512 KiB | 9.9 / 21.4 ms |
| 100,000 | holds nothing | 0.70 s | 0.70 s | 107 | 206,434 | 4 MiB | 0.81 / 0.86 s |
| 1,000,000 | holds nothing | 2.13 s | 2.11 s | 134 | 263,230 | 32 MiB | 3.07 / 2.74 s |

- Claims made while the whole list was being asked about, p50 / p99 / longest: at 100,000, DATA 0.79 / 6.95 / 12.86 ms, CONTROL 0.85 / 5.71 / 7.21 ms; at 1,000,000, DATA 1.04 / 9.06 /
  14.08 ms, CONTROL 0.79 / 6.87 / 7.08 ms. With nothing asked, over the three sizes: p99 1.2 to 8.2 ms, longest 1.9 to 10.2 ms. One run each, so no finer reading is safe. At 10,000 the walk
  is too short to load the claims.
- Repair asks object by object as it sends, not all at once, so the last column is spread over the copying.
- Peak memory at 1,000,000 against an empty peer: 103 MiB above the start for DATA; CONTROL, run after it in the same process, 35 MiB, which is no clean figure. Up to three lists of 32 bytes an id
  are kept for each peer and class.
- Still not measured: a cold page cache, a real link.

## Tests first

Branch `feature/repair-unnamed` from `release/0.8.5` (`build/wt-unnamed`); the first case and its control have run (above). They are at the end of `dagda/test/store_repair_test.cpp`,
in two variants: the DATA disk alone lost (`backend()` and the state's `backend-identities`, without which an empty directory is taken for a disk not mounted), and the whole Dagda store
(`state()` and `backend()`; the node id and custody stay). DATA is written at `durable`: `replicated` answers at two of three, and the third copy is owed, paid within `owed_retry`.

- No provider, three copies, one node given an empty disk: repair alone brings back every DATA and every CONTROL object.
- A provider registered, an object the owner let go, which a replaced node lacks: repair does not send it; only the node's own claim brings it back.
  `StoreRepair.AReplacedNodeIsNotSentWhatTheOwnerLetGo` (c5dc921b): green on 0.8.5's code, and to stay so.
- A peer of an older version, which refuses the CONTROL question: its DATA is still surveyed and repaired.

## Slice three: how the push is written (2026-12-28, 15:45Z)

Settled while reading the code for it; nothing here changes the shape above.

- `DistributedStore::push_control_to` sends one batch to one peer: it probes, sends what the peer lacks up to a byte
  budget, and returns `ControlPush {answered, objects_sent, bytes, refused, left}`. A failed probe sends nothing.
- `Repair::push_control(turn, part)` keeps a lane for each peer: the list's handle, a cursor for each part, `pending`
  (ids to go next: what a batch had no room for) and `refused` (ids to go again when the lane is due). Both are bounded
  by 1024 and one batch. A failed probe puts its batch in `refused` and rests the lane. When due, `refused` moves to
  `pending`. An id in `pending` waits for the call of its own part.
- A new list restarts the cursors and clears both sets, but a lane at rest stays at rest. A membership change makes
  every lane due and its backoff short. A batch of which anything landed makes the backoff short too.
- A holder counts only while it is active. What counts is asked at the send: the inventory names it, or
  `unnamed()` of the CONTROL survey says yes.
- The scan looks at the turn every 4096 ids, so a list of a million does not hold the turn.
- `Repair::survey()` treats the two surveys apart: the first of each never waits, and each is paid for by itself.
  `Repair::survey_due()` is the earlier of the two. The node's own loop does not use `due()`; hosts with their own loop do
  (docs/guide/background-work.md line 42 names it and must name `survey_due()`).
- `Restorer::restore` for CONTROL can use `ensure_control_local_in_turn`, which says the bytes and is bounded by
  `control_fetch`. The known limit in docs/guide/objects.md ("asks the peers one after another", up to 30 s or 5
  minutes) then goes.
- **What the nearest holder never delivers (found in review, 28 December).** The nearest holder may be unable to send:
  refused for good, unable to reach the peer, or its own claim released. As first written every other holder left the
  object to it for ever. Now each lane keeps the peer's list of one ceiling ago; an id in both goes from any holder, and
  the probe before each batch keeps a second copy off the link. Red test first:
  `StoreRepair.AnotherHolderSendsWhatTheFirstCannotDeliver`, to be seen red on the tree at the test's own commit
  (`9cc1412f`) before the mend after it.
- `Restorer::restore` charges what came (`a8210843`), and its CONTROL fetch is bounded by `control_fetch`.
- **Two cases that said they had an owner had none (28 December).** The fixture's `publish_inventory` registers the
  provider, publishes and unregisters it, so under slice one's rule (no provider registered: everything held counts)
  `TheSurveyGoesThroughTheProvider` and `AReplacedNodeIsNotSentWhatTheOwnerLetGo` ran unowned. The rule stands and is in
  the guide (register the provider before the rounds start). The cases now keep it registered, asserting what they did
  before; the second also asserts that the peers still hold what was let go.
