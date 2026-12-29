# Background work beside user access {#background_work}

A node spends part of its time on work nobody is waiting for: collecting what nothing refers to,
repairing lost copies, rebalancing, scrubbing, verifying ledgers and compacting. If that work
only ran when a node was quiet, a busy node would fill up and lose its redundancy. So user access
comes first, to a point, and background work always happens
(`docs/principles-and-laws.md`, law 2).

## The shares

| | An idle node | Beside user access | With a backlog |
|---|---|---|---|
| Background work | everything | 10% | up to 50% |
| Bulk writes (the loader) | everything | 10% | up to 25% |

Background work's share goes to its bound at once while any object is down to its last copy.
Otherwise it rises with the larger of two needs: the fraction of objects below their copy count,
and, while the collector has a sweep to finish, how far free space has run into the last tenth of
the node's limit. Bulk writes' share rises with the bytes of them waiting, to its bound at
256 MiB.

`NodeOptions::share` (`dagda::contract::WorkShareOptions`) has every figure. No reserved share may
be zero, and the two bounds together must leave user access something.

## Where they are kept

- **The maintenance thread's time.** While user access or bulk writes are present, the collector,
  repair and the local stages take turns on one budget: the share of the time that passes. The
  group refused longest goes first, so a long sweep does not keep the others out. A run that
  overspends is paid for before the next begins. Share left unspent beside a user is kept, up to
  a few seconds of work; time the node was idle earns nothing against the user who ends it.
- **The link.** Repair and rebalance earn credit in bytes at the share of the node's estimated
  rate, and never less than the share however busy the CPU is.
- **The DATA credit.** A class that waits earns its share of every byte admitted, and goes next
  once that covers what it asks for. The foreground reserve, the ceiling on lower work and the
  device pressure gate still hold.

The two walks over everything referenced are paid from the same budget, whoever's loop runs them:
the build of the inventory, which takes its turn with the groups when it is not part of a
collector's pass, and repair's survey of what the peers hold. While the budget owes, a stale
inventory stays as it is, nothing is deleted by it, and no survey starts. The first of each never
waits. An owner that runs the steps in its own loop is told when to ask again: `InventoryStep::retry_at`
for the inventory, `Repair::survey_due()` for the surveys, DATA's and CONTROL's. A survey also waits twenty times what the last one took, one for this node's own gains too.

Head repair and the ledgers' verify run in every turn and are charged for what they use.

## What repair copies

A node sends each object it holds to the nodes that should hold it and do not. Which objects count depends on whether
an owner says what is referenced:

- With a `ReachabilityProvider` registered, what its inventory names, and nothing before the first inventory.
- With none, everything the node holds, DATA and CONTROL, whether or not anything names it, except what was claimed here and has been
  released since. A disk replaced, or a node that joins a cluster smaller than its copy count, gets that DATA back with
  no read and no write by the host.

A copy brings its claims with it, so it goes from its new node when they are released. The node it is sent to judges
them first: where every one is over there, the copy is not stored
(@ref registers_claims_owed), and repair does not send it there again, nor to another node in its place, until the next
survey. A node's own copy beyond the copies the store keeps is dropped only of what the inventory names.

CONTROL objects belong on every node. Of the nodes that hold one that a peer lacks, only the one whose id is nearest the
object's sends it, so a new node is not sent the same object by all of them. What the peer still lacks five to ten
minutes later, any holder sends.

Repair sends CONTROL in two turns, one each side of DATA's:

1. CONTROL objects with fewer copies than the store keeps, ahead of all DATA. CONTROL names the DATA, so a CONTROL
   object lost costs every object it names.
2. DATA.
3. The rest of CONTROL, which has its copies and is only not on every node yet.

CONTROL has turns of its own, not places in DATA's queue, because one id can be an object of both classes.

A peer that refuses an object, or does not answer when asked what it lacks, is tried
again after a second, doubling to five minutes, and at once when a member joins or leaves; the others are served meanwhile.

Register the provider before the node starts to do its rounds, or as soon after as can be: until then the node counts
everything, and may send what the owner has let go. The peers' owners sweep that again. With no provider the counts of
objects short of copies take in what was released and is not yet swept.

## Reading it

`dagda.maintenance.share_per_mille` is background work's share now, and
`dagda.maintenance.beside_users_us` the time it has taken beside user access and bulk writes. A
share that stays above 100 means a backlog: copies are missing, or the node is short of space.

Repair's own lines tell work from waiting:

- `dagda.repair.owing` is why repair has more to do: out of credit, transfers in flight, a pass not
  ended, claims left to walk, CONTROL objects left to send, and so on; `nothing` when it is settled.
- `dagda.repair.pulls_listed` is what this node should hold and lacks. `dagda.repair.pulls_due` is
  how much of that there is something to do for now. Listed and not due means that no member
  present can supply it, or that a peer was asked and the object waits for its next try.
- `dagda.store.control_missing` is how many CONTROL objects (tree nodes, and what values name) this
  node should hold and lacks. Repair asks the members present for them, with no read needed. Those
  nobody present can supply are asked for again after a second, doubling to five minutes, and at once
  when a member joins or leaves.
- `dagda.store.control_missing_basis` says what that count rests on. `complete`: 0 means nothing is
  missing. `incomplete`: some part of a head could not be read, or a tree space is open here that
  does not declare that its values say all they reference (`SpaceSpec::values_say_references`), so
  there may be more. Of such a space the count has the tree nodes and what its codec reports; an
  object a value names and the codec does not report is not found. While the inventory is missing or
  incomplete, repair reads the register spaces and the declared ones for itself, so what they lack is
  still counted and fetched; the collector does not use that reading. `none`: nothing
  has been counted yet.
- `dagda.store.claims_unplaced` counts the copies kept because nothing says which space their claim speaks
  for, `.claims_unplaced_bytes` their size and `.claims_unplaced_oldest_ms` since when. **A known limit:**
  collection does not free these. One whose author is later proved to be one space's own goes by the
  ordinary release. One claimed under a node's id, as versions up to 0.5.0 did, or whose author is never
  proved, stays until a delete names it. It costs room, never data.
- `dagda.store.memory_never_fits` names each class of work whose share of the node's memory budget is
  smaller than one extent, with the extent and the room, for example
  `background extent_bytes=4194304 room_bytes=2097152`. Empty is right. The node runs and serves what
  it can, and logs the same once as an error when it opens; reads of a class named here are refused at
  once (`ReadEnd::no_memory`), so repair may never copy. Raise `memory_bytes` or lower a reserve.
- `dagda.store.reads_never_fit` counts the reads refused for that reason.
  `dagda.store.reads_timed_out_for_memory` counts those that waited for memory until their deadline: a
  figure that keeps rising is a node short of memory, not of disk or network.
- `dagda.heads.<space>.head_offers_deferred` counts the times a member present did not take a new head
  offered to it. It gets the head by its own repair. A figure that keeps rising is a member that is
  listed and does not answer.
- `dagda.repair.claim_walk.data_per_mille` and `.control_per_mille` are how far the walks over the
  claims have come, in thousandths. A walk looks at sixteen claims a step, so over many claims it
  is what keeps repair turning. That is expected as long as the figure moves.

A repair pass that ends whole is not made again over the same lists: it rests for up to ten
minutes, and only what comes due for another try is done meanwhile. The rest ends at once when a
list changes, a member joins or leaves, a disk comes or goes, or an object nobody could supply can
be had. A member saying something new of itself while a pass runs or rests shortens the rest to a
minute at most. When more objects wait for a retry than are kept, the rest is a second, doubling
each time to ten minutes.
