# Lease records that end: the design

State (2026-12-10): design sent to the coordinator, who asked to see it before it is built; code not started. Two tests of the fault are written, built and
seen failing on 0.8.4's library (Release, Dannan 0.14.1; the other six of `LeaseSpace` pass). The maintainer's ruling
behind it: state that only grows under a hard limit is a fault, Dagda fixes its own, and no other project changes its
code for it.

## The fault

- A release is a record like any other, and nothing ever marks one removed, so every name ever leased keeps a record.
- The table holds 65,536 names for the whole cluster. Past it the head cannot be encoded, so every lease commit fails.
- The fold checks no size: two sides of a split, each under the bound, can make a head that cannot be encoded.

## What must hold

1. The table's size follows the leases that are held, not the names ever used.
2. No epoch is used twice for one name, dropped or not: the fence depends on it.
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

So a release removes the record in the release commit itself. There is no retention and no wall clock in the rule.

**One epoch floor in the head**, the highest epoch any release ended at: a release of a lease at epoch e raises it to at
least e + 1, the epoch a release has today (named "epoch floor"; `LeaseHead::floor` is already the write floor). A fold
takes the higher, and no less than the epoch of a record neither side keeps. It is one number for the table, not one per scope or name, which
would grow in its turn. A name with no record reads as released at the floor, so the next taker goes past it and a
fence that asks for the record still refuses a holder from before the drop. At a floor of 0 it reads as no record.
Epochs still only rise for a name; they may jump. Dannan's agreement keeps the same shape for the names it purges
(`dannan/agree/caspaxos.h`).

**An epoch for a name with no record is set at commit**, from the parent head's floor plus one, not from the view the
caller read. The floor moves with every release of any name, so a proposal made from an older view would otherwise be
refused on a busy table. The release answers the epoch it ended at, as now. A name that has a record keeps today's
rule: the proposal must be past it, and another holder's lease at the proposal's epoch or above stands. So a takeover
and a release that meet at one epoch leave the taker holding.

**The bound is on taking a new name**, checked in the commit, with a reason. The codec has no count bound: a decoder is
bounded by the bytes it is given.

### Why not the floor alone

With only a floor, a lease newly taken while another node raises the floor past its epoch is dropped at the fold with
no contender. A third node could then take the name at once while the first still works. The dot tells "dropped there"
from "not seen there" exactly, so this cannot happen.

### The form

A new head, delta and entry form. An older node refuses the new form, so it fails closed, and all nodes are upgraded
together; the changelog and the upgrade page say so. A new node reads both:

- A head read in the old form is kept as it was read, releases included, and is written back in the old form, because
  Dagda replays its journal by hash and a converted head would not match. Every commit and every fold writes the new form.
- A record from the old form has no dot. The first new commit over it gives it that commit's dot, and drops its releases
  into the epoch floor. A fold judges one with no dot by the floor: gone at or below the other side's, kept above it.
- The cost, during the upgrade only: a lease taken by an old node just before, on a side that has not folded, can be
  lost to the floor. Its holder's `standing()` turns false, and the next epoch is higher.

## Open

- Folding three heads in different orders can differ for a moment: a fold keeps one record for a name, so a loser it
  discarded may survive in another order. The results have equal clocks and must fold to one head; to be tested over
  every order.
- Two sides that each take one name during a split longer than `dead_after` can both hold it at one epoch, as today.
  The fold leaves one holder, and the fence cannot tell the other's late action at that same epoch from the winner's.
  This design does not make it better or worse. It is written down in the guide, not solved here.
- A holder gone for good without releasing leaves a held record. It may be dropped only where the agreed roster says
  the node is retired; being unheard is not enough.
- The dots lean on the clock, so when authors are retired from it (the second fault in `ACTIVE.md`) an author named by
  a record's dot must stay, or the record be rewritten first.
- The whole table is written in every full head, so a large held table is costly. A tree is the larger answer. A bound
  per scope is left out: nothing has shown the need.

## Tests

- `LeaseSpace.AReleasedLeaseLeavesTheTableAndAStaleHeadDoesNotBringItBack` (failing, as it should; its retention step
  goes, as a release drops the record at once)
- `LeaseSpace.TwoTablesUnderTheBoundFoldWhateverTheirSum` (failing, as it should)
- To write: the fold in every order over random tables, clocks and floors; a lease taken beside a floor raised past it
  by other names survives the fold; a dropped name taken again is past its old epoch and the fence refuses the old
  holder; a full table refuses a new name and still serves those it holds; a node back after a long time; names without
  end through the contract; an old-form head folded with a new one.
- `LeaseSpace.AReleaseBeatsAnOlderClaimAndLosesToANewerEpoch` and `ACommitSweepsTombstonesPastTheirRetention` state the
  old rule (a tombstone is kept, then swept by age). They are rewritten for the new one, not deleted, and reported.
