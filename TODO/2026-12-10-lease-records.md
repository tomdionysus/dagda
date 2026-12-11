# Lease records that end: the design

State (2026-12-10): the approach is accepted by the coordinator, who raised four points, then four more on the epochs
("Review"). The fold, the commit rules, the stored form, the local records and the fence are written on this branch with
their tests (`dagda/test/lease_space_test.cpp`); syntax checked only, not built or run. The stored form is not merged until
the review's points are settled. The maintainer's ruling behind it: state that only grows under a hard limit is a fault, Dagda
fixes its own, and no other project changes its code for it.

## The fault

- A release is a record like any other, and nothing ever marks one removed, so every name ever leased keeps a record.
- The table holds 65,536 names for the whole cluster. Past it the head cannot be encoded, so every lease commit fails.
- The fold checks no size: two sides of a split, each under the bound, can make a head that cannot be encoded.

## What must hold

1. The table's size follows the leases that are held, not the names ever used.
2. No epoch is granted twice to one holder for one name, dropped or not, so an epoch with its holder names one grant
   exactly: the fence depends on it.
3. The fold stays a pure function of the two heads (H8), takes no base, and never fails on size.
4. A lease is lost only to a contender for the same name, never to traffic on other names.
5. A full table refuses a new name with a reason. Taking over, releasing and reading a lease it holds still work.
6. acquire, release, take_over, read and standing keep their shapes. No hosted system changes its code.

## The design

**Each record carries its dot**, the author and sequence of the commit that wrote it, and the head's clock is the
context a deletion is judged by:

- The same lease on both sides: kept, with the greater dot.
- Otherwise a record survives when the other side's clock does not cover its dot (that side never saw it), and goes when
  it does (that side saw it, and removed or replaced it). Of two survivors, the winner by the lease order, with its dot.

So a release removes the record in the release commit itself. There is no retention, and whether a record
survives never depends on a wall clock.

**One epoch floor in the head**, the highest epoch any release ended at: a release of a lease at epoch e raises it to at
least e + 1, the epoch a release has today (named "epoch floor"; `LeaseHead::floor` is already the write floor). A fold
takes the higher, and no less than the epoch of a record neither side keeps. It is one number for the table, not one per scope or name, which
would grow in its turn. A name with no record reads as released at the floor, so the next taker goes past it and a
fence that asks for the record still refuses a holder from before the drop. At a floor of 0 it reads as no record.
Epochs still only rise for a name; they may jump. Dannan's agreement keeps the same shape for the names it purges
(`dannan/agree/caspaxos.h`).

**A grant's epoch is set at commit**: the greatest of the epoch proposed, the standing record's plus one, its mark's plus
one (below), and the floor plus one, read from the parent head. A fold never changes a record's epoch. So a grant is past
all that its own head has seen of the name. The grant answers its epoch, and the release the one it ended at, as now.

**What is exact, and what is not.** A node's own head holds its own grants, so it never grants itself one epoch twice:
(epoch, holder) names one grant with no agreement and no clock. An epoch alone cannot: it has 64 bits, a node id has 128, and
Dannan's roster gives a member no number (looked for, 2026-12-10; its hybrid clock breaks ties by the whole node id). So
the fence takes the holder: `EpochFence::admit(name, epoch, holder)` admits one holder at an epoch (since changed to the grant: "Settled with the coordinator", 1). The call by epoch alone
stays, and says it cannot tell two holders apart. Nobody uses `EpochFence` yet; only Manannan reads an epoch.

Another holder's lease at the proposal's epoch or above still stands, so a taker that reads a held name is refused as
today. A release compares "at or past my proposal", since the granted epoch may be higher than the one proposed. What
changes for a hosted system: an epoch may jump, since the floor is shared by every name.

**The bound is on taking a new name**, checked in the commit, with a reason. The codec has no count bound: a decoder is
bounded by the bytes it is given.

### A record below the other side's floor

Two sides of a split, or a node that is behind, do not see each other's grants. A fold can then leave a holder at an
epoch that another holder had on the other side, or below one. A receiver that admitted that other refuses this one,
though its lease stands. No rule without agreement prevents it, so the fold says it:

- The kept record is marked (`LeaseEntry::passed`) with the highest epoch the other side knows the name to have reached,
  when that is at or past its own: by the record there (its epoch or its own mark), or by the floor where there is none.
- The mark is never shown as the epoch. The holder's next acquire() grants itself an epoch past it, which clears it.
- A mark may be needless, when the floor rose for another name. It costs one commit; the older epoch still stands.

**Withdrawn: raising a kept record past the other side's floor.** The floor rises with any release of any name, so a fold
would have moved a holder's epoch for traffic that had nothing to do with it, and receivers would refuse its token while its
lease stood: 21,434 times in 60,000 random runs of a model.

**Withdrawn: the wall clock as a term of the epoch.** It made a collision rare, not impossible (476 of 155,966 grants with
skewed clocks), let one node with a clock far ahead lift every later epoch for good, and made epochs large. With the
holder in the fence it bought only order against what a head has not seen, which a clock cannot promise either.

**What the fence does not promise, for the guide.** While a split lasts, each side may grant the name, and receivers on
each side admit their own side's holder. A receiver that both reach admits the higher epoch, which need not be the later
grant, and at equal epochs the first it heard of.

**Where a name must have one holder, split or not: Dannan's agreement.** A holder written by compare and set in an agreed
record is exact: a majority of all members decides, so two sides can never both grant, and its version is a token that is
unique alone. The cost is that the minority side, and a cluster with most members down, can take nothing. Leases are for
work that must go on there and is safe done twice for a while; agreement is for work that is not.

### Why not the floor alone

With only a floor, a lease newly taken while another node raises the floor past its epoch is dropped at the fold with
no contender. A third node could then take the name at once while the first still works. The dot tells "dropped there"
from "not seen there" exactly, so this cannot happen.

### The form

A new head, delta and entry form. An older node refuses the new form, so it fails closed, and all nodes are upgraded
together; the changelog and the upgrade page say so. A new node reads both:

- A head read in the old form is kept as it was read, releases included, and is written back in the old form, because
  Dagda replays its journal by hash and a converted head would not match. Every commit and every fold writes the new form.
- A record from the old form has no dot, and keeps none until its lease is next granted. Giving it the dot of the first
  new commit over it was wrong: two nodes would each do that, one lease would have two dots, and a release on one side
  would be undone at the fold, since its clock does not cover the other's dot. The first new commit and every fold drop
  the old releases into the epoch floor.
- A fold judges a record with no dot by the floor: the same lease on both sides is kept; held on one side only, it is gone
  at or below the other side's floor (or its release of that name) and kept above it.
- The cost, during the upgrade only: a lease taken by an old node just before, on a side that has not folded, can be
  lost to the floor. Its holder's `standing()` turns false, and the next epoch is higher.

## Open

- A node with no heads keeps its leases in memory (`LocalLeaseRecords`). It now takes the same rules. It still starts
  again at epoch 1 after a restart, as its receivers are on the same node and forget with it.
- Folding three heads in different orders can differ for a moment: a fold keeps one record for a name, so a loser it
  discarded may survive in another order. The results have equal clocks and must fold to one head (in the model they
  always did); to be tested over every order.
- Two sides that each take one name during a split longer than `dead_after` both hold it, as today, until the fold leaves
  one. The guide says so.
- `HeadLeaseRecords::Shared::unconfirmed` dropped a name only when its commit was confirmed, so a name whose claim fell
  short and was then lost to another holder stayed for good. Written, not built: the refresh's job, after the converged
  read, drops every name whose claim that head has seen (its clock covers the grant's dot) and no longer holds. The dot is
  kept with the name so that a view lagging this node's own commit drops nothing. A release that falls short no longer
  enters the map. Still to test: a claim refused by the peers, lost to another holder, leaves nothing behind.
- A holder gone for good without releasing leaves a held record. It may be dropped only where the agreed roster says
  the node is retired; being unheard is not enough.
- The dots lean on the clock, so when authors are retired from it (the second fault in `ACTIVE.md`) an author named by
  a record's dot must stay, or the record be rewritten first.
- The whole table is written in every full head, so a large held table is costly. A tree is the larger answer. A bound
  per scope is left out: nothing has shown the need.

## Review (the coordinator, 2026-12-10)

1. Reuse of an epoch by a node that is behind: real. Answered by the holder in the fence and the mark.
   The coordinator refused the clock's term: not exact, unbounded, past 2^53.
2. Equal clocks, different leases. A holds L1; B a winning L2; C saw L2 and released it. (A+B)+C holds nothing, (B+C)+A
   holds L1. Folding those two results gives nothing, since the first covers L1. Keeping the losers would make the order
   not matter, but a released winner would then bring back a lease whose holder had been told it was lost, so losers
   are still dropped. What must be shown is that the exchange folds two heads with equal clocks and different hashes,
   and then stops: a test through the real exchange, counting the commits after it settles.
3. One change of stored form: the head clock's fix is designed and sent before this form is fixed, with a version
   number. Not a patch release, as older nodes refuse the form. A record's dot must outlive its author's retirement.
4. Size: worked out, and the count alone was wrong. An entry is at most about 75 bytes and its key (scope and name
   together, at most 4,096 bytes), so 65,536 of the longest come to 270 MB, past the 128 MiB a message may be
   (Dannan's `SessionLimits::max_message_bytes`): the head could not be sent. A new name is now also refused when the table's
   entries would pass 16 MiB (`LeaseSpace::has_room`, 96 bytes an entry and its key). A fold holds at most its sides' sum,
   so seven full sides still fit in one message with room for the clock. A split into more sides than that, each
   filled on its own, could make a head too large to send: the guide states it. A delta past the limit is no
   case of its own: it is kept only when smaller than the full record.

## A node that lost its store (the coordinator's point a; read 2026-12-10, nothing built)

What stops a repeated dot today, in `heads/replica.cpp`:

- An empty store has no author file, so the node takes a fresh random author (`load_author_locked`) and never goes on under
  its node id. No dot repeats.
- A sequence is written to disk before its dot is used (`reserve_mutation_dot`), so a crash repeats none.
- **An older store, restored from a copy, is not covered.** Its author file says a lower sequence than was used. The
  node goes past what the head it has shows, so it is safe once it has folded a peer's head, and not before: a commit
  made first repeats a dot that may name another commit elsewhere. This is every space's, not the leases' alone. The remedy today is by hand:
  an empty `author-chain-broken` in each `heads/<space>/` before the first start gives a fresh author (`docs/guide/restore.md`
  and its test, on `feature/durable-store`). It is open when that step is missed, and the step does not stop a repeated epoch.

What stops a repeated (epoch, holder) today: only a head that remembers the name. A node with an empty or older store that
hears no peer grants itself epochs from its own head again, under the same node id. The commit asks for a majority of the
nodes active, so this needs the node to count itself alone, as after the absence time.

Settled with the coordinator (2026-12-10), not built:

1. **The fence takes the grant's author in place of its holder.** An author is drawn at random by one node for one space, so
   (epoch, author) says all that (epoch, holder) does, and an emptied store's grants are never taken for the old ones. The
   holder stays in the record, for membership. `LocalLeaseRecords` has no dots: it draws an author for each process.
   **The fence is written (2026-12-11, not built):** `EpochFence::admit(name, epoch, GrantId)` and `observe(name, lease, GrantId)`,
   `GrantId` being the author and the start's tag. Nothing hands a holder its `GrantId` yet: with the clock's starts, `Acquisition` and
   `read` must carry it (the commit's dot has it), it must reach the receiver in the hosted system's message, and the guide's
   "Fencing" must say to send it.
2. **A node takes a fresh author at its first commit in a space after every start.** No question to peers is exact: a dot may
   have reached none of them while its grant's token reached a receiver. Taken at the commit and not the start it is as
   exact, since an author is only used to commit, and an idle start costs nothing. Cheaper and not exact: the boot id (a
   restore within one boot), the author file's inode and times (an image or a snapshot rollback keeps them), a start count
   confirmed by a majority (the other side could not commit). Not covered: a virtual machine put back with its memory.

**Not to be built before authors can be retired**, or it is growth with no removal under a hard limit. A head holds 65,536
authors (`heads/record.cpp:210`, `:222`) and past that every commit of the space fails: one committing start every 5 s is
there in 3.8 days. Lower still, an object's ledger record holds 682 authors (16 KiB): in released code a release copies the
whole clock into it, so 682 starts in all, about an hour of that loop, and the store may not open again (fixed on
`feature/clock-growth`, which must ship with or before this); after that fix, an object claimed by 682 authors takes no more.
Also `author.meta` keeps only the last 64 authors as the node's own.

Retirement, what is necessary and what is open:

- Its node has finished with the author; every member holding the space has shown a head that covers its last number; no live
  record names it (one that does is given a new dot first).
- Dropped sooner, a member that returns with a dot of it has a deleted entry taken for a new one, or the reverse.
- **A draft that needs no retirement for restarts: `2026-12-10-authors.md`** (a start within an author, one entry a store).
- **Open:** a member away holds every retirement back, so that rule alone is no bound. The design must give the bound as a
  number and say what happens at it. It goes to the coordinator before any code.

## Tests

In `lease_space_test.cpp`, each from a rule above: a release ends its own claim and no other (three cases, one with the mark);
a released lease leaves the table and a stale head does not bring it back; the head's size does not follow the names ever
used, and no epoch is reused; a full table refuses a new name and nothing else; two sides under the bound fold whatever
their sum; an old head replays and the next commit writes the new form; a release of a lease from the old form stands;
the codec refuses what goes back; and `EveryOrderOfFoldsKeepsTheRules`, 400 random runs of four nodes, checking the
pair's uniqueness, releases, loss without a release, the mark, and that two orders settle.

Written 2026-12-10, not built: the keeper's acquire past a mark (`lease_keeper_test.cpp`), the fence with the holder
(`lease_fence_test.cpp`, now with the grant's author and tag), the local records (`lease_local_records_test.cpp`). Through the contract and the
real exchange (`lease_heads_test.cpp`): `NamesTakenAndLetGoLeaveAnEmptyTableOnEveryNode`, and point 2's
`TwoHeadsOfOneClockAndDifferentLeasesFoldToOneAndStop`. Point 4's size: `TheLongestNamesFillATableByItsBytes`.

Rewritten for the new rule, to be reported: `AReleaseBeatsAnOlderClaimAndLosesToANewerEpoch` (now
`AReleaseEndsTheClaimItWasMadeOfAndNoOther`), `ACommitSweepsTombstonesPastTheirRetention` (now the head's size and no
epoch reused), `ATakeoverAtTheNextEpochBeatsAConcurrentReclaimInAnyOrder` (a re-claim at the held epoch is no grant).
