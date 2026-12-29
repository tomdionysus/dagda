# The collection rule, thought again (draft 3, a design note; no code until agreed)

Status: AGREED IN DIRECTION by the coordinator, 2026-12-27 (the shadow claim, release per space, removal by
claims alone); red tests first; its five conditions before any product code are at the end. Proposed 2026-12-27. Reopened by the maintainer ("The whole collection rule"). It replaces
part of "Stage 2, as designed" and the removal rule of draft 2 in `2026-12-27-collection-rule.md`.
The rulings stand: holders keep references; spaces say when they end; every member answered or was
retired; an absent member holds back only the sooner way; tests first, red before green.

The four conditions it must meet are in `ACTIVE.md` under Decisions: (1) old data opens unchanged and
nothing a head names is freed; (2) no build, older or newer, frees what a claim holds; (3) the store
shrinks in ordinary running, with no hold that waits on an operator; (4) going back is safe by
construction.

## What went wrong, and the one cause

Four problems of the last days have one cause: **a claim that names its space lives only in a second
place, which not every reader of claims looks at.**

1. An older build looks only in the first place, so it reads such a claim as no claim. The cover was a
   marker that makes it refuse, and a way back that rested on the operator. Both are rejected.
2. Inside the new build every reader had to be taught the second place. Five were missed (the unkept
   answer, the instant delete, the unreferenced listing, the claims reply, repair). More would be.
3. The removal rule asked "does any space name this" of all spaces together, so one unreadable space
   touched everything, and the rule grew a T per space, numbered sweeps, a catch-up, a node-wide stop.
4. State with no stated end: the released memory of ended spaces and dropped authors.

## The design

### 1. Every claim that names its space has a shadow in the ledger every release reads

The named ledgers of stage 2 stay: one record per (object, space, kind, author), exact, with no limit
per object. Beside them, **an object with at least one standing named claim also has one ordinary
claim in the old ledger, under one fixed origin no head's clock ever lists** (the shadow).

- Written shadow first, named claim second; released named claim first, and the shadow when the last
  named claim of the object goes. Both under the store's lock. A crash between leaves a shadow with
  no named claim, which keeps more than needed; the next pass, or the open, releases it.
- The named ledgers keep their own journal. The old ledger's journal and marker hold only what
  released builds wrote themselves: there is no marker "2", no bring-up, and the state's marker does
  not move for this.

What follows by construction:

- **"Is it claimed" is answered by the old ledger alone**, for every reader, old or new. A reader
  cannot miss the second place, because it does not need it. Only release and the operator's figures
  read the named ledgers. Problem 2 cannot recur.
- **An older build sees every claim** (condition 2, the second way allowed). Its release takes only
  an add that the head's clock dominates, and "one from an origin the clock has not seen, stays"
  (`dagda/ledger/retention.cpp:187`). No clock lists the shadow's origin, so it releases none: it
  keeps more than needed, never less. It needs no refusal and no tool.
- **Going back needs nothing** (condition 4): the older build opens the state as it is and ignores
  the named ledgers. Coming forward again, the new build finds them as it left them.

This is the coordinator's first direction. The second (marker at first open, a `--reverse` that
converts) is rejected: an older build is then safe only if the tool ran to its end on every node
first, which is safety by procedure.

**Weighed and rejected: one ledger only**, each named claim as an ordinary claim under an origin
derived from (space, kind, author). It needs no second place at all, but the code rules it out: an
object's record keeps one sequence per origin, the highest (`retention.cpp:164`), so two open puts by
one author on one object collapse into one; and a record is at most 16 KiB
(`dagda/ledger/object_trie.h:100`, about 680 origins), a hard limit an object shared by a few hundred
spaces and authors would reach. Raising either changes the format older builds read.

### 2. Old data

Claims written before 0.9.0 keep the rule the released builds apply, unchanged: released only by a
head's clock and against every space together. Nothing is converted; an older ledger opens as it is.
At a found-over, each space's first complete list here claims by name everything it names (below),
so from then on old objects are held twice, and either build's release of the old claim frees nothing.

### 3. Release and removal are two loops, and removal asks only the claims

**Release, per space.** For space S, at a head it pins: a named claim of S goes when no standing head
of S here names the object and the head has seen the claim (a commit's sequence in its clock; a put's
number closed). Commits after the pin make later claims, which this pass cannot take, so a commit
before every pass stops nothing (a known red until "two lists agree"; green since). A space that is unreadable or not arrived
releases nothing of its own and holds back nothing of any other space.

**Removal, per node.** An object goes when no claim on it stands here (one read of the old ledger),
no hold is on it, and it has waited: the grace, or for CONTROL the shorter wait once every member
present has answered that nothing there keeps it. Checked again under the object's lock at the
unlink. No live set is read at removal: so no catch-up, no failed catch-up, no node-wide stop, no
two-list compare.

That is safe while one thing holds on every node: **what a standing head here names, and this node
holds, is claimed here.** Four things keep it:

- a commit claims what its changed keys name on every holder counted, before its head stands
  (stage 1, proven);
- a head arriving that does not descend from the head S released against has its difference walked,
  and what it names that is held and unclaimed here is claimed under that head's own dot before the
  head stands here;
- while that walk is unfinished, removal skips the objects S once claimed here (their released
  records say which): S holds back exactly its own, since when and how many bytes shown to the
  operator;
- a space joined, or founded over an existing store, is not caught up until its first complete list
  here has claimed everything it names; until every space found at the found-over has done so once,
  unclaimed objects from before the act stay (the coordinator's condition 2). It ends by itself.

The release pass's list is also the audit: an object it finds named, held and unclaimed is claimed
there and then and counted as a fault the operator sees. It should never count.

So "T of a space", numbered sweeps and sightings stamped by sweep go. Per space there is one fact:
caught up or not, and since when. The sightings file keeps its form and its wall-clock times, so an
older build reads it as written.

#### What local state cannot say (28 December; agreed by the coordinator)

A node also holds DATA copies for spaces whose heads it does not have. One whose claim never got here
looks, from here, exactly like a stranded object. So "every space on this disk has done its list" is
not enough, and this node alone may never free such an object. The coordinator's rule: an object is
freed only when it is known to belong to no live space anywhere.

- **An object never claimed here goes only after every member has answered, for that object, that
  nothing there keeps it.** This is the question CONTROL has already (`UnkeptSurvey`,
  dagda/store/unkept.h), widened to DATA. No list of the domain is kept anywhere.
- **What a member answers.** Kept: a claim, a hold, a put within the grace, or a head of any space
  there names it. Cannot tell: a space on its disk is not open, not readable, or has not done its
  first complete list. Not kept: only when neither holds.
- **What leaves it standing:** a member away, silent or that cannot tell, or one that came
  meanwhile. Only an answer or a retirement ends that (the maintainer, 21 December). It holds back
  collection only.
- **Shown to the operator:** unclaimed bytes held, since when the oldest has been, the members waited
  for, and how many debts of the first complete lists (below) are still undelivered.
- **A member with no space on its disk and no owner** answers "cannot tell" today (unkept.cpp:31), so
  one storage-only member would stop this for ever. It must answer from its claims, holds and puts,
  and say that it has no space.
- **An object whose claims here were all let go** has the same gap on old data: another space, not on
  this disk, may name it while its claim never got here. So the first complete list of a space also
  claims what it names on the other holders, as a durable debt. Until every member has said that its
  lists are done and those claims delivered, every unclaimed object is asked about. After that, one
  whose claims were let go goes by claims alone, and one never claimed here is still asked about.
- **Between the answers and the free (the coordinator's condition):** an answer is a snapshot. So the
  node decides again under the object's own lock, at the moment it frees, and frees only when all of
  these hold; otherwise the round is void and the object is asked about again:
  1. No claim, hold or put naming the object has reached this node since the round began, one that
     came and ended meanwhile included.
  2. Every answer is younger than the grace, its age counted from when this node asked, by its own
     steady clock.
  3. Every member this node knows now has answered or was retired. One that joined since the round
     began must answer too.

  **Not enough by itself (28 December, by reading; the coordinator's change):** a claim can pass from a
  member not asked yet to one that has answered, and condition 1 sees only what reaches this node. So
  the members are asked twice, the second time after every first answer is in, each watching from the
  first for such a claim coming in; the object goes only when every one said no both times. The same
  round ends a delete's record (`ACTIVE.md`). Its own red test.

  For what reaches this node the three are enough, because a commit that counts this copy claims it here before it is published (for
  CONTROL only once the fault below is mended): it
  came before the free and keeps the object, or comes after, finds no copy here and may not count one.
- **A put in progress:** under a hold, its copy carries the put's claim (seen by every reader through
  the shadow), so it is not unclaimed, however long the commit takes. Without a hold only the grace
  protects it, from the last put, as today; the commit must then be refused by name, never succeed
  over a missing object. DATA is refused today, without saying which object; CONTROL a value names is
  not refused at all (read 28 December). That fault's red tests come first, then its fix, in 0.9.0.

Red tests: a copy for a space not on this disk, its claim never delivered, survives past the grace; the
same with the member that has the space away, and with that space not open there; an old object nobody
names is freed once all have answered; it is freed with a storage-only member in the cluster; a copy
whose own claims were let go, named by a space elsewhere, survives; a put under a hold, the grace
shortened and the commit held past it, survives and the commit stands; the same without a hold ends in
a commit refused by name or an object that is there. For the race: a claim delivered between the last
answer and the free keeps the object, and so do a put and a hold; a member that joins between them is
asked, and the object stays until it answers; answers older than the grace free nothing and are asked
for again.

#### Heads that name what nobody holds (28 December; asked for by the coordinator)

The released lines can publish a commit over a CONTROL object nobody holds, so a standing cluster may
have such heads. 0.9.0 gives the operator a check. Agreed by the coordinator (28 December), an owner's
object and generation included:

- **Read only.** It claims, fetches, repairs and frees nothing, and changes no head.
- **Each node checks the spaces it has open,** every head of each, not the first alone. It walks the
  tree as the first complete list does, and asks the members which hold each object named. No list of
  the domain is kept. The operator runs it on every node, or on any set that has every space open.
- **An owner's heads** (a hosted system that keeps its own) are not Dagda's to read. They are checked
  from the owner's inventory answer, and reported under the owner with its generation, not a head.
- **Each object ends as one of three:** held; held by nobody, when every member answered and none has a
  copy that opens; not known, when a member is away, silent or could not read. "Not known" is never
  reported as lost, nor as held, and names the members waited for.
- **A tree node that is missing** hides what lies under it: reported as such, the rest of the head
  walked, and the head marked not fully read.
- **The report:** space, head, object, its class, and the outcome; then the totals. A space not open,
  or whose heads cannot be read, is listed as not checked. The exit is clean only when every space was
  checked and every object is held.
- **It is background work:** its reads are bounded, each with its deadline, and it can be stopped.
- **It opens no store** (the coordinator, 28 December). The check runs inside the running node, over the
  stores that node already has open, and asks the members the same way. No tool opens a node's store
  beside it. Why: opening a `LocalStore` removes `.tmp` and `.compact-` files, cuts a pack's torn tail,
  may write the accounting file and make directories, and takes no lock itself. On a running node those
  are writes under way: an append is two writes, header then body, at an offset the node keeps in memory,
  so a cut from outside can lose a record and misplace every later one in that pack. A copy that does
  not open is reported by the check, never mended or removed by it.

Red tests: a head over a missing CONTROL object, and one over a missing DATA object, each reported with
space, head and object; the second of two heads checked too; the only holder away gives "not known",
then "held" when it returns; a corrupt only copy counts as not held; a missing tree node reported and
its siblings still checked; a space not open listed as not checked; nothing on any node changed by the
check; a read of the missing object fails by name. And, by itself: with the node's opening scan done, a
`.tmp` file under `objects`, a `.compact-` file under `packs` and a pack with a torn tail are planted in
its CONTROL store and a DATA backend; the check runs to its end; all three are there byte for byte, and
no file under either root was made, removed or changed. Seen red with the check opening a `LocalStore`
on the root. (Written 29 December, `NodeHeadCheck.*`: 11 ran, 11 failed against a stub. Owed: the read of
a missing object by name, and the break that opens a `LocalStore`, which needs the check to stand.)

### 4. Ends, so nothing grows without removal

- A put's claim ends as agreed: the naming head arrives, its number is seen closed, the writer
  withdraws, or the author is gone and every remaining member answered or was retired.
- A space that ends (decided) has its named records dropped, released ones included.
- A dropped author's records go with R17's mark. A released record goes when its object does.
- A named claim whose space is not open here is shown to the operator (bytes, since when) and stands
  until the space opens or is ended.

### 5. The way back after a found-over, without the operator's timing

The hazard was never the claims: the metadata preserved at the act names objects the running cluster
later replaces. So the preserved metadata becomes a holder like any other: the act claims, under its
own origin, everything the preserved heads name. Those claims end when the preserved metadata is
deleted, in the same act; the node deletes it itself after the grace (30 days of running), and a
revert after that is refused by name. Meanwhile everything the preserved heads never named is
collected as usual (condition 3). Whether to offer this at all is question 1.

## What stays of the proven work, and what changes

| Work | Fate |
|---|---|
| Stage 1, renewals (invariant A) | Stays, unchanged. It is what makes removal by claims alone safe. |
| Put numbers, one per hold, never reused; the commit that closes its number | Stay. |
| `closed_puts` in the head's record; R17's own case | Stay. |
| The named ledgers and their records (object, space, kind, author); `retain_named`, `release_named` | Stay, with the shadow added and their own journal. |
| The put and the CONTROL question carrying the claim; claim durable before the ticket; the probe; owed copies; the holder's question | Stay. |
| The declaration and `53f51fd9`; the tree's CONTROL references | Stay: release needs each space's own names. |
| The shorter wait, the members' answers, "gone, read again" | Stay. The CONTROL epoch guard stays until the arrival walk is proven to cover it. |
| Tombstones; the operator's figures; the slow-answer counter | Stay. |
| The put-again time (`9c03cde4`) | Stays; its record moves out of the old ledger's record to the named side. Its cases stay. |
| The ledger marker "2" and the bring-up of "1" | Dropped. Their cases become "an older ledger opens unchanged, and stays readable by the release that wrote it". |
| The state's v20 marker (`94a921e4`, `30a00a01`); `--reverse` refusing by name | Dropped; tests 1 and 3 replace them. |
| The named-claims mend (`df832a1c`, `1620d677`) | Its six cases stay. The readers go back to the one read; the cases then pass by the shadow. |
| Draft 2's removal rule (catch-up, T, numbered sweeps, node-wide stop, two-list compare) | Replaced by section 3. S1 to S10, L1 to L6 and A to G are kept or restated one by one, each named; E1 to E3 are restated as tests 5 and 8. |
| Holding removal after a found-over | Dropped; section 5 replaces it. |

## Red tests, before any code

1. The 0.8.6 binary over a copy of a state 0.9.0 has written: it opens, and frees nothing a named
   claim holds, through its release and its sweep past its grace. And the released release rule, as
   a unit, over a ledger with shadows: none goes.
2. After any order of named claims and releases, the shadow stands exactly when a named claim does;
   with a crash forced between the two writes, the shadow stands where the named claim may.
3. The old ledger's marker and journal hold nothing a released build did not write, after named
   claims and releases. The state's marker is unchanged.
4. Each reader of claims (the six cases, the claims reply, a copy repair makes) answers "claimed" for
   a named claim with only the old ledger read.
5. An unreadable space: its own objects stay, every other space's garbage goes.
6. Release for one space leaves another space's claim on the same object by the same author; two open
   puts by one author on one object, one closed: the object stays.
7. A commit before every pass starves no release (`NodeMaintenance.WithACommitBeforeEveryPassWhatTheySupersedeStillGoes`: a known red until "two lists agree" came in; it passes in the suite of 29 December, and must stay so).
8. A head arrives that names what was released and is still held: forced between the arrival and the
   unlink, the object is there. With the walk unfinished, that space's former objects stay and
   another space's garbage goes.
9. Founded over an old store: an old object a space names stays before the first complete list, is
   claimed by name after it, and then survives the old claim's release by either build.
10. The preserved metadata: an object replaced after the act is there at a revert; after the grace the
    revert is refused by name; what the preserved heads never named went meanwhile.
11. The sightings file written by 0.9.0 is read by the older reader with the times written.
12. The audit: an object named, held and unclaimed (planted) is claimed by the pass, kept and counted.
13. Shrinking in ordinary running (the coordinator's condition 5): a store of 0.7.0 data opened by
    0.9.0, each space's first complete list done; objects replaced after it go within the grace, with
    no operator act, on every member.
    What the old line stranded is a design question until the coordinator agrees "What local state
    cannot say" below; its tests are listed there.
14. Upgraded in place, no found-over (condition 4): 0.9.0 opens a state a released build wrote, alone
    and as a node awaiting the act. From that first open, an object a space names that has no claim
    here stays, past the grace, until that space's first complete list has claimed it; garbage of a
    space that has done its list goes meanwhile. Forced: the sweep runs between the open and the list.
    *Superseded in its last part by "What local state cannot say" (28 December): until every space on
    the disk has done its list, that garbage waits too, for a space not listed may name the same object.*
15. Back and forward: 0.9.0, then a released build makes commits on the same state, then 0.9.0 again.
    The space is not caught up at the second open (its standing head is not the one its caught-up
    fact names); what the older build's heads name is held and claimed by the list before any removal.
16. The shadow's origin is reserved (condition 1): the author draw, fed that origin by its entropy,
    draws again; a node whose own id is that origin refuses to start, by name; a head whose clock
    lists it is refused on arrival, by name; a claim given under it by a host or a peer is refused.
17. Nothing treats the shadow as an author (condition 1): dropping an author (R17), retiring a member,
    a copy made by repair, the ledger's compaction and a record's rewrite each leave the shadow of an
    object with a standing named claim, and the object.

18. Repair's drop of a surplus copy: a claim made between its read of the claims and its removal keeps
    the copy. Forced in the wait for device admission.
19. A put over a loose copy that cannot be read back, on a store with no room: the put is refused and
    the old file is still there.
20. A claim or release that would take a record past what a read accepts is refused by name before the
    journal is written; the ledger opens after a checkpoint.

21. Back and forward with facts missing: a released build commits on a 0.9.0 state, 0.9.0 opens it, and
    the space's garbage goes within the grace with no operator act.
22. A remove answered "kept by claim" on an object held by named claims lists those and no shadow.
23. A local copy that fails its check and is mended is never mended silently: a CONTROL object fetched again, a CONTROL or DATA put that replaces a bad loose copy. Each is one WARN line naming the object and one count (the coordinator, 27 December).

## Verified in the code

Verified: an origin is 16 bytes; the released release rule never takes an add from an origin the
clock does not list; a record keeps one sequence per origin and is at most 16 KiB.

Verified in stage 2's code as written (feature/space-references): it puts three new operations (put
again, named claim, named release) into the old ledger's journal, and a put-again time on the end of
the old ledger's record. A released build refuses both (an unknown operation at replay; trailing
bytes in a record). So both move: the named ledgers get their own journal, and the put-again time
its own record there. The old journal and records then hold only the three released operations.

Both items once "to verify" are settled by the audits below (condition 3): unknown files under the
ledger's directory are ignored, and a head record with fields the build does not know is an error.

## Questions for the coordinator's batch

1. Section 5: offer the way back at all? If so, is a preserved copy that ends by itself after the
   grace, a revert refused by name after it, acceptable in place of "keep newer aside" with no end?
   Recommendation: yes to both.
2. Under an older build, bytes put as scratch (`grace_only`, no claim by design) go by that build's
   wall-clock grace. Recommendation: accept; it is the released rule, and no claimed object is touched.

## The coordinator's conditions (2026-12-27), before any product code

1. The shadow's origin is reserved by construction: origin generation can never produce it (a test),
   and no path treats it as an author: dropping an author, retiring a member, repair and compaction
   cannot remove it.
2. Test 1 runs against every release a node can go back to: 0.7.0 (live) and the latest 0.8.x. Every
   removal path in those releases is read and listed here: release, the sweep, author drop and
   retire, repair, compaction and record rewrite.
3. The two items to verify are settled first. If an older build refuses a space, it refuses it by
   name and still serves the rest. Which it is goes in the upgrade guide.
4. Say whether every path to 0.9.0 passes through a found-over. If a node can upgrade in place
   without one, the hold "until the first complete list" starts from the upgrade itself, with a test.
5. Test 13, shrinking in ordinary running: on a store upgraded from 0.7.0 data, replaced objects go
   within the grace with no operator act.

**Condition 4, answered: no, not every path passes a found-over.** Two rulings put 0.9.0 on old
data with no act: a node upgraded and awaiting the found-over "keeps serving merged reads and writes"
from the stores it holds (the cluster model, 27.2), and a cluster of one upgraded in place "works
with no act" (the founding note, case 14). So the hold cannot be started by the act. It is keyed on a
fact kept per space, **caught up at head H**, written only by 0.9.0 when a complete list of S at H
has claimed everything H names. No fact, or a standing head that is neither H nor installed over H
by 0.9.0 itself (its own commit, or an arrival whose walk finished): S is not caught up, and
unclaimed objects from before stay until it is. A state a released build wrote has no such fact, so
the hold starts at the first open by 0.9.0 whichever way the node came there; a released build never
moves the fact, so commits it makes after a way back leave S not caught up at the next open. Tests
14 and 15. It ends by itself: each space's list runs in ordinary running.

**Condition 1, how the origin is reserved (design, 2026-12-27; the audits of 0.7.0 and 0.8.6 may add
to it).** An origin is 16 random bytes: authors are drawn by Dannan's `NodeId::random()` at
`heads/replica.cpp:473` and `:493` and `heads/own_files.cpp:213`, and a node's own id is another. No
bit pattern is outside what a released build can draw, so the reservation has three parts:

- In 0.9.0 the draw is one function that takes its entropy and draws again on the shadow's origin; a
  node whose id is that origin refuses to start by name; a head whose clock lists it, and a claim
  given under it by a host or a peer, are refused by name. Test 16.
- The shadow's sequence starts at 2^63 and only rises (a record refuses an add at or below what a
  release has seen, so each new shadow of an object takes the next). A released build's release
  takes an add only when a clock lists its origin at or past its sequence: a clock would need an
  author with the reserved id that had made 2^63 commits. Chance alone (one draw in 2^128, the same
  odds two authors' ids already rest on) is then not enough.
- The instant delete of the released builds (`store/remove.cpp`, `release_observed` with the
  caller's clock, then "kept by claim" where an add stands) keeps a shadowed object unless the
  caller's clock lists the shadow; where that clock comes from is in the audits' list.

**A shadow with no named claim is released only when the named ledgers are whole.** A state whose
old ledger holds shadows and whose named ledgers are missing is refused by name, never read as "no
named claim" (the case `AStoreWhoseNamedClaimsAreMissingIsRefused` stays, restated).

**How the tests read the shadow.** `claims()` reads the old ledger alone, so the ledger cases need no
new name: after a named claim, `claims(class, object).adds` holds one origin, the same for every
object, class and store, and no author's. Test 1's real proof is the released test binary over a
state 0.9.0 wrote: one test file, kept in this repository and compiled into a scratch copy of the
released tree by the run script, opens the directory an environment variable names.

Its answers to the questions: (1) the way back is offered; the preserved copy holds its own claims
and ends by itself after the grace, and a revert after that is refused by name. (2) Accepted.

## Condition 2: every removal path of 0.7.0 and 0.8.6 (read 2026-12-27)

Two read-only audits of the trees at the tags. Checked again by hand: the ledger's rules and the
journal's truncation in 0.7.0, repair's drop in both, the loose replace in 0.8.6. The other rows are
the audits' reading; test 1 is the proof. "Shadow" = can it release a shadow; "object" = can it
delete an object a shadow holds. The two releases agree except where said.

| Path | Where | Shadow | Object |
|---|---|---|---|
| The collector's release | `retention.cpp` 170-198, 401-434 | only if the release's clock lists its origin; the host's provider's clock passes unfiltered | - |
| Prune of a record | `retention.cpp` 200-210 | no: a record with any add stays | - |
| Checkpoint, compaction, record rewrite | `retention.cpp` 212-220 | no: no entry is filtered | - |
| The instant delete, local or a peer's | `store/remove.cpp`, `storage_server.cpp` 451-468 | only if the caller's clock lists its origin; never built from the claims, never checked | kept while any add stands |
| Author drop, member retired | none exists: an origin is never compared with a member or an author | no | - |
| The sweeps, DATA and CONTROL | `collector.cpp`, `storage_pool.cpp` gc_step | - | no: any claim, under the object's lock |
| `delete_object`, `erase_all` | `storage_server.cpp` 378-393 | - | no: refused, "claimed" |
| Repair's drop of a surplus copy | `distributed_store.cpp` 3670-3678 (0.8.6: 3872-3880) | - | **a race: below** |
| A copy that fails its check, on read or scrub | `storage_pool.cpp` | - | goes with no claim asked; it was unreadable |
| A loose copy that cannot be read back, on a put | `local_store.cpp` 1034-1076 | - | **goes before the room check: below** |
| Torn pack tail, empty loose file, cache, rebalance, pack compaction | `local_store.cpp`, `persistent_cache.cpp` | - | no whole copy of the store's own is lost |
| A torn or unreadable frame in `claims.log` | `sealed_journal.cpp` 135-181 | **every later frame is cut off** | - |

What follows from it:

1. **The shadow holds in both releases** on two conditions: no clock lists its origin (condition 1's
   design), and its frames are ones the old build can open. So 0.9.0 writes shadows with the same key,
   label, operations and frame limit as before, and nothing else ever goes into `claims.log`.
2. **Where the instant delete's clock comes from: the host's call, or a peer's message.** Dagda never
   builds it. But the answer "kept by claim" lists each remaining origin and sequence: a host on an old
   build could copy the shadow from it into its next call. To ask of each host; none is known to.
3. **Names 0.9.0 may not use under `retention/`:** `claims.current`, `claims.meta`, `checkpoints/`
   (deleted at every checkpoint). Any other name is ignored, neither read nor removed.
4. **Repair's drop is a fault in our own line too** (`distributed_store.cpp:5010` today): it reads the
   claims, waits for device admission, then removes, with no lock and no mark, so a claim made during
   that wait is lost sight of. It drops only where every kept owner is counted as holding a copy, so
   it is not the last copy going; but it breaks "no claimed object is removed". Test 18, red first,
   then removal under the object's lock with the claims asked again. A released build keeps the race:
   it cannot be mended there, and it is the released rule for claims made while that build runs.
5. **The loose replace:** any failure to read the old copy back, a device error too, removes it, and
   the put may then be refused for room. The caller holds the bytes and is told no. Test 19: the old
   copy goes only once the new one is written.
6. **The record's limit (0.7.0 read; 0.8.6 by the audit):** 16 KiB is not checked on a claim or a
   release, only when the record is read back; the frame is journalled first, so the node then refuses
   to open. An entry is 24 bytes, so about 682; a release adds one per author its clock lists.
   **Mended in our line since 10 December** (`b54d1725`): refused before the journal, and a record keeps
   only origins whose claim was taken. Test 20 pins it and should pass at once. How many authors the
   live spaces' clocks hold is asked of the live host.

**Condition 3, for the upgrade guide.** A head record has no version field: fields a build does not
know are an error, never ignored. A new record in a space's sealed checkpoint **refuses the whole node,
naming the space**, not the space alone, unless a valid cache seed lets it recover (the files are set
aside). In the head journal it is worse: the journal is cut at that record, the tail set aside, and the
space opens at its **older head**. So an older build over a 0.9.0 state does not meet "refuse by name and
still serve the rest", and could serve and extend an old head. No claimed object is freed either way.

**Decided (the coordinator, 27 December):** the head record stays in the released form; `closed_puts`
and the declaration go in a file of the space's own, bound to the head it speaks of. Missing or for
another head it reads as "not known", which only holds removal back, **and the new build rebuilds it for
that head by itself**, by the arrival walk or the first complete list, so the hold ends with no
operator act (test 21). Then an older build opens every space at its true head. **Product code for this
part may start once its red tests are written.** And "kept by claim" names the named claims, never the
shadow (test 22); older builds still list it, so hosts are asked whether they copy that list.

**How tests 3 (the head's half), 21 and 22 are written (`0c280c5a`: `NodeSpaceFacts`, 4 cases; `StoreRemove.TheClaimsThatNameTheirSpaceAreListedAsSuch`; not compiled or run yet, `runredfour.sh` on build-host-4 after the shadow run, 14 ran and 14 failed expected). Test 21 has since been held to one grace, the garbage seen kept at half of it (`b71fa277`).**

- The file is `facts.meta` in the space's directory (`heads::space_directory(state, space)`, beside
  `heads.meta`). Its shape is the next section's.
- `closed_puts` is today inside the head's hash (`heads/record.cpp:68-81`) and after the payload in the
  record and the history entry (`:117-138`, `:214-250`). Test 3's record half: a head whose commit closed
  a put has the hash `record_hash(generation, previous, payload)` gives, and `encode_record` of it is
  8 + 32 + 32 + 4 + payload bytes, nothing after it; the same for its history entry.
- Outside the hash, a peer's word for a head's closed puts is no longer proven by the head: it travels
  beside the head and is taken as an authors' answer is, only for heads known here
  (`heads/exchange.cpp:742`). A merge still takes the greater per author.
- "A released build committed here" is forced with no old binary: node stops, `facts.meta` is copied
  aside; node starts, makes the commit under test, stops; the copy is put back (it now speaks of the
  earlier head), or the file is removed (missing). The pattern is `NodeClosedPuts.
  ANodeThatLostItsHeadsSaysNothingIsClosed` (node_declared_spaces_test.cpp:1342).
- Test 21, both ways (stale, missing): a value replaced by the last commit goes within the grace after
  the reopen, with no operator act; what the head still names stays; before the first complete list the
  facts read "not known" and nothing of the space goes.
- Test 22 stands beside `StoreRemove.AClaimThatNamesItsSpaceKeepsTheCopy` (store_remove_test.cpp:471):
  the answer needs a field of its own for named claims, `RemovedObject::claims` staying for the claims that
  name no space, and never holding the shadow. Its wire form is store_messages_test.cpp:593.
- To restate when the code comes, each named to the coordinator: `HeadsRecord.TheHashBindsTheClosedPuts`,
  `ARecordKeepsItsClosedPuts`, `AHistoryEntryKeepsItsClosedPuts`,
  `AnAuthorDroppedIsANoughtBesideADeltaAndNowhereElse`; the two node cases that read the head's closed
  puts read them from the facts instead.
- The declaration that a space's values say their references is a field of the owner's own payload
  (`HeadFields::values_say_references`), joined by the owner's merge: it needs no move.

**The facts file's design (Dagda's, 27 December, from the code; within the coordinator's agreed B3).**

One statement for the space, not one record a head: `closed` (per author, the highest put number at or
below which every one is closed) and `beside` (the heads it was learnt beside, by generation and hash).
It is the shape and the rule of an authors' answer (`Exchange::closed_puts`), made durable.

- **Valid here** only while every head in `beside` is known here: it stands, or it is an ancestor of one
  that stands. Closing never undoes itself, so:
  - facts of an earlier head stay true once a released build has committed on top of it (a lower bound);
  - facts of a later head than any here are refused whole, which is the direction that could lose data;
  - missing or unreadable facts are "not known", never "closes none".
- **Rebuilt with no operator:** the node's own numbers come from its author's file
  (`Replica::own_closed_puts`), a peer's from its authors' answer. Both exist and are asked already when a
  claim is not covered; what they say is folded into the facts.
- **On the wire,** `put_commit`, `put_history_entry` and the history replies carry the released entry, and
  a commit's closed numbers go beside it, whole and not as a change. A receiver holds them by that commit's
  hash and folds them in only when the commit is accepted here; lost, they are asked for.
- **A merge** needs nothing: both sides' numbers are already in the one statement (the greater an author).
- **Written** at the collector's pass and at a clean stop, never by a commit: a crash loses nothing that
  is not relearnt, and no commit gains a write or a sync.
- **Bounded:** an author no head's clock has, and no claim here is of, is dropped (R17). The noughts beside
  a delta entry go, with `closed_puts_change()` and the pure `closed_puts_after()`.
- **At a fold** every head in `beside` is known by the heads standing here, so `beside` is restated as the
  heads accepted here at that moment. If this node's heads later go back, a head in `beside` is no longer
  known and the statement is refused whole.
- **The proposer's sum** (`Replica::closed_puts_after(parent, clock, closing)`) stays, with the parent's
  numbers read from the facts. Its result waits under the proposal's hash and is folded in on acceptance.
- **`closed_facts(head)`** answers the statement's numbers when every head in `beside` is `head` or an
  ancestor of it, and nothing otherwise.
- **Leaves the code:** `Record::closed_puts`, `HistoryEntry::closed_puts`, `record_hash()`'s fourth
  argument, the trailing bytes in both encodings and in `offline_restamp.cpp:193`.

Places to change: record.h/.cpp; replica.cpp 402, 602-617 (kept as the proposer's sum, no longer in the
record), 875-895, 1021-1031, 1425, 1444, 1532, 1549, 1715, 1787, 1875-1880, 1941-1978, 2340; exchange.cpp
533, 596, 649-650, 704-753 (`_closed_learnt` becomes the facts), 887, 903-924, 937-965, 1483-1488, 1570;
space.cpp:778 (the proposed record); spaces.cpp 369, 451-508 (the handlers); messages (the wire form beside an entry);
heads_fuzz.cpp 234-300; fixtures/heads.h `record_closing`. The model for the file is `AuthorProofs`
(replica.cpp:671-724). `Replica::closed_facts(head)` is the bare declaration the tests use.

**Settled while reading for the code (Dagda's, 27 December; to be told to the coordinator with the code):**

- **In memory `beside` is always the accepted heads.** One hook, in `Replica::persist_heads_locked()`, after every change of
  the head set: when every old `beside` head is accepted, or is by history an ancestor of an accepted one, it is restated;
  otherwise the facts are forgotten and learnt again. The file is judged the same way once, at the end of opening.
- **The file** has its own magic and AAD, is sealed under the node-local key, and has a mutex of its own taken before
  `_mutex`. It is not written when nothing changed. A failed write warns and leaves the
  file that was there, which stays a true lower bound beside its own heads.
  `settle_own_files` drops it wherever it drops the author proofs.
- **Numbers waiting for their commit** are held by the commit's hash in a small bounded table, the oldest let go; a lost one is
  asked for. They are folded in `accept()` when the hash is an accepted head or an ancestor by history, never by clock.
- **Only `put_commit` carries numbers** beside its entry. This narrows the wire line above: history and reconciliation replies
  carry none, for a receiver of those asks the author.
- **The authors' answer also carries what this node's facts say**, its heads read after. Without it a new member could never
  learn what an author that has left had closed, which the head record told it before. Needs its own red test.
- **`closed_puts_after`** sends only authors in the head's clock, so a dropped author does not spread back.
- **`Exchange::closed_puts`** trims first, then reads the own numbers and the facts, both before `every_head_usable()`. With
  nothing wanted, or while recovery is required, it still says nothing.
- **The numbers travel with the acceptance, not with `put_commit`** (Dagda, 22:55Z; still "a commit's own message", as agreed).
  Every path that gives a peer a head ends in `accept_commit`; most never send `put_commit`. The receiver learns them
  beside that head once it has accepted it, so nothing waits on the receiver's side.
