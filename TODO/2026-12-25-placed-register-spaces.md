# Register spaces held by some nodes (L2), 0.10.0

Ordered by the coordinator, 2026-12-25: designed first, sent to it, no code before its answer. **State: draft 1,
2026-12-25, for the coordinator, Dannan and Lir.** All of it is from reading; nothing was run or measured. "The design"
below comes first in importance; the inputs above it are what it answers.

## What it is bound by

- The maintainer, 2026-12-24: any number of nodes, which come and go, add redundancy and capacity; no node special, no
  permanent role special. Full replication stays a valid case, so `every_node` stays.
- L2's holder rule (`2026-11-05-heads-plan.md`): the majority, the leases and the collector's sweep answers count the space's
  holders, not the roster; a departed holder is replaced by placement, by capacity, and its history is moved before it
  stops counting; the lease records go under the same rule. Its test is C12, `HeadsPlacement.ThreeReplicasOnFiveNodes`.
- D1 (`2026-11-13-three-systems-design.md`): N nodes, the owner's salt, restricted to nodes advertising a capability, the
  replica set given as evidence. A node outside the set holds nothing of the space; its reads are forwarded and fail closed.
- Dannan's placement design with L2's five asks taken: versioned sets; a counted view (members not retired) and a wanted
  view (active); `on_roster` with the old and new versions; `Placement::founded()` and `on_founded`; `Nodes::members()` the
  counted view after founding. Weighted rendezvous over the agreed roster; holders keep a lost slot's data until it is handed over.
- Node-by-node upgrades are required from 0.10.0.

## Today's code (feature/stack-090, 1821b2a29)

`Policy::Kind::replicas` exists and `policy_refusal` refuses it. These count or ask every node:

- `heads/exchange.cpp`: `publish_to_active` (941); `majority_nodes`, from `nodes().members()` (943), used by `confirm` (951) and
  `read_by_majority` (1560); `discover_or_form` (1461) and `read_base` (1536), over `active()`; `others` (1548).
- `heads/caught_up.cpp`, `heads/space.cpp`, `heads/spaces.cpp` (claims at `ClaimScope::every_node`), `heads/head_records.h` and
  `heads/lease_space.h` (an every-node policy).

## What the design must settle

1. What `held`, `needed` and `members` count: the space's holders at one roster version, by the counted view.
2. How holders are chosen: scheme, salt, capability, count, and a roster smaller than the count.
3. Handover: majorities in the old and the new set until the new holders have caught up.
4. Reads and commits from a node that is no holder, and the evidence that names the set.
5. Founding: it waits for `Placement::founded()`; no founder is special.
6. Leases and caught-up under the same rule.
7. The collector. A node holding a space's DATA or CONTROL without the space must not free it. This rests on collection
   liveness stage 2 (the space in the claim, the audit) and stage 3 (holders' answers).
8. Claims of CONTROL on the space's holders rather than on every node. No code on claims following placement until it is sequenced.
9. `HeldEvidence` for safe-to-remove.
10. The upgrade from 0.9.0, node by node.

## Lir's needs (its message, 2026-12-25; a request to weigh, not a shape to build to)

Wills: one register per connection, `<node id>/<connection token>`; put before CONNACK, removed when the connection ends;
when a node goes, whoever takes its lease lists the prefix, removes each and publishes it.

1. A will outlives its own node and preferably one more loss: 3 holders, or every member of a smaller cluster.
2. Holders are placement's choice and move; any node can put, remove and read, holder or not.
3. `held` counts distinct agreed members with the commit durable, the author only if it is one; the evidence tells whether
   a node other than the author has it. Copies in transit and a departing holder's copy are not counted.
4. Listing a prefix from any node is complete or says it could not be, during a handover too.
5. A remove tells whether a value was there; a removed key does not come back from a replaced or returning holder.
6. A node that is no holder can learn that another node removed one of its keys, after a heal too: a watch by prefix or its like.
7. Several keys in one commit, or what replaces it if keys can fall to different holders.

Client ids and retained messages, besides:

8. A node cut off from every holder still accepts the write, reports it short of its majority and hands it over later;
   later write wins at the heal.
9. An ordered listing by topic prefix and notice of changes from any node; a read of one key. If a holder must be asked, the
   cost, and "could not read" distinct from "nothing there".

If 8 or 9 does not fit the first version, wills alone need 1 to 7, and the design says so for the coordinator to place.
Open, the maintainer's and not yet asked by Lir: whether a CONNECT with a will is refused when no other node confirms a copy.

# The design (draft 1)

## In short

A space may be opened with N holders. The holders keep the whole space; every other node may still read, write, list and
watch it, by fetching what it needs from a holder and keeping none of it for good. Majorities, leases, `unheard` and the
tombstone sweep count the holders. The set is agreed and recorded, not computed by each node for itself, and moves one member
at a time. `every_node` stays the default and its path does not change.

**A space is not divided.** All its keys are on the same holders, so a commit of several keys stays one commit. Capacity
comes from many spaces, each placed for itself: a host whose data outgrows one node splits it over spaces of its own. An
ordered listing over such a split is the host's merge of the lists.

## 1. The holder set is recorded

Computed from the roster by each node, two nodes at different roster versions can hold sets with no member in common, and
each find its own majority. So the set in force is an agreed record, changed by compare-and-set: **(set version, holders,
one member joining or none, the roster version it was placed from, count, capability)**. Placement answers only what the set *should* be.

- **Where it lives. Recommended: Dannan's.** Its agreed spaces already record the set that serves a slot, move it with a
  catch-up hook and a fence, and let the owner give the count and the capability. A second transfer machine here would break
  the no-duplication rule. Dagda opens one agreed space whose keys are space ids, and a head space's holders are those of its slot.
  **To ask Dannan:** may a slot's set and version be read by a node that does not serve it; does the catch-up hook complete
  before the fence; can a move be limited to one member; may spaces of one slot share a set (else one register a space).
- If it cannot serve, the same record is one register per space, written by Dagda. The rules below do not change.
- **Founding.** The first opener writes the record onto the empty register; one writer wins and the others take its set. No
  founder is special. It waits for `Placement::founded()` and needs a majority of the members, so **a placed space cannot be
  first founded on a cut-off node**. That is a limit every-node spaces do not have.
- With fewer members than N, all of them hold it, and holders are added as members join.
- Count and capability are in the record. Opening with others is refused, naming both, as for a space's other options.

## 2. What is counted

`members` is the number of holders at one set version; `needed` is its majority; `held` is how many of **those** hold the
commit with its tree nodes. The author counts only if it is a holder. A joining member is never counted.

New in the evidence, for every space: `holders` (the set and its version) and `held_on` (the ids seen to hold it). A host
reads "a node other than the author has it" from `held_on`. `author_holds` says whether the author is one.

An offer carries the set version. A holder that knows a newer one refuses and answers with the record; the author counts
again over the newer set. A peer that is no holder refuses and is not counted.

A placed space always confirms by majority (`RegisterOptions::majority` is implied): otherwise a commit made on a node that is no
holder would be answered as finished while no holder has it.

## 3. Changing the set

One member changes at a time, and the next change waits for the last to settle, so a majority of settled holders is
always there to answer (with N of 3 or more).

1. The joining member is recorded. It converges with a majority of the holders and fetches the whole tree.
2. The set is changed, the joiner in and the leaver out, under a new version.
3. A new holder is **filling** until it has converged once more with a majority of the old set, each of which already knew
   the new version. Until then it counts in `needed` and never in `held`, nor as heard. This closes the gap: a commit the
   old set finished between 1 and 2 is in that second convergence, because the two majorities share a member.
4. The leaver keeps everything until a majority of the new set say they hold a head that covers its own. Then it drops the space.

A holder that is down keeps its place, and is replaced only when it is retired in the roster. Absence moves nothing. A set
that has lost its majority for good cannot move; it stays in the evidence, with the reason, for an operator.

With N of 2, any one loss stops majorities. Opening with N below 3 is allowed and the guide says what it costs.

## 4. A node that is no holder

D1 said its calls are forwarded. **Recommended instead: it works on a head it fetched**, as a node does today that has the head
and not yet all its nodes. It asks the holders for their heads, takes the best one a holder has whole, fetches tree nodes as
they are read, and builds its commits here, offered to the holders.

| | Forward each call | Work on a fetched head (recommended) |
|---|---|---|
| Kinds of space | register ops only; a host's own change function cannot be sent | any head space |
| A lost answer | the call may have been done; needs an identity to repeat safely | as today: the author has the commit |
| Cut off from every holder | nothing to write to; a second mechanism | today's owed commit |
| Own reads, watches, changes between heads | a protocol each | today's code |
| Cost | a round trip for every call | round trips while cold, then none; the cache |

- **It keeps** the head it last used and its base, its own commits not yet handed over (claimed here, so never collected), and
  a bounded cache of tree nodes that can be dropped at any time. It never answers a peer for the space.
- **Handing over is a rebase, not a merge.** A head built long ago on an old base still shows keys removed since; merged
  whole, it could bring them back once their tombstones have gone. So only what this node itself changed, base to head, is put on the
  holders' current head, with the stamps and dots it was written under. Once a majority of holders has it, the base and the head go.
- **The same rule for a former holder** that returns after it was replaced: it is a node that is no holder with work to
  hand over. If its base is not known it hands over nothing, keeps all it has, and the status names it. It is never dropped silently.
- **Cut off from every holder:** a commit is accepted on the head it has, and answers `held` 0 of `needed` 2, `author_holds`
  false, short of its majority. It is kept over a restart. With no head at all it is refused, `HeadsNotReady`: that node
  cannot tell an empty space from one it has not read.

## 5. Reads

- **Whole** means a majority of the holders was heard. `unheard` names holders only, a filling one among them.
- **Listing** is at one named head. A page whose nodes cannot be had is unfinished and says so, during a move too, since
  the leaver keeps its nodes. A partial list is never given as whole.
- **"Could not read" is a failure with its reason; "nothing there" is success with no value**, as today.
- **Cost for a node that is no holder:** one round trip for the heads, then one for each level of the tree not cached. A
  key read again costs none until the head moves. The tree's real depth and the time this takes are to be measured
  before anybody builds on them. A request for a whole path in one trip is possible and is not proposed until the figures ask for it.

## 6. Watches

A holder's watch is today's. A node that is no holder and has a watch open tells the holders so, and renews it; they send it
each new generation. It then fetches the head and posts the same chain of notices. The nodes of the last head it posted
are kept while the watch stands, so `changed(before, after, prefix)` works after a heal. If that head can no longer be compared,
the notice says there is a gap and the host lists again. A missed notice is made good at the next renewal.

A placed space takes no adverts, so Dannan's 64 a node do not limit how many a node opens; what does is to be measured.

## 7. Removes

- A remove's evidence says whether it removed a value, judged at the head it was made on.
- A removed key does not come back from a replaced or returning holder: section 4's rebase.
- **What it does not promise:** two nodes that each remove a key before either sees the other's commit are both told they
  removed it. A lease on the departed node's id excludes that while one holder of the lease works at a time. And a node
  that removes and dies before it publishes publishes nothing. Remove-then-publish can lose a will; publish-then-remove can send it twice.
  No store can give "exactly once" across an outside action, so that choice is Lir's.

## 8. Leases and caught-up

Both count the holders, as in section 2. The lease space may itself be placed. `held_by_all()` for the sweep means every
holder, a filling one and a leaver not yet drained among them. Nodes that are no holder do not hold it back, because of the rebase.

## 9. The collector, and what this waits for

A head space's tree nodes and the DATA it names are kept by claims on whichever nodes hold those objects, holders of the space
or not. Such a node has no inventory of the space and must neither free what it names nor keep it for ever. That is **collection
liveness, stages 2 and 3** (the space in the claim; the audit answered by a node that holds the space), and L2 cannot ship before both.

- The audit is answered by a settled holder that hears a majority of the holders.
- The nodes of the tree are claimed on the holders instead of on every node: a new claim scope, "these nodes". A joiner
  claims what it fetches; a leaver releases when it drops.
- DATA keeps its own placement. Claims that follow placement are the maintainer's to sequence, and L2 does not need them.
- `removable(node)` is answered per space: in the set, joining, filling, or holding work not handed over; or could not tell.

## 10. Upgrade

A node says by a form flag that it knows placed spaces. A placed space opens only when every agreed member says so, and
is refused before that, naming those that do not; so a cluster upgrades node by node and nothing changes meanwhile. An older
node given the policy already refuses it. An existing every-node space does not become a placed one in the first version.

## 11. Order, each part red before its code

1. The record and its reading (Dannan's answer first). C12, `HeadsPlacement.ThreeReplicasOnFiveNodes`; two founders at once, one set.
2. The counts: the author no holder; an offer under an old set version; a cut-off holder does not finish alone.
3. The node that is no holder: read, write, list with a node missing (unfinished, never short); cut off, restarted, handed over.
4. Changing the set: a commit finished between the catch-up and the change is still read; the founder retired and every founder replaced;
   a list during a move; a driver that dies in each step.
5. Rebase: a key removed and its tombstone dropped, then an old non-holder and an old holder each return; it stays removed.
6. Leases, caught-up and the sweep over holders. 7. Watches over a heal. 8. The collector, on stages 2 and 3.
9. The upgrade: refused with one old member, opened after.

## Against Lir's nine

1 to 7 are met: 1 and 2 by sections 1 and 3, 3 by 2, 4 by 5, 5 by 7 with the limit stated there, 6 by 6, 7 by the undivided
space. 8 is met for a node that has read the space before, and not for one that never has. 9 is met at the cost in section 5. So 8 and 9 come with
the first version and not after it, since they use the same path as the rest.

## To decide

- The coordinator: the fetched head in place of D1's forwarding (section 4); majority always on for placed spaces; the order after stages 2 and 3.
- Dannan: section 1's four questions.
- Lir: whether 8's limit is acceptable; the remove order in section 7.

## Not verified

Whether a rebase can be made from today's pieces (`changed` between two heads, ops with given stamps and dots); how a keep-both
entry with several siblings rebases; what a large tree's catch-up costs a joiner; what the record costs at thousands of spaces;
whether anything else reads `Policy::every_node` without going through the sites listed.
