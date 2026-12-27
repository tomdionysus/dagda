# The collection rule: what makes an object safe to remove

Status: DRAFT 1, 2026-12-27, for LDC's review; then to the maintainer in plain words. No code until both agree. It answers the
maintainer's "discuss with it before it writes something crap" on "Two lists agree". Everything under "Today" was read in the
code of feature/space-references (`130444f82`); nothing here has been compiled, run or measured.

## Today, and what is wrong with it

1. **The guard "no head known since the build" is node-wide**, one stamp over every open space, asked at each removal. The window
   runs from the start of the build to each removal. What went before a trip stays gone; the rest of the pass is dropped. If a head
   moves between the build and the first removal of every pass, nothing is ever freed. **So the fault is still there in `130444f82`,
   for a node whose commits come faster than its build.** No figure exists for a store of the forge's size
   (`maintenance.inventory.build_us` would give it).
2. **The second list mostly repeats a guard we had.** An object goes only when its sighting has matured: a complete list lacked it
   at least the grace ago, and no sweep since saw it named or claimed. That is an earlier list agreeing, per object, far older than
   the list before this one, and it is on disk. What `130444f82` really changes is that the pass that built a list may use it.
3. **The earlier list is kept in memory**, so after a restart there is none and the first building pass removes nothing. Safe. But
   nothing drops it at a founding, a roster change or a space opened: **such a list does count as the earlier one today. A gap.**
4. **Reuse.** A put of bytes already held renews the object's age, DATA and CONTROL, and the age is asked again at the removal, under
   the object's lock. A DATA write always puts, here and on every member it reaches. Three weak places:
   - a commit that finds a CONTROL node already held does not put it: it holds it, then claims it. Safe on this node; its age is not renewed;
   - a loose object's renewal ignores a failure to set the file's time and still answers success;
   - a claim that comes and goes between two sweeps leaves the old sighting standing, so the object can go with no new wait.
5. **Time spent switched off counts as grace.** A sighting made before a long stop is mature at the start, before the node has heard
   what the others committed. The object may be named by a head it has not yet received.
6. **An unreadable or incomplete space stops all removal on the node**, whichever space it is.

## The rule

An object goes when all of these hold. "Use" is a put, a claim added, a hold ended, or a sweep that found it named.

| # | Guard | Scope | The race it closes |
|---|---|---|---|
| 1 | No standing head, held view or value names it, in a complete list | object, list over all open spaces | the ordinary case |
| 2 | The grace has run since its last use | object | bytes written, or found and reused, before the commit that names them |
| 3 | No claim and no hold | object | a commit or merge of this node, which claims before it is accepted; a running reader or writer |
| 4 | No head that arrived since the list names it ("late names") | object | another node's head, known here before its claims are |
| 5 | CONTROL only: not staged in the current epoch | object | nodes staged for a commit in hand |
| 6 | Every open space has arrived since this node started or was founded again | node | 5 above: a returning node that has not heard yet |

Guards 2 to 4 are asked again at the removal, after the object is marked. A claim that comes after the mark is told "not present", and
the claimant sends the bytes again; that answer exists today.

**Why guard 4 cannot simply go** (the case that breaks "freshen, and drop the guard"): node A commits a head naming an old CONTROL node
or an object by its id. A had it already, so nothing is put on B. On B it is old, unnamed and unclaimed. B takes A's head, and A's claim
follows later. Freshening on A tells B nothing. B removes its copy just as a head it knows names it. Usually that costs one copy, sent again;
but where the commit took the object as carried from its parent, no holder was asked first, and B's may be the last copy.

**Why it cannot be per space:** an object nothing names or claims carries no space, so there is no telling whose it was. It can be per object.

**Late names, which replace the node-wide guard.** When a head has moved, the sweep walks only the difference between the head it listed and
the new one, and adds what is newly named to the live set. The cost is the size of the change, not of the store. At each removal: mark,
ask whether anything moved since the last catch-up; if so take the mark back, catch up, and try that object again, a bounded number of times,
then leave it for the next piece and go on. The window falls from a whole build to one check. What is left in theory, a head moving inside
every such check, is counted and shown.

**What a write does.** It uses what it reuses: a put renews the age or fails; a commit renews each CONTROL node it finds; a claim or an ended hold
drops the sighting. A publication that takes longer than the grace between its put and its commit must hold what it wrote, or write it again.

**After a restart:** ages, claims and sightings are on disk; holds are gone with the operations they served; guard 6 waits. **After a founding again or a
roster change:** the list is built again and guard 6 starts over; ages and claims stand. **A node alone** has nobody to hear from, so
guard 6 must open for it. How it tells "alone" from "cut off" is open question 1.

**One set of guards.** DATA, CONTROL by the grace, and CONTROL "sooner" go through one check. The two CONTROL ways differ in the length of guard 2 and in
one extra guard only: sooner also needs every member to have answered that nothing there keeps it. Continuous collection chooses which piece runs
and when; it has no guards of its own.

**Tombstones** are not objects, and guard 2 does not fit them. A retirement goes only by comparing at the moment of erasing: the key
still holds this very retirement, past its grace, else it stays. That makes a late write safe with no list and no node-wide guard. Read
2026-12-27: Dagda's own spaces never hand the collector a retirement and ignore what it decides, so this concerns only a host that registers its own
provider. The collector gives that host the id, the stamp and the token, and does not compare; the contract does not ask the host to. So the compare must
be written into `collect_garbage`'s contract, and a host that erases by key alone is told. Until then the late-write race is the host's.

**An absent member.** The grace way asks no member, so an absence does not stop it. The sooner way waits for as long as one member neither answers nor
is retired. Nothing today names that member. Wanted: a figure giving the space, the member, since when, and the bytes waiting. 

**A claim nobody can end (read 2026-12-27).** All of the above frees only what has no claim. A claim is released by a clock, and an author not proven to be a
space's own, one listed by a space elsewhere, and every node id get clock zero. So on a node that releases by its own spaces, a claim under such an author is
never released there by the collector, and its object never goes, 30 days or not. That is safe and it is a leak. The cure is already chosen and not built on this
line: the claim names its space and the holder asks (`2026-12-21-collection-liveness.md`, "Chosen"; layout v20, step 6). This rule does not replace it, and the
fault is not closed until both are in. Test L6: an orphan claimed under an unproven author goes once its space has answered.

## Forced tests, each red first

Safety: S1 an old object put again just before the removal. S2 a commit reuses an old CONTROL node it finds here. S3 a peer's head names an old object
here before its claim comes, and that head lands (a) after the list, (b) between the mark and the check. S4 a claim comes after the mark: told not present, sent again.
S5 a claim added and released between two sweeps starts the wait again. S6 a renewal that fails makes the put fail. S7 a node switched off for longer than the grace
removes nothing before its spaces have arrived. S8 the same after a founding again and after a roster change. S9 a late write of a tombstoned key.
S10 one table of cases through both CONTROL ways: whatever a shared guard keeps in one, it keeps in the other.
Liveness: L1 a head moves during every build and before every removal, and what nobody touches still goes. L2 a restart part way loses no wait already served.
L3 a node alone still frees. L4 a member absent for ever: the grace way frees, the sooner way waits and names it. L5 the cost of a catch-up follows the change, not the store.

## What changes from `130444f82`

Goes: the in-memory earlier list and everything that compares two of them; the node-wide stop at the removal. Comes: late names, guard 6, use counted at a claim
and an ended hold, a renewal that can fail, the tombstone's compare at the erase, the absent member's figure. Stays: the pass that built a list may use it, and its
forced races as tests. "Two lists agree" stays true for each object: the matured sighting is the first list, the current one with its late names is the second.
That is a different mechanism from the one the maintainer was told of, so it goes back to them.

## Open

1. How guard 6 tells a node alone from one cut off, without breaking "a single node must never be unworkable just because it is alone".
   Proposed: a set of one opens at once; otherwise a space has arrived once one other member has answered; failing that, the grace is counted in time this node has been
   running, not by the calendar, and collection opens when it has run.
2. How many tries an object gets in one piece.
3. Whether an unreadable space may ever stop holding back the rest of the node. Proposed: no; name it to the operator.
