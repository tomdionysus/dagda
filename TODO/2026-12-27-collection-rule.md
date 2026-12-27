# The collection rule: what makes an object safe to remove

Status: AGREED, 2026-12-27: draft 2 (the changed parts, at the end) with the coordinator's conditions, ruled for by the maintainer ("Use the new design"; its three costs, "Accept, shown to operator"). It answers the
maintainer's "discuss with it before it writes something crap" on "Two lists agree". Everything under "Today" was read in the
code of feature/space-references (`075985042`); nothing here has been compiled, run or measured.

## Today, and what is wrong with it

1. **The guard "no head known since the build" is node-wide**, one stamp over every open space, asked at each removal. The window
   runs from the start of the build to each removal. What went before a trip stays gone; the rest of the pass is dropped. If a head
   moves between the build and the first removal of every pass, nothing is ever freed. **So the fault is still there in `075985042`,
   for a node whose commits come faster than its build.** No figure exists for a store of the forge's size
   (`maintenance.inventory.build_us` would give it).
2. **The second list mostly repeats a guard we had.** An object goes only when its sighting has matured: a complete list lacked it
   at least the grace ago, and no sweep since saw it named or claimed. That is an earlier list agreeing, per object, far older than
   the list before this one, and it is on disk. What `075985042` really changes is that the pass that built a list may use it.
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

## What changes from `075985042`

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

# Draft 2: the changed parts

2026-12-27, answering LDC's seven points and two follow-ups. Where it differs from draft 1, this stands. Text only; nothing built, compiled, run or measured.

## A. The invariant the rule rests on

**A head is accepted only when every object its changed keys name was renewed by this operation on every holder counted in its evidence, and the proposer holds and
claims each until the head stands.** Stricter than "not named by the parent": a key written again with the same object renews it too, because the parent may have been
replaced elsewhere meanwhile. The cost is the size of the change. A failed renewal is a failed put.

It is broken today in three places, each closed at its source:
1. A commit that finds a CONTROL node here holds and claims it, and does not renew it. It will renew on finding.
2. A loose object's failure to set its time is ignored and the put answers success. It will fail, and the holder is not counted.
3. A member that takes a head reads the tree nodes beyond its own and renews nothing. Before it answers, it will walk the difference and renew what it holds of it,
   DATA and CONTROL, and say what it lacks. That rides on the head's own message and answer: no added round trip.

**Where it cannot hold:** a commit made while cut off renews only on the holders it reaches, and only those are in its evidence. If the others replace the same key and stay apart
from it for longer than the grace, their copies may go. That is the case already ruled "Accept, and report 'named, and gone'"; the guard would not have saved it either.

## B. Evidence

Confirmed for a write: only an answered put counts, here or on a member, and a put of bytes already held renews them, except for fault 2 above. "Do you have it" is asked in two
places, both to choose where to claim; neither feeds a write's evidence. For a head, a member counts today when it can read the tree; under A, when it has also renewed.

## C. The mark decides

Mark a bounded batch; then ask claims and holds; then read the head sequence and catch the live set up to it, once; then remove what is not named, claimed or held and has served its grace.
No second look, no retry; open question 2 goes. What comes between the mark and the removal:

| What comes | What happens |
|---|---|
| a put | before the unlink it renews the age, which the removal asks under the object's lock, so the object stays; after it, the bytes are written afresh |
| a claim | told "not present"; the claimant sends the bytes |
| a head or merge of this node | claims first, is told "not present", and makes the attempt again |
| another node's head | under A this node either renewed the object for it (first row) or is not in its evidence. It may lose an uncounted copy, which repair sends again |
| a head whose parent is not here either | the same, one step back: this node was counted for the parent, and then D's claim is here, or it was not counted |
| a reader opening an older view | "gone, read again", as already ruled |

The catch-up failing takes the marks back and keeps the batch for the next piece; that is counted and shown. Heads that never stop cannot starve it, since each batch catches up to one fixed sequence.
Cost to watch: a claim that meets a mark sends bytes needlessly, so the batch stays small.

## D. What keeps X on B: the writer's claim comes with the put

**Is a claim whose author cannot be reached ever released? Today: yes, by any node whose sole accepted head's clock covers it, if the author is proven the space's own; otherwise never. No elapsed time releases one.**

Proposed, on claims that name their space (the maintainer's choice of 2026-12-21, step 6):
- A put that counts as evidence leaves a claim on each holder: the space, the author, and the author's **put number**. It travels in the put message and is written with the object: no round trip.
- It is not the commit's own sequence. A later commit of the same author may land first, and its clock would then release a put still waiting. So puts have their own counter, and each head
  carries for its author the lowest put number still open.
- The holder ends it only when: the naming head arrives here (the ordinary claim is written first, then this one goes); or an accepted head shows that number closed, learnt here or by asking the
  space; or the writer withdraws. A restarted writer closes everything before its restart, since its operations died with it.
- An author that never returns: its claims go once every remaining member has answered for the space or been retired, as already ruled. Until then it is a leak bounded by what it had in hand, shown to the operator.

In the case given, B keeps X for as long as it is cut off, and still after A's disk has died.

**Contract change, for LDC to rule on:** a put must say which space it is for, and gives back a hold that the host commits or drops. A put that names no space can be promised only the grace, and its evidence should say so.
The alternative is to refuse such a put. Recommended: allow it and say so.

Grace is always counted in this node's running time, kept on disk. A use seen after the first sighting starts it again.

## E. A space that cannot be read, or has not arrived

T works, and no stamp per named object is needed. **Today a named object's use is not stamped at a sweep;** only the first sighting of an unnamed one is on disk, and finding it named forgets the sighting. So:
- T of a space is the number of the last sweep that listed it completely. One small record per space per complete sweep, written after that sweep's forgotten sightings are on disk.
- Every sighting carries the number of the sweep that made it, in the width of today's time field. The running-time clock is read once per sweep and kept beside the number.
- **While S is unreadable, an object may go only if it was first sighted at or before T of S, and not used since.** It was unnamed by S at T; anything S has named since was renewed (A), which ends the sighting.

Attack: a crash between the forgotten sightings and T leaves T old, which only waits longer. A lost T means none, and nothing goes until a complete list. A space never listed here has no T, so it holds back everything on the
node until its first complete list or until the operator retires it: the one case left in which a space stops the node.

**Guard 6 becomes this same rule.** A space that has not `arrived` (section 5 of the design, a set of one included) is treated as unreadable. A returning node still frees what was garbage before it went, and nothing newer. Open questions 1 and 3 go.

## F. What starts again

| Event | T | Catch-up | Sightings, running time, claims | Sooner's member answers |
|---|---|---|---|---|
| restart | stands; used until the space has arrived | from a new list | stand | asked again |
| founded again | cleared for every space | from a new list | stand | asked again |
| roster change | stands | stands | stand | asked again of the new roster |
| a space opened | none for that space | that space joins at the next list | stand | asked again |
| stores lost | gone with the store | from a new list | gone with the store | asked again |

One test each.

## G. The two reads, and the operator's figures

**Tombstones.** The collector hands a host the id, stamp and token, and neither compares nor asks the host to. Only the host knows the present value, but the call can make forgetting impossible: the host is asked to visit one
retirement, and inside its own transaction hands the collector the stamp and token it holds now. The collector answers with a leave to erase, or not. The leave cannot be made by a host, and the call's result needs it. A host can
still lie; it cannot forget. The race is forced against the test provider.

**A claim with no provable author** is never released by the collector on a node that releases by its own spaces: read, and as draft 1 says. L6 stands.

Figures: each space and member that has not answered, since when, and the bytes waiting; each space unreadable or not arrived, its T, and the bytes held back by it; claims of puts still open, by author and age; catch-ups that failed.

## Order of landing

1. The renewals (A). They only keep more. 2. Claims that name their space, the holder's question, and the put's claim (D): layout v20, one way. 3. Then the rule itself (C, E, F).
4. The two-list compare and the node-wide stop go in the same change as 3, never before it. **The store shrinks as it should only when 2 and 3 are both in**: 2 alone leaves the starvation, 3 alone leaves claims nobody can end.
All in the one release.

## Tests added, each red first

A1 a commit reusing a CONTROL node renews it. A2 a member counted for a head has renewed what it holds of it. A3 a key written again with the same object renews it. B1 a holder whose renewal failed is not in the evidence.
C1 to C5 the first five rows of C's table, forced between the mark and the removal. C6 a failed catch-up keeps the batch. D1 LDC's case: B cut off past the grace, A's disk gone, X still on B. D2 a later commit landing first does not release an open put.
D3 a restarted writer's open puts close. D4 an author gone for ever: kept, shown, then freed once the rest have answered. E1 an unreadable space: older garbage goes, newer waits. E2 what S named after T stays. E3 a crash before T is written.
E4 a returning node not yet arrived. F1 to F5 the table. G1 a late write inside the visit.

# Draft 2 accepted by the coordinator, with conditions (2026-12-27, about 00:33Z)

The maintainer has ruled for it; it is being written in the landing order.

1. A put that names no space is refused by name. A host that wants scratch bytes asks with a named field, `grace_only`,
   and the evidence echoes it. Goes in the header's next revision and on the changed-calls list.
   Reason: contract 10 breaks every host already, and a quiet promise of the grace alone is a data loss waiting for a
   host that forgot a field.
2. A space founded on this node does not hold the whole node: its T is the sweep number at its founding, since what it
   names is put or renewed after that. Only a space joined from elsewhere, with no complete list here yet, waits.
   Checked against A: it holds, with one exception. A space founded **over an existing store** (step 11) names objects
   put before its founding, so it is treated as one joined from elsewhere until its first complete list here.
   Tests, red first: a host opening a space for each repository does not stall collection; a space founded over an old
   store keeps an old object it names, before its first complete list.
3. A measured figure joins the gate, beside L5: a push of the forge's largest repository, the renewals' time and the
   bytes written, for A3 and for the member that takes the head.
4. Every draft 1 test (S1 to S10, L1 to L6) stays beside draft 2's, each red first. Any that a draft 2 test replaces is
   named with its replacement; none is dropped silently.
5. The landing order and one release are accepted; layout v20 is one way, as already chosen.

## Found while reading for stage 1 (2026-12-27)

B says a put of bytes already held renews them, except where setting a loose object's time fails. **There is a second exception:** `LocalStore::put_sealed` of an object already held answers
true and renews nothing. It is closed the same way, with its own test, red first: B2, a sealed copy put again renews the one held, and is not confirmed when it cannot.

## Stage 1, as designed (2026-12-27)

Three commits: the seam with behaviour unchanged (the red tests need it to compile), the red tests, the code.

**Seam.** `LocalStoreFiles` gains `set_time(path, time)`, false if it cannot; implemented by `PosixLocalStoreFiles` and by the tests' `InterposedLocalStoreFiles` (test/fixtures/store.h), which can
make it refuse. `LocalStore` uses it in its three places (`put_loose_locked`, the loose re-put in `put_impl`, `touch`). `LocalStore::touch` answers whether the object is here; only tests call it today.

**B1, B2.** A time that cannot be set throws, as a failed packed touch does: false already means "no room", and the pool then takes the backend out of use and tries the next. A new loose file whose time
cannot be set is removed before the throw: the control store is a `LocalStore` with no pool over it, and a file left behind is in no account. `put_sealed` of a held object renews it, packed or
loose. `touch` answers false for an object not here and throws where it cannot renew.

**A1.** `ControlTreeNodeStore::put` asks `touch` in place of `has`: a node found is renewed, one gone is written.

**A loose renewal is not durable:** no barrier covers a file's time (a packed one has it), so a power loss just after may lose it. Stage 2's put claim, durable in the ledger, covers it.

**A2, as read; the code is not designed yet.** The handler of `accept_commit` (heads/spaces.cpp) already walks before it answers: `Space::hold_introduced` (against the head's parent) and
`Space::hold_beyond_own` (against this node's own head) fetch each tree node missing, and answer no when one cannot be had. `Replica` is not the place. What is missing: neither renews a node
it finds here, neither looks at the DATA and CONTROL objects the values name, and `hold_beyond_own` returns early for a head already in this node's history. The renewal goes after both
and before `Space::accept`, over the same difference, so it adds no round trip.

**A3, as read.** `Space::claim` gets what the mutation introduced (`Introduced::data` and `control`) and the changed nodes, and claims them here through `ClaimBarrier::retain_data_here` and
`retain_control_here`. Still to read: whether a key written again with the same object is in `Introduced` (`brought`, `carried`), and what the barrier does with a claim it holds already.
A mutation that changes nothing answers `unchanged` before `claim`, so it renews nothing today: A3's test covers it.

**As written (2026-12-27, not compiled).** B1, B2 and A1: `LocalStore::renew_locked` is the one way an object that is here is made young,
used by `put` (packed), `put_sealed` and `touch`; a loose `put` sets the time through the same `set_loose_time`. A failure throws, so the pool takes the
backend offline and asks the next. Decided while writing: a cache (an ephemeral store) keeps what it is given though its time cannot be set, since its
ages only order what it drops. A loose object's renewal is not made durable by itself; stage 2's put claim, durable in the ledger, covers a power loss.

## A2 and A3, as designed (2026-12-27; written in `81ae67a6`)

**One batched renewal.** `LocalStore::renew(ids)` runs `renew_locked` on each object that is here and waits once, for the highest generation; `StoragePool::renew(ids)`
answers, sorted, those no online backend made young, and takes a backend that throws offline as every put does. `touch` stays for one object. Not one wait an object: a commit may name thousands.

**A3.** A key written again with the same object is already in `Introduced::data` and `brought` (register_map.cpp, `RegisterMutation::introduced`), so nothing changes in the mutation.
- CONTROL is renewed already: `DistributedStore::retain_control` puts each object again here before it claims it.
- DATA is not: `retain_data_here` and the member's `retain_objects` handler ask only `has`. Both renew instead, inside the claim stripe, a marked object counting as not here.
  One that is here and cannot be renewed is "not here" (`elsewhere`, or `not_present`), so it is sought or sent again.
- A mutation answering `unchanged` never reaches `claim`: only for a payload that leaves its clock out. It renews what the mutation names and claims nothing, for the standing head's claims hold it;
  a CONTROL renewal that fails fails the commit (`b97c188a`, `a8ecb9b9`).

**A2.** After `hold_introduced` and `hold_beyond_own`, before `Space::accept`, over the same two differences:
- New `TreeShape::changed_references(before, after, store, out, pause)`: DATA and named CONTROL of the records that differ, compared by key and bytes as `first_unsaid` does, child sequences and
  spills of such a record walked whole. `collect_changes` alone is not enough: it passes over a child sequence both sides name, which a key written again with the same value has.
  An old side that cannot be read counts as empty: too much is renewed, never too little.
- New `ClaimBarrier::renew_here(data, control)`: renews what is here, answers what is not. Nothing is claimed; the claims follow as now.
- A tree node that is not here after the renewal: the answer is no, as today. A failed renewal: no. DATA or CONTROL a value names that is not here does not make the answer no (placement may not
  want it here): the claim that follows is told `not_present` and the bytes are sent. So "say what it lacks" needs no new field on the head's answer. To tell LDC.
- A head already in this node's history was renewed when it was taken. A node at generation 1 walks only the last commit's difference; collection waits there for its spaces to arrive (guard 6).
- `exchange.cpp` also calls `hold_beyond_own`, where a node takes a head it read of: to read, and to renew there too if it then counts as a holder.

**Tests, red first.** Store: a batch renews each object, waits once, names the absent and the unrenewable. Tree: `changed_references` over an inline value, a child sequence both sides name, a spill, an
unreadable old side. Store claims: `retain_data_here` and the member's handler make the object young, and say not here when they cannot. Heads (`AuthorAlone`, heads_messages_test.cpp): b's
yes to an offered head finds its tree nodes, DATA and CONTROL young; b answers no when its clock of files refuses.

**Settled on reading the code (2026-12-27).**
- `TreeShape::changes(before, after, store, pause)` answers `TreeChanges{nodes, data, control}`: `nodes` is what `collect_changes` gives and the child sequences and spills of every record that
  differs, `data` and `control` what those records name. Old records come from `diff_nodes`' removed leaves, kept as key and hash; when that walk cannot read an old node, every record of the
  changed leaves counts as differing. The spine only is read on the old side: no superseded child sequence is fetched for it.
- The renewal is inside `Space::hold_introduced` and `hold_beyond_own`, through `ClaimBarrier::renew_control_here(ids)` and `renew_data_here(ids)`, each answering what is not here. So the pull in
  `exchange.cpp` renews too, with no change there.
- A tree node not here after the renewal, or a CONTROL renewal that throws, refuses the head. A DATA renewal that fails takes its backend offline, so its objects are no longer here: the same as
  not placed here, and the claim that follows is told `not_present`. (This corrects "a failed renewal: no" for DATA.)
- When this node's own head is the offered head's parent both differences are one: `hold_beyond_own(..., introduced_held = true)` then renews nothing a second time. Only the accept handler passes it.
- `StoragePool::renew` asks each backend once, for all it holds of the batch, so a batch waits once on each disk; one that throws is taken offline and its share is asked of the next.
- `renew` waits for the touch records to be durable before it answers, as a put does; `touch` still does not wait.

## Stage 2, before its design (2026-12-27, reading only; nothing decided)

The format agreed on 2026-12-21 (`2026-12-21-collection-liveness.md`, "Stage 2, the contract and the formats") was an addition to layout v19. Later rulings change
it, and the design has to join the two:

- **Layout v20, one way, every node together.** So the parts of the older text that served a mixed cluster (the fallback to the old wire types, the old forms) are
  likely not needed. Claims already on disk still need their rule: "only where every standing head's clock covers the claim, under an author proven to be that
  space's own; else 30 days".
- **The space is named by the put's hold** (`heads::OperationHold`), not by an id beside it.
- **The put number of D is new.** The older claim is keyed by space and author with the commit's sequence; D's is a separate number, because a later commit may land
  first. The head carries, for its author, the lowest put number still open.
- **Journal operation 4 is taken** by `put_again` (`ledger/retention.cpp`), so "4 add with space, 5 release with space" become 5 and 6. A frame of an unknown
  operation is refused by name.
- As the ledger stands: a record holds `adds` and `removed` by node and `put_again_ms`, within `ObjectTrie::value_max`; a release removes only what the clock
  dominates; `ledger::Holds` is this node's memory only, a count for each id.
- `feature/claim-spaces` holds one red test and no code: `NodeMaintenance.AReferenceACommitEndsLeavesAHolderWithoutTheSpace`. It joins stage 2's red tests.

## Stage 2, as designed (2026-12-27, from reading the code; nothing built)

**1. The space in every claim.** A claim is keyed by (space, author) with a sequence, the space being `space_id(domain, name)`. In the ledger a record is a list of (space, today's
state); a release names one space and touches only that space's entries, and only what its clock covers. The zero space is a claim with no space: one already on disk, or an owner's that has
none. It keeps the ruled test: every standing head's clock covers it, under an author proven that space's own; else 30 days. For a claim that names its space no author need be proven, so the
abstentions of `RegisterReachability` (`listed_elsewhere`, `prove`, `ask_authors`) then serve zero-space claims only. The space also goes into `ElsewhereClaim`, a CONTROL debt's dot, the
retain and remove messages, the claims reply and `RemovedObject`. Layout v20; an older reader refuses by name; no mixed cluster, so no fallback on the wire.

**2. The put's claim, and a field of its own for the numbers.** (Revised the same day: the first form carried the number as a second entry of the head's clock. The coordinator refused it: it
halved the writers a clock can list, gave one structure two meanings and put a duty on every host. Nothing found needs it.) A put's claim is (space, author, put number), kept apart from the commits' claims of the
same author: a ledger state holds both kinds, and a release carries both marks, the clock for commits and the closed puts for puts.
- **One number for each hold, not for each put** (accepted by the coordinator). A hold is one operation's and serves every put of its commit; it takes its number at its first put. A hold that only reads takes none.
- **`closed_puts` is a field of Dagda's own record**, beside the generation and the previous hash, not of the owner's head: author to the highest number at or below which every one is closed. The record's hash covers it. An
  empty field is hashed as today, so a record written before it keeps its hash. It also goes in a history entry: whole beside a whole body, and beside a delta
  only the entries raised over the primary parent, or every commit of a space with many writers would write the whole map again. Records are built in replica, exchange (merges), space and offline_restamp; each carries it.
  **Beside a delta an author at sequence 0 is one the parent had and this record has not** (R17 drops a finished author): without it a peer would rebuild the parent's entry and the hash would not hold. 0 is refused everywhere else.
  The replica's journal frames (`journal_prepare_full`, `journal_prepare_delta`, `journal_seed_full`) do not change: no live code writes one, they are only read from a store left by an older version, whose records had no such field.
- **Dagda writes it, no owner does.** A commit's is its parent's with the author's own raised; a merge's is the greater value of each author over all it joins. `advance_clock`, `HeadFields`, the owner's codec, delta and merge do
  not change, so nothing goes on the changed-calls list for it.
- **Bound:** only an author the head's clock lists has an entry, so it is never larger than the clock and takes none of its 65,536. R17 drops both in one record.
- **When a number closes.** A commit handed the hold itself closes it in its own head. Handed a share, the number stays open until the last share goes: a later commit may still name what was
  put. A hold dropped with no commit, or whose commit answered `unchanged`, closes in this node's memory; the author's next head says so, and until then the author's own answer to a holder does. That
  answer reads the frontier **before** the head, so a number closed by a commit is never told without the commit.

**3. Why the holder loses nothing.** It releases a put's claim only when `closed_puts` covers it **and** the same head does not name the object. The head that names X and the head that closes X's number are
the same commit, or the naming one is its ancestor. So a holder that learns the number is closed also learns whether X is named, and by a head that has replaced X only if X was replaced.
D's "ordinary claim first, then the put's goes" then needs no step of its own: a put claim on a named object simply stays until the object is not named.

**4. Numbers are never used twice.** They are reserved in the author's file in blocks, so one durable write serves many holds; a restart begins past the reserved block and closes all below it.
A new number is above what the standing head's `closed_puts` shows for the author. What shows a restored store (the broken-chain mark, a head past what this file reserved, a head that closed the author for ever) is asked before a number is given; a head lacking an accepted mutation is left to the next mutation, for the file alone keeps the numbers apart. An author left has its puts closed for ever, by the
greatest number, once its last hold here has ended. A holder whose own head already covers the number of a put refuses the put by name, and the writer leaves the author and puts again. What is left: a restored
store, cut off, putting to a holder that has not seen its earlier life. Those copies have the grace, being young, and the writer leaves the author when it meets the head.

**5. An author that never returns.** Every member of the space answers with its own authors (the question exists: `peer_authors`). Once every remaining member has answered and none owns the author, or
the rest are retired, its claims go. Nothing about the node is kept in the claim. A member that has not answered holds it back and is shown, with since when and how many bytes.

**6. Written with the object.** The put message carries the space, the author and the number, counted in `object_overhead`. The holder writes the claim under the object's claim guard before it
answers, and counts as evidence only if both stand. For a deferred put the claim is durable by the same barrier as the bytes. A claim whose object then failed is harmless: it ends as any other. An
owed copy sent while the hold is open carries it. `grace_only` carries none.

**7. The ordinary claims of a commit stay**, by the mutation's dot, for objects the head names that no put of this commit brought.

Cost, to be stated in the docs: up to 24 bytes in the record for each author that has put objects. One long hold keeps later numbers of its author open: more is kept, never less, and it is shown.

**The ledger's form (2026-12-27, from reading `ledger/retention.cpp` and `ledger/object_trie.h`; replaces point 1's "a record is a list of (space, today's state)").** A trie value is at most 16 KiB
(`ObjectTrie::value_max`). A record of every space naming one object would fill at about 200 spaces, and the next space's commit would fail: forks of one repository, or an object all of them hold, reach that. So a
claim that names its space is a record of its own, one for each (object, space, kind, author), in a trie of its own for each class (`retention/ledger-data-named`, `retention/ledger-control-named`):
- key: the first 16 bytes of the object's id, then 8 of sha256(space), then 8 of sha256(kind, author). An object's claims are next to each other, so "is it claimed" reads its prefix and a walk in id order meets
  every space's; one space's are next to each other within them, so a release reads that space's records alone, however many other spaces name the object.
- value: the rest of the id, the space, the kind (commit or put), the author, the highest claim standing (0 for none), the highest release seen. Two claims whose keys are equal share a value as a list, so no collision loses one.
- today's tries stay as they are and hold the claims of the zero space: an older ledger needs no conversion. Nothing in a named claim has a bound on spaces or authors; the old records keep theirs (682 origins).
- journal operations 5 (claim: class, space, kind, author, sequence, ids) and 6 (release: class, space, the commit clock, the closed puts, ids). Prune and put again keep theirs and cover both tries.
- `ClaimStore` gains `retain_named` (many claims under one sync; answers the ids refused because their number was already released), `release_named` (ids, one space's two marks) and `named_claims` (one object's).
  `retained`, `next_retained`, `retained_ids`, `claim_objects` and `prune_unclaimed` see both. `put_again` also records for an object that only named claims know.
- the `ledger` marker file says "2" once the named tries exist; a store so marked whose named directory is missing is refused, never read as having no claims. The state layout's v20 marker, which refuses the older
  reader, lands in the same release as the first writer of a named claim.
- the release walk over the named claims comes with the rule: it needs each space's own live set, not one for all.
- **Settled:** the space id's width comes from its type; v20's 48-byte ids change the constants, not the form.
- **Replay.** Each record is a state machine of its own, and replay must never read another record to decide: the tries are saved one after the other, so after a crash one may be newer than the log and another older.
  So the journal's prune frame names only objects that were unclaimed in both tries when it was written, and replay forgets each unclaimed record by itself. A prune that asked again whether the whole object is
  unclaimed would keep a release's memory that the first run had dropped, then refuse the claim made after it: a lost claim. Forced case: `ReplayOverASavedTrieLosesNoClaim`.
- A release's frames carry only the marks of authors it took or raised, in parts, so neither the space's authors nor the 4 MiB frame bound a release.
- Owed with R17 (step 6): what is remembered of an ended space's or a dropped author's claims goes with it, not only when the object is pruned.

**The wire slice (2026-12-27, from reading `store/messages.*`, `storage_server.cpp`, `distributed_store.cpp`, `object_lock.h` and `ledger/sealed_journal.h`; nothing built).**
- **Message.** The put's trailer gains a third part after the principal and the classes: a mark of its own (0xfe, no principal's kind), then the space, the author and the number; a zero in any is a `DecodeError`.
  It is counted in `object_overhead`. `WriteOptions` carries it as an optional named claim of kind put; the operation's hold fills it from `number()`. A put with none says nothing and its bytes are as today.
- **Claim first, then the bytes.** Under the object's claim guard the holder writes the claim, lets the guard go, then stores. No guard is held across the DATA device, as today. Once the claim stands no delete can
  pass its check; bytes first would leave a gap in which one could. If a delete already has the id marked, the claim waits for the mark to go (`ClaimLocks` gains that wait, bounded by the call's own
  end; past it the answer is busy, never a success), or the unlink could take the new bytes after the put was answered. This node's own copy takes the same path as a peer's: one function, two callers.
- **Refused by number.** `retain_named` answers the ids whose number was already released: the holder stores nothing and refuses by name (`put_closed`), and the evidence shows it as refused. The writer's half (leave the
  author, put again) is the hold's.
- **Deferred puts.** The claim is appended unsynced, and the barrier's two callers (the holder's handler, and the writer for its own copy) call `sync_claims()` before they wait for the bytes: one state-device sync a barrier and not one an extent. Another caller's flush can cover the bytes first, so the "covered" hint in a
  put's reply is given under a claim only when no claim is unsynced; without the hint the writer sends its barrier. (Changed 27 December from a sync inside the pool's flush: the reasons are in the plan's Decisions.)
- **A claims sync that fails** drops the unsynced frames from the log while the tries in memory still hold them, and a claim already held is not written again. So the store then owes a checkpoint: until one is saved, the
  sync throws and that barrier is refused by name. No DATA disk goes offline for it.
- **After a holder's restart** the bytes can be on disk and the claim not. The barrier's probe therefore carries the claim, and an object counts as present only once the claim is made again, durably, under the guard.
  Decided 27 December (written, `ee6a1210` red, `e31a24d6` the code; not compiled): a probe carries one claim for all its ids, after them, as the CONTROL question does (`BarrierRequest::claim`), and with none its bytes are as today. The writer keeps the claim in the ticket's record
  (`TicketRecord::claim`, from `WriteOptions::claim`) and splits a place's records by claim, then by `max_barrier_probe`. The holder claims the whole batch durably before it looks for the bytes; if that is short of `stands` it claims each id alone,
  and an id closed or being deleted is not counted as present, so the writer puts it again and is told `put_closed` by name. A claims' journal that fails is `barrier_failed`, asked again. The writer's own copy needs nothing: its claims were synced
  just before, in the same process. A member that comes back is sent the object by `catch_up`, which passes the record's claim too. A ticket written under a claim is settled only by a copy put under that claim: one that reached the member through repair or prompt replication, with no claim, would be free to go there, so `note_acknowledged` passes such a ticket over. Until owed copies carry the claim, a claimed ticket whose catch-up fails stays pending until the member next returns. Red cases: the message's round trip and refusals; the claim lost with the restart is made again; a closed number is
  not present; a caught-up member holds the claim. The lost claim is made by stopping the peer and removing its unsynced claims' journal, as a crash leaves it.
- **Tests, red first:** the trailer's round trip in every combination and its refusals; the overhead bound holds with the longest of everything; a put's claim stands on every holder counted as evidence, this node's own included;
  a put under a closed number is refused by name and stores nothing; a put meeting a delete in progress keeps its bytes, and past its end is busy; a deferred put's claim is durable once its barrier answered, for a loose
  object already here and durable too; no covered hint while a claim is unsynced; a failed claims sync fails the barrier by name until a checkpoint is saved, and takes no DATA disk offline; the same for frames another call's failed append dropped; a barrier's probe after a restart makes the claim again, or does not count the object; a put with no hold writes no claim.

**Owed copies under a claim (2026-12-27, from reading `ledger/owed_copies.*` and the store's drain; the record's half written, `63a93135`).**
- **The debt.** A DATA debt is an object and, where its put had one, the put's claim (space, author, number); an object can have a plain debt and one for each claim, each paid by itself. A claimed debt has two frame ops of its own (5 owe, 6 paid, with the class, so an offer's debt uses them too)
  beside the plain ones, which stay as they are, so an existing journal reads as plain debts. A CONTROL offer's debt carries the claim the same way, in its key. An older reader refuses the new ops, as v20 already is one way.
- **Settling.** Each member of the set is first asked under the claim (the barrier's probe; the CONTROL question for an offer), which claims before it looks, so a member that has the bytes already is given the claim and no bytes. One that lacks them is sent them
  under the claim. Only then is the ticket told (`note_acknowledged` with the claim). A member that does not answer is sent nothing and stays owed, as today.
- **A number closed at the member** (`put_closed`): the member's head already covers that put. If a commit named the object, the commit's claim keeps it and the copy is still wanted; if none did, a copy goes with the grace. So the debt is
  rewritten without its claim, the plain one recorded before the claimed one is paid, and the ticket's replica is refused by name. The same is done when this node's own claim for that number has been released, so a member that
  stays away does not gather a debt for every put that has ended.
- **Tests, red first:** claimed and plain debts of one object are kept, paid and replayed apart, through a compaction; a journal of plain frames reads as before; a member back after the write holds the claim before the debt is paid; one that has the bytes already gets the claim and
  no bytes; a closed number turns the debt plain and the copy still goes; a debt whose number this node has released turns plain while the member is away; a CONTROL offer's debt makes the claim on the member's return; a ticket whose catch-up failed is settled by the drain.

**The store's half, settled 18:58Z, written `07d4f767`, not yet run.** `settle_owed` takes the debt. Under a claim a peer is asked by the barrier's probe with the zero epoch
(nobody's process; the server logs that one at debug, not info), and one that answers it holds the object settles the tickets of that claim too. `put_on` and
`offer_control_on` say `put_closed` apart from a failure. A number closed at a member, or released here, ends the claimed debt: the plain one is recorded first, then the
claimed one paid, and the plain one settled in the same pass. A ticket whose catch-up or drain meets `put_closed` has that replica refused by name. An offer that a peer
answered `put_closed` owes its copies plainly; one closed here offers nothing and owes nothing. In the CONTROL drain the claimed groups go before the plain one.
Cases, writer restarted where a ticket would hide the drain: a member back holds the claim before the debt is paid; one with the bytes gets the claim and no bytes; a ticket
whose catch-up failed is settled by the drain; a closed number refuses the ticket by name and the plain copy still goes; a CONTROL offer's debt claims on the member's
return; a number released here while the member was away makes no claim there. These six are red before the code (`6bfd0323`), the last because a ticket's catch-up makes that
claim today: so catch-up, too, asks whether the number was released here, and refuses the ticket's replica by name. The seventh, a CONTROL debt whose number closed at the
member is still paid, passes before the code, since today's drain is plain, and takes its red from a tree with the check left out.
Decided while writing it: a number closed at one member does not end the pass, the other members are still given the claim before the debt turns plain; an offer that any peer answered `put_closed` owes all its copies plainly;
a replica whose barrier is still to be asked for is not refused by a closed number, since its claim was made; a member's probe answers "lacks" for a closed number, and the put that follows is what names it closed.

**The hold fills the claim (designed 19:20Z; written `1955f3f8` red, `772f2f98` code, not yet run).**
- `OperationHold::claim()` gives the whole `contract::PutClaim`: the space of its view, and `number()`. The store keeps taking the claim alone (`WriteOptions::claim`, `offer_control`'s last argument) and knows nothing of holds: the context is where the two meet.
- `context.h` gains forms that take the writer's hold: `Objects::write` (both), `Control::put`, `Control::offer` (all but the deprecated one). Each adds the ids to the hold first, then takes the claim, then puts. The forms without a hold stay as they are at version 9 and are refused
  `no_space_named` at version 10, where `ClassedWrite::hold` and `grace_only` say the same two things (`context_v10.h`, fifth revision). A caller that gives a hold and a claim of its own is refused with `std::invalid_argument`.
- An id `add` returns was marked by a delete already: it is put without asking whether it is here. `Control::put` makes this node's own claim before the bytes, durably, as `offer_control` does for a peer's.
- A number that cannot be given (`open_put` throws: the state device, or a restored store) puts nothing: the write's evidence says why, and nothing is sent.
- Settled 19:24Z, from the code:
  - The forms take the hold by reference and keep no share: a finished call's callback that still had one would make `use_count()` 2, and the commit would not close the number. The caller keeps its hold until the put has answered.
  - `OperationHold::add` becomes thread-safe (its set has no lock today), since one hold serves every put of a commit and a host puts several at once. Lock order: the hold's, then a claim stripe, then the `Holds` mutex.
  - `SpaceView` has no space id: `Context::Heads::hold` hands its `space` to `OperationHold` at construction.
  - The hold and the number are taken on the caller's thread, before an asynchronous form returns: the object is held from then. The form's end is fixed first, and what that took comes off the deadline. This adds a wait on the state device to the call itself, and the header says so.
  - `WriteEvidence` has no reason of its own: a number that cannot be given shows as this node's replica, `refused`, with the reason, the write `lost` and settled.
  - `Control::put` under a hold takes a deadline (it may wait for a delete) and answers held, or why not, with `put_closed` apart: a bare boolean cannot say to put again under a new hold. It still records the put again.
- Settled while writing it (19:35Z): `ControlOffer` gains `why` (it had no place for a number that could not be given), and the store's asynchronous `offer_control` takes the claim. `Control::put` under a hold answers `ControlPut` (held, put_closed, why). A deadline used up
  by taking the number sends nothing and says so. `ContextAfterStop.APutUnderAHoldIsRefusedByName` passes before the code too, the seam having the forms' refusal already: it has no red. Two cases listed below, the holders releasing after the commit or after a hold dropped with no commit, need
  a holder to act on `closed_puts`: they are cases of the next slice, the holder's question.
- Tests, red first: a write under a hold stands claimed on every holder counted, this node included; two puts of one hold have one number, two holds have two; a CONTROL put and its offer likewise; the commit given the hold closes the number and the holders release; a hold dropped with no commit
  releases too; no number, no bytes anywhere; a form without a hold claims nothing, as today; after stop each form answers by name.

**The holder's question (designed 19:39Z, from reading; nothing written; the next slice of stage 2).** What it gives is one space's `SpaceMark::closed_puts`, as this holder may use it.
- **No new message.** `authors_reply` grows: after today's form come the closed numbers as a clock of their own (no entry where none is closed, `PutNumbers::every` for an author left), then every head the node has accepted, as identities (settled 19:50Z). The closed numbers are read first and the heads after, in the
  handler, so a number closed by a commit is never told without a head that has the commit. No mixed cluster, so no old form is read.
- **An answer counts only when every head in it is a usable head here or an ancestor of one.** Being in the history is not enough (corrected 19:42Z): a commit is stored before it is accepted, and what a stored one names is not in the live set. Until then the holder keeps the claims and asks again: the head that names the object may be the one it lacks.
- **Over several usable heads the greatest number counts, not the least.** The commit that closed a number is that head or an ancestor of it, and what any usable head names is live, so one head that covers the number is enough. (For commits' claims a space with several heads abstains, as now.)
- **When it asks:** only while this node holds a put's claim for the space that no usable head's `closed_puts` covers. The trigger is the claims held here, not the head's clock: an author that put and never committed is in no clock. The answers are kept in memory, by author, and asked for again after a restart.
- **Settled 19:50Z, from reading the code:**
  - `message::AuthorsReply{Replica::OwnAuthors authors; HeadClock closed_puts; std::vector<HeadIdentity> heads}`: a count of heads, then each. A clock apart, not a number beside each author, so a past author or the node's own id needs no lining up.
  - It lists **every accepted head, those set aside included**: one set aside may name the object and may come back. A holder that has not got it, or has it set aside, waits; that is safe, and it is asked again.
  - This node's own numbers are judged by the same rule: its closed numbers read, then its accepted heads, all of which must be usable here. So the mark gives nothing from a node's answer or its own memory while an accepted head here is set aside. **For stage 3:** the numbers in the heads themselves must be held back then too, since a set-aside head's names are not in the live set; see how `Space::kept()` treats this for commits' claims.
  - `Exchange::peer_authors` returns the whole answers and `RegisterReachability::ask_authors` takes their `authors`. `HeadClock Exchange::closed_puts(wanted, FrameType, pause)`: the heads first, then this node's own, then what was learnt, then the peers. What was learnt of an author no longer wanted is dropped, so it cannot grow. An answer that does not count is not kept: it is asked for again next time.
  - The answer is built by an operation of `Exchange` that enters a stage between its two reads, so the forced case uses the `ExchangeOptions::stage` hook that is there already.
- **Settled 19:55Z (replaces "for stage 3" just above):** `Exchange::closed_puts` itself gives nothing while any accepted head here is not usable (set aside, or unreadable), whatever the source of the number, so the walk needs no check of its own. In order: this node's own closed numbers; then its usable heads and its accepted certificates, compared by hash; then the greatest number over the heads, its own and what was learnt; then the peers, only for what is still uncovered, after which the heads are read again to judge each answer.
  - An answer that names no head at all does not count. A head of an answer that lies behind the point where this node's history was cut is not known here, so that answer waits until the peer has moved on.
  - Calls and names: `message::encode_authors(AuthorsReply)` / `decode_authors`; `Exchange::authors_answer()` builds the reply (stage name `authors-closed-read` between its two reads) and the handler in `spaces.cpp` calls it; the heads come from `Exchange::certificates()`.
  - Files the slice touches: `heads/messages.{h,cpp}`, `heads/exchange.{h,cpp}`, `heads/spaces.cpp` (handler), `heads/register_reachability.cpp` (`ask_authors`), `test/heads_messages_test.cpp` (byte-exact form and refusals), `fuzz/heads_fuzz.cpp` (`heads_authors` seeds), `test/node_declared_spaces_test.cpp` (the cluster cases, on its `Pair`).
- **Settled 20:00Z, written (`b8c8fe0c`):** a node that knows its heads were lost (`recovery_required`) tells no closed number, to a peer or to itself, until it has recovered. Its author's file outlives its heads file, so it could say a number is closed while the commit that closed it is not among its heads, and
  the heads it does name would be known everywhere. As `RegisterReachability` already calls such a space's inventory incomplete. Case: `NodeClosedPuts.ANodeThatLostItsHeadsSaysNothingIsClosed`.
- **For stage 3, a store put back whole from a copy:** it leaves its old author, whose every number it then calls closed, beside old heads that every peer knows; a commit of that author made after the copy may stand only on a third member. A holder could then end a claim whose object that commit names. The rule's own
  catch-up with every member before anything is removed is what keeps the object; a forced case for it goes with the rule.
- The author's own node uses its `PutNumbers` directly (`Replica::own_closed_puts`): it asks nobody for its own.
- **Shape (settled 19:42Z):** `Exchange` gives the mark: the caller says the highest number it holds a claim of, per author, and is told what of that is closed; peers are asked only while the heads, this node's own numbers and what was learnt leave some of it uncovered. What was learnt is the exchange's, in memory, under its own lock. The caller (stage 3's walk)
  reads the live set AFTER the mark, so a head that closed a number is always in what it reads.
- Checked in the code: a commit is accepted by its author's own replica before its hold ends and before any peer is offered it (`Space::commit`, `accept_locally`, then the peers' share is owed), so a commit whose fate its writer never learnt is still among the author's usable heads when the number shows closed.
- An author no answer owns stays for stage 3's "an author that never returns".
- **The two release cases split.** The walk that releases comes with the rule (above, "the release walk over the named claims"), so this slice proves the mark: after the commit given the hold, and after a hold dropped with no commit, the holder's mark covers the number, and `release_named` with it ends the claim. That the collector does it unasked is a case of
  the rule, D2 and D3 beside it.
- Tests, red first: the answer's numbers are never ahead of its heads (a commit forced between the two reads); an answer with a head not known here changes nothing, and counts once that head arrives; a hold dropped with no commit is covered by the answer alone; an open number never is; an author left answers every number closed; nothing is
  asked while the heads cover every claim held here; one of two heads that covers a number is enough, and the object the other names stays live; the wire form round trips and refuses a cut or trailing one.

**To settle with step 6:** a holder that still has claims of an author R17 dropped: no entry must not read as "never closed" for ever.
Its red test is named now, by the coordinator's order: `LedgerPutClaims.ADroppedAuthorsPutClaimsStillGo`.

**Tests, red first:** D1 to D4, L6, `NodeMaintenance.AReferenceACommitEndsLeavesAHolderWithoutTheSpace` (from `feature/claim-spaces`), and: two spaces naming one object, the end in one keeps it; a release for one
space leaves another's claim; a dropped hold's claim goes with no later commit; a shared hold stays open past its first commit; the author's answer is never ahead of its head; a number is
not given twice after a restart or a restored store; a commit and a merge carry every author's closed puts though the owner's codec knows nothing of them; a record without the field keeps its hash; a clock at its bound still takes a commit of a writer that puts; a deferred put's claim survives a crash after the barrier; an older ledger is read as zero space, and a v20 one is refused by the older reader.

## The state's marker (layout v20), found and decided 2026-12-27, about 20:05Z (written, `94a921e4` red, `30a00a01`; not yet compiled)

**The fault it closes, by reading.** A released Dagda looks only whether `retention/ledger` exists and never reads what it says (base `ledger/retention.cpp`, its open; ours since `2`). While a named claim's frame is in the
journal it refuses the unknown operation; after a checkpoint the claims are in the named tries alone, which it does not know, so it opens the state, reads those objects as claimed by nothing, and can free live ones. The marker "2"
therefore protects nothing from an older build. `<state>/storage-layout` does: every released Dagda compares it whole and refuses any other text.

**Decided (this session; told to the coordinator):**
- `<state>/storage-layout` says `dagda-state-layout-v20 <domain>`. A v19 state of the same domain is brought up at its open: the marker durably first, then the ledger. A stop between the two leaves v20 over a ledger of "1", which the ledger's own open finishes. A v19
  state of another domain is refused by name, unchanged. A fresh state is begun at v20.
- **Only the state's marker moves.** Objects, packs, backend markers and the sealing's associated data stay v19 (`SealingScheme::v19`, `layout_version`): nothing about them changes, and no object is rewritten.
- **"v20" was the name of two moves.** This one keeps it, as ruled for the claims. The SHA-384 cut of `2026-12-06-layout-v20.md` takes the number after it when it is built; hosts told "48-byte ids in v20" are told so then.
- `dagda-migrate` ends a move from v18 at the v20 marker, since it opens the ledger and so makes the named tries; its marker is written last, as now. `--reverse`, the manifest, `dagda-restamp` and `dagda-upgrade-check` accept v19 and v20 of the domain.
  `migrate/migrate.cpp` compares with `state_layout_marker` at about 744, 1086, 1270, 1296 and 1398, and `migrate/manifest.cpp` at 709: each is to be looked at.

**What it does to the revert.** The plan said a founded-over store can be put back until "the separate layout v20 move". The first commit under the new line writes named claims, so the marker cannot wait for the operator. The corrected revert
(`2026-12-26-cluster-design-dagda-half.md`) does not need it to: it puts back the metadata preserved whole at the act, the marker with it. What does end a revert is the first removal of an object the preserved heads name. So
**removal must be held from the act until the operator says the cluster is not going back**; that word is the separate move. Belongs to step 11; red case: an object replaced after the act is still there when the preserved metadata is put back.

**Tests, red first** (`store_state_layout_test.cpp` unless said):
1. a fresh state is marked v20, byte for byte (the present v19 byte test changes: the layout is the claim's, ruled 2026-12-21 and 2026-12-27);
2. a v19 state of the domain opens and is v20 after; of another domain it is refused and left as it was;
3. a marker that cannot be written leaves v19 and opens nothing;
4. the text a released Dagda expects is not what a state holds once a named claim is in it: a node opened over a v19 state, one claim, a checkpoint;
5. a stop between the marker and the ledger opens again whole (the ledger's own cases for "1", which reads no state marker);
   The node case stands without a checkpoint: the marker moves at the open, before any claim can be made.
6. a move from v18 ends at v20; `--reverse` from v20 without named claims reaches v18; with one it is refused as now.
