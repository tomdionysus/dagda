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
- `epoch`: from 1, higher at every grant of the name;
- `since_unix_ms`: when the holder claimed it, on the holder's wall clock.

Leases are named within a *scope*. A scope is usually one hosted system, or one part of it, and
a name is one lease within it. Every record lives in one head space, `lease`, which every node
opens when it starts, keyed by the scope and the name. A record kept in a head space is
replicated to every node that holds the space, so it is cluster-wide, and it survives a restart.
A node opened with `NodeOptions::heads` off keeps its lease records in its own memory instead: no
other node sees them and a restart forgets them. Its epochs start again at 1 after a restart, so they
fence only a receiver in the same process, which forgets with it: never pass one to another process.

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

A record stands only while its lease is held: a release takes it out, so the space's size follows the
leases held and not the names ever used. That leaves a missing record to explain, and the heads explain
it. Each head carries a clock of the commits it has seen, and each record the commit that granted it.
When one side of a fold has a record the other lacks, it is dropped only if the other side's clock
covers that grant: that side saw the lease and let it go. Otherwise that side has not seen it yet, and
it is kept. Where both sides hold the name by different grants, each is judged so, and of two that
survive the lease order's is kept.

Released names are forgotten, but their epochs are not used again: the head keeps an *epoch floor*, the
highest epoch any release ended at, and a name with no record is next granted past it. Epochs so rise by
more than one at times, and `read` gives a released name as released at the floor.

The fold of two heads depends only on those two heads, and not on the node doing it, its clock, or
which is given first, so every node that folds the same pair makes the same commit.

A lease space is not a register space, and that is on purpose. Registers are ordered by
(stamp, node id), so the later write wins. Under that order a concurrent claim at a lower epoch
with a later stamp would win, and a stale holder would stand again. Under the lease order an epoch
never goes back, and the fence depends on that.

## How many leases there may be

There is no limit on how many names are used over time. What is limited is how many leases are held at
once, in the whole cluster: a *new* name is refused when the space holds 65,536 leases, or when their
records would pass 16 MiB, counting 96 bytes for each and its scope and name. With scope and name
together at 30 bytes that is the count; at the longest, 4,096 bytes, it is about 4,000 leases. The
`acquire` answers `failed` and says so in `why`. Leases held can still be released and taken over, and a
release makes room at once. So release a lease when its work has ended for good.

The limit in bytes is there because every head carries all the leases held, in one message of at most
128 MiB. The two sides of a split can each fill their own, and the fold holds both: up to seven full
sides still fit.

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
or a brief drop does not move the work), another member's `acquire` takes it, at a
higher epoch. When the old holder comes back it reads the higher epoch, its `standing()` no longer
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
lease. An equal epoch is admitted: it is the holder's own, unless two sides of a split each granted
the name at that epoch, which an epoch alone cannot tell. `lease::fence(known, epoch)` is that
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
  it takes the lease's record out and raises the epoch floor past its epoch, so the next `acquire` on
  any node takes the lease at once, at a higher epoch. It is refused, and writes nothing, unless `mine`
  still stands. When a stale holder's release and a takeover are both committed before either is seen,
  the takeover stands: the release ends the claim it was made of and no other.
- **Take-over.** `Context::Leases::take_over(scope, name)` takes the lease at a higher epoch whoever
  holds it, present or not, on the caller's word that the holder's work has ended: for example,
  after its call to the old holder ended the old connection. The old holder's `standing()` turns
  false and the fence refuses its epoch, exactly as after a takeover on absence.
- **A lease's own window.** `acquire(..., absence)` sets this lease's window in place of the
  node's `LeaseOptions::absence`, for work that must move within seconds. Absence counts from when
  Dannan's roster dropped the holder, so after a silent holder the wait is Dannan's `dead_after`
  and then the window; a window below `dead_after` adds nothing.

Each is a majority commit, as `acquire` is: a lease is taken, released or taken over only where a
majority of the active nodes holds the record. A hosted system that must serve both sides of a
split keeps that state in a register instead, which either side may write and the heal merges by
(stamp, node id) (see @ref registers "Registers").
