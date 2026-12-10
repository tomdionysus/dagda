# Lease records that end: the design

State (2026-12-10): design settled in this repository, code not started. Two tests of the fault are written, built and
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

- A record on both sides: the winner by the lease order, with its own dot; the greater dot where the leases are equal.
- A record on one side only: dropped when the other side's clock covers its dot (that side saw it and removed it),
  kept when it does not (that side never saw it).

So a release removes the record in the release commit itself. There is no retention and no wall clock in the rule.

**One epoch floor in the head**, the highest epoch of any record ever dropped (named "epoch floor"; `LeaseHead::floor`
is already the write floor). A fold takes the higher. It is one number for the table, not one per scope or name, which
would grow in its turn. A name with no record reads as released at the floor, so the next taker goes past it and a
fence that asks for the record still refuses a holder from before the drop. At a floor of 0 it reads as no record.
Epochs still only rise for a name; they may jump. Dannan's agreement keeps the same shape for the names it purges
(`dannan/agree/caspaxos.h`).

**An epoch for a name with no record is set at commit**, from the parent head's floor plus one, not from the view the
caller read. The floor moves with every release of any name, so a proposal made from an older view would otherwise be
refused on a busy table. The release answers the epoch it ended at, as now.

**The bound is on taking a new name**, checked in the commit, with a reason. The codec has no count bound: a decoder is
bounded by the bytes it is given.

### Why not the floor alone

With only a floor, a lease newly taken while another node raises the floor past its epoch is dropped at the fold with
no contender. A third node could then take the name at once while the first still works. The dot tells "dropped there"
from "not seen there" exactly, so this cannot happen.

### The form

A new head, delta and entry form. A new node reads the old form and writes the new one; an older node refuses the new
form, so it fails closed, and all nodes are upgraded together. The changelog and the upgrade page say so.

## Open

- A record read from the old form has no dot. It has to fold as uncovered (kept) until a commit rewrites it, and a
  release still in the old form has to be dropped once, raising the floor. To be settled by a test of a mixed pair.
- Folding three heads in different orders can differ for a moment (an old one-sided record whose dot is not covered
  yet). The results have equal clocks and must fold to one head; to be tested over every order.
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
