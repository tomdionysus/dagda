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
- `standing(scope, name, mine)` says whether the lease `mine` still stands against that record.

`acquire` reports what happened as a `lease::Acquisition`, whose `lease` is the record as this
node holds it afterwards and whose `why` says how it decided:

| Outcome          | Written? | Meaning                                                                 |
|------------------|----------|-------------------------------------------------------------------------|
| `held`           | no       | This node already holds the lease.                                      |
| `taken`          | yes      | The claim was written, and the record as it stands names this node.     |
| `held_elsewhere` | no       | A member holds it, or a holder absent for less than the absence window. |
| `waiting`        | no       | It may be taken, but this node's rank has not come yet.                 |
| `lost`           | yes      | The claim was written, but another node's claim stands over it.         |
| `failed`         | unknown  | The write did not complete; `why` says why.                             |

A `failed` acquisition whose deadline passed may still land. Reading the record tells you.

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

Two nodes can each take a free lease on their own view before either has seen the other's
claim. When the heads fold, the lease order keeps one, and the other node learns that it lost,
either from `acquire` itself (`lost`) or, later, from `standing()`. Likewise, an old holder that
was cut off rather than stopped still believes it holds the lease until its view receives the
takeover. So two nodes can both believe they hold a lease until their views fold together. Code
that acts under a lease must allow for that, and the fence below is how it does.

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

## Not offered yet

- **No release call.** A lease ends only by its holder's absence. `LeaseRecords` has no release,
  so a holder that has finished cannot hand the lease on early.
- **Releases are an open design item** (`TODO/2026-11-23-head-backed-leases.md`, case 5). A
  record's tombstone is a time (`removed_unix_ms`), not the epoch it released, so a release reads
  as standing over any claim made before it. A stale holder's release, written after a takeover
  it had not seen, would then hide the takeover. Nothing writes a release today, so this cannot
  happen yet. Before a release call is offered, the tombstone will name the epoch it released and
  stand only over that epoch or an older one.
