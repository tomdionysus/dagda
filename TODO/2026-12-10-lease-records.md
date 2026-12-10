# Lease records that end: the design

State (2026-12-10): the coordinator accepts the approach and raised four points ("Review" below); the fold, the commit
rules and the tests may be written, the stored form not merged until points 1 to 3 are settled. The code is being
written on this branch, tests with it. Two
tests of the fault are written, built and seen failing on 0.8.4's library (Release, Dannan 0.14.1; the other six of `LeaseSpace` pass). The maintainer's ruling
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

So a release removes the record in the release commit itself. There is no retention, and whether a record
survives never depends on a wall clock.

**One epoch floor in the head**, the highest epoch any release ended at: a release of a lease at epoch e raises it to at
least e + 1, the epoch a release has today (named "epoch floor"; `LeaseHead::floor` is already the write floor). A fold
takes the higher, and no less than the epoch of a record neither side keeps. It is one number for the table, not one per scope or name, which
would grow in its turn. A name with no record reads as released at the floor, so the next taker goes past it and a
fence that asks for the record still refuses a holder from before the drop. At a floor of 0 it reads as no record.
Epochs still only rise for a name; they may jump. Dannan's agreement keeps the same shape for the names it purges
(`dannan/agree/caspaxos.h`).

**A grant's epoch is set at commit**: the greatest of

- the epoch proposed (the standing one plus one, or the floor plus one for a name with no record);
- the standing record's epoch plus one, and the floor plus one, read from the parent head;
- the wall clock in microseconds (about 2^51 now, so it stays exact in a JSON number).

A fold never changes a record's epoch. The first three terms put every grant past all that its own head has seen, whatever
the clocks say. The clock's term is for what the head has not seen: a node that is behind, and two sides of a split, which
today grant one name at one epoch. A clock far ahead only makes the epochs after it rise by one. The grant answers its
epoch, and the release the one it ended at, as now.

Another holder's lease at the proposal's epoch or above still stands, so a taker that reads a held name is refused as
today. A release compares "at or past my proposal", since the granted epoch may be higher than the one proposed. What
changes for a hosted system: epochs are large numbers and jump. Nothing may expect the first to be 1.

**The bound is on taking a new name**, checked in the commit, with a reason. The codec has no count bound: a decoder is
bounded by the bytes it is given.

### A record below the other side's floor

Point 1 of the review: a node that is behind (floor 3) took n at epoch 4, while elsewhere n was held to epoch 10 and
released, floor 11. The clock's term puts the late grant past both, so the fence orders them rightly.

**Withdrawn: raising a kept record past the other side's floor.** The floor rises with any release of any name, so a fold
would have moved a holder's epoch for traffic that had nothing to do with it, and receivers would refuse its token while its
lease still stood. A model of the rules (60,000 random runs each, 2 to 4 nodes, 1 or 2 names) did that 21,434 times.

| rule | two nodes granted one epoch | epoch moved under a holder |
|---|---|---|
| floor and dots only | 43,192 of 155,802 grants | 0 |
| raised at a fold | 42,912 of 155,804 | 21,434 |
| clock at the grant | 0 of 155,714 | 0 |
| the same, clocks skewed | 476 of 155,966 | 0 |

Under every rule no lease was lost without a contender, each next grant passed its name's history, and every run settled
within 6 folds. It is a model, not the code: the C++ tests are still to be written.

**One gap left.** After a split a holder can survive a fold at an epoch below one its name was used at on the other side,
where that lease was released before the heal (3,496 of 153,278 folds, clocks in step). A receiver that saw the higher epoch
refuses the holder, though its lease stands. Decided: the fold marks the record with the other side's floor, kept as a
maximum and never shown as its epoch; the holder's next acquire then grants itself an epoch past the mark, which clears it.
It marks only a record the other side never saw, where that side holds none of the name and its floor is at or past the
record's epoch. A record of the name still held there bounds that side's history of it. A mark may be needless, when the
floor rose for another name: it costs one commit, and the holder's older epoch still stands.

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

- A node with no heads keeps its leases in memory (`LocalLeaseRecords`), with the same fault: a released name is kept, and
  a restart begins again at epoch 1. It takes the same rules: a release removes the record, one floor, the clock's term.
- Folding three heads in different orders can differ for a moment: a fold keeps one record for a name, so a loser it
  discarded may survive in another order. The results have equal clocks and must fold to one head (in the model they
  always did); to be tested over every order.
- Two sides that each take one name during a split longer than `dead_after` both hold it, as today, until the fold leaves
  one. Their epochs now differ unless the clocks agree to the microsecond, so a fence that has seen the higher refuses the
  other. The guide says so.
- A holder gone for good without releasing leaves a held record. It may be dropped only where the agreed roster says
  the node is retired; being unheard is not enough.
- The dots lean on the clock, so when authors are retired from it (the second fault in `ACTIVE.md`) an author named by
  a record's dot must stay, or the record be rewritten first.
- The whole table is written in every full head, so a large held table is costly. A tree is the larger answer. A bound
  per scope is left out: nothing has shown the need.

## Review (the coordinator, 2026-12-10)

1. Reuse of an epoch by a node that is behind: real, by the rule as first written. Answered by the clock's term above; test first.
2. Equal clocks, different leases. A holds L1; B a winning L2; C saw L2 and released it. (A+B)+C holds nothing, (B+C)+A
   holds L1. Folding those two results gives nothing, since the first covers L1. Keeping the losers would make the order
   not matter, but a released winner would then bring back a lease whose holder had been told it was lost, so losers
   are still dropped. What must be shown is that the exchange folds two heads with equal clocks and different hashes,
   and then stops: a test through the real exchange, counting the commits after it settles.
3. One change of stored form: the head clock's fix is designed and sent before this form is fixed, with a version
   number. Not a patch release, as older nodes refuse the form. A record's dot must outlive its author's retirement.
4. Size: the bound is on taking a new name, so a fold of several full sides holds at most their sum. To work out from
   the longest scope and name against the 128 MiB message, and to say what happens past it. Related, found by reading
   the same day: a commit whose delta does not fit one message may never reach a peer (`ACTIVE.md`).

## Tests

- `LeaseSpace.AReleasedLeaseLeavesTheTableAndAStaleHeadDoesNotBringItBack` (failing, as it should; its retention step
  goes, as a release drops the record at once)
- `LeaseSpace.TwoTablesUnderTheBoundFoldWhateverTheirSum` (failing, as it should)
- To write first: `n` taken on a node that is behind, beside a head that held and released it at a higher number, is
  granted past it; the epoch of a held lease is the same after every fold; a clock set back still grants past the record and
  the floor; the gap's mark; point 2 through the real exchange.
- To write: the fold in every order over random tables, clocks and floors; a lease taken beside a floor raised past it
  by other names survives the fold; a dropped name taken again is past its old epoch and the fence refuses the old
  holder; a full table refuses a new name and still serves those it holds; a node back after a long time; names without
  end through the contract; an old-form head folded with a new one.
- `LeaseSpace.AReleaseBeatsAnOlderClaimAndLosesToANewerEpoch` and `ACommitSweepsTombstonesPastTheirRetention` state the
  old rule (a tombstone is kept, then swept by age). They are rewritten for the new one, not deleted, and reported.
