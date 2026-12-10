# Lease records that end: the design

State (2026-12-10): proposed; two failing tests written, not yet run. The maintainer's ruling behind it: state that only
grows under a hard limit is a fault, Dagda fixes its own, and no other project changes its code for it.

## The fault

- A release is a record like any other, and nothing ever marks one removed, so every name ever leased keeps a record.
- The table holds 65,536 names for the whole cluster. Past it the head cannot be encoded, so every lease commit fails.
- The fold checks no size: two sides of a split, each under the bound, can make a head that cannot be encoded.

## What must hold

1. The table's size follows the leases that are live or lately released, not every name ever used.
2. No epoch is used twice for one name, dropped or not: the fence depends on it.
3. The fold stays a pure function of the two heads (H8), in any order, and never fails on size.
4. A full table refuses a new name with a reason. Taking over, releasing and reading a lease it holds still work.
5. acquire, release, take_over, read and standing keep their shapes.

## The proposal: one epoch floor in the head

- The head carries one number, the floor: the highest epoch of any record it has dropped. One for the table, not one per
  scope or name, which would grow in its turn.
- A name with no record reads as released at the floor. So the next taker goes one past it, and a fence that asks for
  the record still refuses a holder from before the drop. With a floor of 0 it reads as no record, as now.
- A commit drops each release older than the retention (7 days) and raises the floor to the highest epoch dropped.
- The fold takes the higher floor. A record on one side only is kept if its epoch is above the other side's floor, and
  dropped if not. It needs no base.
- The bound moves from the codec to the taking of a new name. The decoder is bounded by the bytes it is given.

## What it costs, and what is open

- A lease newly taken while another node raises the floor past its epoch is lost at the fold. Its holder's `standing()`
  turns false and it takes the name again, higher. That is safe, but it is a loss with nobody else holding the lease.
  The alternative is the dot of its commit on each record, judged against the other head's clock: exact, but larger
  records, and it leans on the clock, which never drops an author today (the second fault in `ACTIVE.md`).
- A holder that goes for good without releasing leaves a live record. It may be dropped only where the agreed roster
  says the node is retired; being unheard is not enough.
- A bound per scope, so that one project cannot use up the rest.
- The head's form changes: how a cluster of mixed versions reads it has to be settled before any code.
- The whole table is written in every full head, so a large live table is costly. A tree is the larger answer.

## Tests

- `LeaseSpace.AReleasedLeaseLeavesTheTableAndAStaleHeadDoesNotBringItBack` (written)
- `LeaseSpace.TwoTablesUnderTheBoundFoldWhateverTheirSum` (written)
- To write: the fold in every order over random tables and floors; a dropped name taken again is past its old epoch and
  the fence refuses the old holder; a full table refuses a new name and still serves those it holds; a node back after
  longer than the retention; names without end through the contract.
