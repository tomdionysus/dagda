# Leases {#leases}

A lease answers "who is doing this?" without consensus: one holder per name, cluster-wide.
Hosted systems use one for work that must have a single owner at a time, such as a scanner, a
sweeper, a trunk, or the right to write a record.

A lease is a soft claim, not a lock. Any node may write a lease record and every node merges
records the same way, so no leader or quorum is needed. The cost of that is that two nodes can,
for a short while, each think they hold the same lease. The *epoch* is what makes this safe: every
takeover raises it, and anything done under a lease carries it, so a stale holder's action can be
recognised and refused.

## What a lease is

A lease (`dagda::lease::Lease`) is three fields:

- `holder`: the node id that holds it;
- `epoch`: from 1, raised by one at every takeover;
- `since_unix_ms`: when the holder claimed it, on the holder's wall clock.

Leases are named within a *scope*. A scope is usually one hosted system, or one part of it, and
a name is one lease within it. Every record lives in one head space, `lease`, which every node
opens when it starts, keyed by the scope and the name. A record kept in a head space is
replicated to every node that holds the space, so it is cluster-wide, and it survives a restart.
A node opened with `NodeOptions::heads` off keeps its lease records in its own memory instead: no
other node sees them and a restart forgets them.

Why one space that every node holds, rather than one per scope opened when first used: a space is
held only by the nodes that open it. With a space per scope, a node that had never used a scope
held none of its records. If the holder then went, no node had the lease, and the next taker
began again at epoch 1, beside the old holder's epoch 1, so an epoch could no longer tell the two
apart. Placing a scope on some nodes only waits for the replicas placement policy.

## The lease order, and why the merge is pure

When two nodes have written different records for one name, the merge keeps the one that wins
under the *lease order*:

1. the higher epoch;
2. within an epoch, the earlier claim (`since_unix_ms`);
3. then the lower node id.

This is a strict order on distinct leases, and the merge of two records (`lease::merge`) is
commutative, associative and idempotent. Each record carries its own place in the order, so the
merge of two heads of the lease space depends only on those two heads (per name, the record that
wins), and not on the node doing the merge, its clock, or the order in which the heads arrive.
Every node that folds the same pair makes the same commit, and every node that has seen the same
claims reads the same holder.

A lease space is not a register space, and that is on purpose. Registers are ordered by
(stamp, node id), so the later write wins. Under that order a concurrent claim at a lower epoch
with a later stamp would win, and a stale holder would stand again. Under the lease order an epoch
never goes back, and the fence depends on that.

## Taking a lease

`Context::leases()` is the contract's lease noun:

- `acquire(scope, name, deadline, executor, done, rank)` decides on the record this node holds
  and, when this node may take the lease, writes its claim and decides again by the record as it
  then stands. The completion is posted to `executor`, never run inline. The form without an
  executor waits for it. Both throw `std::invalid_argument` for a deadline that is not positive.
- `read(scope, name)` is the record as this node holds it now, empty when there is none. It waits
  on nothing, and it asks for the lease space to be brought up to the newest head the peers hold,
  so a later read sees what they committed.
- `standing(scope, name, mine)` says whether the lease `mine` still stands against that record. It
  stands only while the record is that very lease, so pass the lease `acquire` or `take_over`
  answered with. A lease that ended does not stand again when its node takes the name back at a
  later epoch, and `release` lets go only a lease that stands.

`acquire` reports what happened as a `lease::Acquisition`, whose `lease` is the record as this
node holds it afterwards and whose `why` says how it decided:

| Outcome          | Written? | Meaning                                                                 |
|------------------|----------|-------------------------------------------------------------------------|
| `held`           | no       | This node already holds the lease.                                      |
| `taken`          | yes      | The claim was written, and the record as it stands names this node.     |
| `held_elsewhere` | no       | A member holds it, or a holder absent for less than the absence window. |
| `waiting`        | no       | It may be taken, but this node's rank has not come yet.                 |
| `lost`           | yes, or no | Another node's claim stands over this one: seen after the write, or in the majority's view before it, and then nothing was written. |
| `failed`         | unknown  | The write did not complete; `why` says why.                             |

A `failed` acquisition whose deadline passed may still land. Reading the record tells you.

### How an answer settled (from 0.9.0, contract version 9)

Decide what to do next from `settled`, never from `why`. `lease::Acquisition` and `lease::Release` both
carry it, a `lease::Settled`, and `proposed`, the lease the call asked to write: this node at the next
epoch for a claim, no holder at the next epoch for a release. `proposed` is empty when nothing was asked.

| `settled`           | What it means                                                                                  | What to do |
|---------------------|------------------------------------------------------------------------------------------------|------------|
| `finished`          | The call ran to its end: every outcome but `failed`, and every release that was answered.      | Act on the outcome. |
| `may_land`          | The answer came first (the deadline passed, or the fault is not placed): the claim may land.   | Ask `standing(scope, name, *proposed)` later; never claim the name again as if it were free. |
| `short_of_majority` | The claim was offered and no majority was seen to hold it. It may stand on some nodes.         | As `may_land`: `proposed` names it. Try again after a pause. |
| `refused`           | Nothing was written: too few members compared, or the node is stopping or stopped.             | Try again later; no epoch was used. |
| `invalid`           | The name cannot be a lease: it is empty, the scope holds a NUL byte, or the scope, a NUL and the name take more than `max_lease_name` (4096) bytes. | Fix the call. Nothing was asked of any node. |

`may_land` is the value nothing has set, so an answer is never read as refused by mistake. Before 0.9.0 an
empty name was written as a lease named only by its scope, and a name past the bound failed only after the
majority read; both are now `invalid` at once.

### The record is compared with a majority before a claim is written

From 0.9.0 a claim, by `acquire` or `take_over`, is written only once this node's record has been compared
with the heads of a majority of the cluster's members, itself counted. Before, a node just restored from an older
copy, or just back from a cut, could claim at an epoch already given out. What this changes for a caller:

- When too few answer, the outcome is `failed`, nothing has been written and no epoch is used up. `why`
  gives the count and names each node left out with its reason:
  `the lease's record was compared with 1 of 3 members, and a claim needs 2; not <host> (<why>); not ...`
- It is an ordinary passing failure. Try again later, with a pause, as for any commit that did not get its
  majority. A member that is down still counts, and is named as "a member that is not active".
- The comparison ends as soon as a majority has answered, so a slow node beyond it costs nothing. A node
  that is needed and does not answer costs up to 2.5 s, within the caller's deadline.
- A commit made on another node meanwhile does not disturb it.
- `held`, `held_elsewhere` and `waiting` write nothing and are still decided on this node's own record.
  They say so: `from_held_record` is true, `lease` is that record's stamp, and `record_age` is how long
  since this node's view of the lease records was last taken, on its clock. A release refused as "not
  this node's to release" carries the same evidence. `read` and `standing` ask nobody, as before.
- An acquire, take-over or release queues nothing ahead of its own read: it starts from the record held
  here and does not wait for a refresh of it, so its deadline is spent on the read that decides.

### The majority is of the members, not of the nodes that can be heard

From 0.9.0 the majority is of the cluster's *agreed members*: every node that has joined, up or down
(Dannan's `Nodes::members()`). Before, it was of the nodes active just then, so after about 30 s of a split each
side counted itself as the whole cluster, and both could be granted one lease. Now a split alone cannot do that, as
long as the nodes count the same members. They can count differently: see the known limit next.

**Known limit: each node keeps its own count of the members.** It is a file of the nodes that node has seen join, less
those retired on it. The nodes do not agree on it, and nothing compares the counts.

- *What holds.* While every node counts the same members, or two counts differ by one member at most, any two majorities
  share a node, and at most one side is granted a lease.
- *What does not.* Where two counts differ by two members or more, both sides can have a majority with no node in
  common, and **both can be granted one lease, even at one epoch**. The counts can come to differ so when:
  - a node has lost its state, or starts for the first time, and has not heard the others. It counts only itself, so it
    is a majority alone;
  - a node was away while two or more members joined or were retired;
  - a node crashed just after a join, before the join was on its disk;
  - a member was retired on some of the nodes and not on all.

The mend is open: the count has to become one the members agree, in Dannan, and no release has it yet. Until then,
change one member at a time with every node up and none cut off, retire on every node that is left, and let a new or
wiped node take no lease before its `Nodes::members()` lists all the others.

The cost is that no lease is taken, released or taken over while half or more of the members are away:

| Members | May be away |
|---------|-------------|
| 1       | 0           |
| 2       | 0           |
| 3       | 1           |
| 4       | 1           |
| 5       | 2           |

**In a cluster of two nodes, neither can take over the other's lease while the other is down.** Work that must
move when one node is lost needs three members. A lease already held stays held: `standing` asks nobody.

A member that has gone for good keeps its place in the count until an operator retires it
(`Nodes::retire()`), on each node that is left. Retiring needs no lease and no majority: it is local to the node it
runs on, so a host whose own retirement step is fenced by a lease must let the operator retire first, or a cluster of
two that has lost one can never take that lease again. Retire only a node that will not come back: retiring one that is
merely cut off gives both sides a majority again. Join new nodes to a whole cluster, not to one side of a split, for
the same reason. Change one member at a time, and let every node left be caught up before the next
(@ref caught_up "Caught up"). Standing a member down (`Nodes::stand_down()`) does not take it out of this count.

Every majority counts this way. A space opened with `RegisterOptions::majority` counts the agreed members too (0.9.0):
a commit there that half or more of the members cannot take stands on its node, short of its majority
("A commit that outlives its node" in registers.md).

`rank` orders several candidate takers: a node the owner ranks `r` waits `r` times the rank step
(`LeaseOptions::rank_step`, 30 s by default) from when it first found the lease free, so the
preferred node goes first. Rank 0, the default, does not wait.

## Absence and takeover

A lease has no expiry time and needs no renewal: it holds while its holder is a member of the
cluster, as Dannan's roster says. Once the holder has been absent for the *absence window*
(`LeaseOptions::absence`, set through `NodeOptions::leases`; ten minutes by default, so a restart
or a brief drop does not move the work), another member's `acquire` takes it, at the old epoch
plus one. When the old holder comes back it reads the higher epoch, its `standing()` no longer
holds, and its own `acquire` answers `held_elsewhere`.

A `held_elsewhere` decided on a stale record is a cost in liveness, never in safety. The record may
lag a release or a takeover elsewhere, and the caller waits for its next try. But no claim is written,
and none is refused a write, on that record alone: a claim is written only on a view compared with a
majority. `record_age` tells a stale answer from a fresh one. A caller that must move sooner than the
views fold can try again after a pause.

Two nodes can each take a free lease on their own view before either has seen the other's
claim. When the heads fold, the lease order keeps one, and the other node learns that it lost,
either from `acquire` itself (`lost`) or, later, from `standing()`. Likewise, an old holder that
was cut off rather than stopped still believes it holds the lease until its view receives the
takeover. So two nodes can both believe they hold a lease until their views fold together. Code
that acts under a lease must allow for that, and the fence below is how it does.

A holder that is cut off can go on believing for as long as the split lasts. The larger side takes the lease
over at the next epoch once the absence window has passed, and the fence refuses the old one. Up to 0.8.6 two sides
could also both be granted a free lease, at one epoch, which no fence tells apart. From 0.9.0 a claim needs a majority
of the members, so they cannot while they count the same members. Where their counts differ by two or more they still
can (the known limit under "The majority is of the members, not of the nodes that can be heard").

A known fault makes a holder lose a lease it was rightly granted. A release is written at the old epoch plus one. If it
does not reach a majority, it stays on the node that made it and is offered again when the cluster
heals. Where another node has claimed the lease at that same epoch meanwhile, the earlier of the two
times wins, so the old release can end the new claim, and a third node may then take the lease. Check
`standing()` before each action, also when the epoch has not changed. Up to 0.8.5, the node that made such a release was also
answered `lost` by `acquire`, though the lease was free, until another node had held it or the node restarted; from 0.8.6
the release stands on that node as written and its next `acquire` claims at the epoch after it.

The example takes a lease on one node of an in-process cluster, is refused it on the other while
the holder is present, and checks the holder's standing:

@include leases.cpp

## Fencing

Holding a lease is not enough on its own. A holder must:

1. check its standing (`Context::Leases::standing`) before each action, and stand down when it no
   longer holds;
2. carry its epoch with everything it does under the lease;

and whoever receives that action must refuse an epoch lower than the highest it knows for the
lease. An equal epoch is the holder's own and is admitted. `lease::fence(known, epoch)` is that
check against a lease record the receiver holds, and `lease::EpochFence` keeps the highest epoch
per lease for a receiver that sees many (`admit`, and `observe` to raise the floor from a record it
has merged). The standing check narrows the window; the receiver's check is what keeps a stale
holder from acting while two holders overlap.

### A fenced register write

The register map's conditional writes (`heads::RegisterExpect`) name the *version* of the key being
written, and they are checked on the committing node's view. There is no condition on another
key's value, and no cluster-wide compare-and-set. The closest correct pattern keeps a fence
register next to the data, holding the lease of the last writer:

1. check standing;
2. read the fence register, and stop if `lease::fence` refuses this holder's epoch against the
   lease it holds;
3. in one commit, put the fence (this holder's lease, on condition that the fence is still the
   version read in step 2, or still absent) and the data, which also carries the epoch.

What this guarantees: on the committing node's view, the data is written only by a holder whose
lease stood there and whose epoch is not below the fence's, and if the fence changed between the
read and the commit, the whole commit is refused, data included. What it does not guarantee: a
stale holder on a node that has not yet received the newer lease and fence passes all three
checks there, and when the heads fold each register goes to the greater (stamp, node id), not to
the higher epoch, so its write can stand over the newer holder's, and the newer write is then
lost. That is why the data carries its epoch: a reader checks it with `lease::fence` against the
lease record it holds, and refuses data written under an epoch older than the lease's. The reader
can detect the stale write this way, but it cannot recover the write it replaced. A hosted system
that cannot accept that loss needs a merge that orders by epoch, as the lease space's own merge
does, and the register map does not offer one.

@include fenced_write.cpp

## Letting go, taking over, and a lease's own window

Contract version 6 adds three things a hosted system asked for, for work that moves at the speed
of a client's connection rather than a node's absence (Lir's client ids and wills; the maintainer,
2026-12-01).

- **Release.** `Context::Leases::release(scope, name, mine)` lets a holder go when its work ends:
  it writes no holder (the zero node id) at the epoch after its own, so the next `acquire` on any
  node takes the lease at once, one epoch further on. It is refused, and writes nothing, unless
  `mine` still stands. A release is an ordinary record in the lease order, not a tombstone: the
  head-backed records refuse to commit a proposal that does not account for another holder's
  lease at its epoch or above, and when a stale holder's release and a takeover at the same epoch
  are both committed before either is seen, the lease order keeps one and the other's writer
  learns it lost. At worst nobody holds the lease until the next `acquire`; never two at once.
- **Take-over.** `Context::Leases::take_over(scope, name)` takes the lease at epoch + 1 whoever
  holds it, present or not, on the caller's word that the holder's work has ended: for example,
  after its call to the old holder ended the old connection. The old holder's `standing()` turns
  false and the fence refuses its epoch, exactly as after a takeover on absence.
- **A lease's own window.** `acquire(..., absence)` sets this lease's window in place of the
  node's `LeaseOptions::absence`, for work that must move within seconds. Absence counts from when
  Dannan's roster dropped the holder, so after a silent holder the wait is Dannan's `dead_after`
  and then the window; a window below `dead_after` adds nothing.

Each is a majority commit, as `acquire` is: a lease is taken, released or taken over only where a
majority of the members holds the record. A minority side is refused for as long as the split lasts. A
holder on that side may still believe it holds its lease after the larger side has taken it over,
until the heal, which is the case the epoch and its fence are for.

A claim first reads the lease's record from a majority of the members, the same
majority its commit needs, so an epoch already given out elsewhere is seen before this node proposes
one. The read asks every active member at once and goes on as soon as a majority has answered with
heads this node's view covers, within half the call's deadline. Short of that the claim is `failed`,
`why` names each node left out and the reason, and nothing is written. A cluster of one node is its own majority.

Where that is not enough, use one of these instead:

- state both sides of a split must be able to write goes in a register, and the heal merges it by
  (stamp, node id) (see @ref registers "Registers");
- a change the minority side must be refused for as long as the split lasts goes through Dannan's
  agreement, kept on disk by `dagda::agree::DurableStore` (see @ref agreement "Agreement kept on disk").

## A fault: a lease's record never leaves

In this release the record of every name ever leased stays in the cluster's one lease table, after a
release too, and the table holds 65,536 names. Past that every lease commit fails, on every node. It is
a fault of Dagda's and is being removed: a later release drops the record when the lease is released.
Until then, lease names from a small fixed set, such as one a shard or a device, and not one for each
client or message. A hosted system need not design round it for the long term.
