# Lease records that end: the design

State (2026-12-10): the coordinator accepts the approach and raised four points ("Review" below); the fold, the commit
rules and the tests may be written, the stored form not merged until points 1 to 3 are settled. Code not started. Two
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

### A record below the other side's floor

Point 1 of the review: a node that is behind (floor 3) takes n at epoch 4, while elsewhere n was held to epoch 10 and
released, floor 11. The dots keep the record, at an epoch below ones n has already used. The floor cannot say whether n
or other names raised it, so dropping the record would lose leases to traffic on other names, and keeping it as it is
breaks rule 2. So the record is kept and its epoch goes up:

- A record has two epochs: the one it was **granted** at, which never changes, and the one it **stands** at.
- When a fold keeps a record the other side's clock does not cover, it stands at no less than that side's floor + 1.
  The same grant on both sides stands at the higher of the two. Nothing else in a fold moves it.
- Of two survivors the winner is judged by the granted epochs (then `since`, then node id), never by the raised ones:
  a floor raised by other names must not let a late claim at 4 beat a holder at 10. The next grant goes past the epoch
  the record stands at.

By reasoning, to be proved by the test over every order: a record's final epoch is the greatest of its own and one past
the floor of every head that had not seen it, so the order of folding does not change it.

What a holder sees: its lease stands, by its grant. `read()` answers the raised epoch. A resource that has seen a later
epoch refuses the old token, and the holder takes the new one from `read()`. To check in the code before it is built:
what `standing()` and `release()` compare, and that a hosted system which treats a fence refusal as a lost lease and
acquires again is given its own lease at the raised epoch.

Not changed by this: two sides apart can each grant one name at one epoch, as today.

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

## Review (the coordinator, 2026-12-10)

1. Reuse of an epoch by a node that is behind: real, by the rule as first written. Changed above; test first.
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
- To write first: `n` taken at 4 on a node that is behind, folded with a head that released it at 11, stands past 11 and
  its old token is refused; the same with `n` held elsewhere at 10, where 10 wins; point 2 through the real exchange.
- To write: the fold in every order over random tables, clocks and floors; a lease taken beside a floor raised past it
  by other names survives the fold; a dropped name taken again is past its old epoch and the fence refuses the old
  holder; a full table refuses a new name and still serves those it holds; a node back after a long time; names without
  end through the contract; an old-form head folded with a new one.
- `LeaseSpace.AReleaseBeatsAnOlderClaimAndLosesToANewerEpoch` and `ACommitSweepsTombstonesPastTheirRetention` state the
  old rule (a tombstone is kept, then swept by age). They are rewritten for the new one, not deleted, and reported.
