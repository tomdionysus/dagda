# The cluster design: Dagda's half (2026-12-26)

Dagda's rows of the state table and every condition Dagda raised on Dannan's drafts, with
how each was taken, through draft 4f (`../dannan/build/cluster-design-draft4f-2026-12-26.md`,
sha256 1fd014fad51e7ccb), which is the design. Dannan's file of the rulings is
`../dannan/TODO/2026-12-25-cluster-model.md`. This file is the record of the negotiation,
kept as written: where a later section corrects an earlier one, the later one stands. Cells
state the model as ruled; where the code differed when read the cell carries a T-note. Code
lines are in the 0.9.0 stack (feature/stack-090, 7f2cf6eaf), read and not run. The build
order that follows from it is in `ACTIVE.md`.

## Reading the cells

- `may`: the operation is carried out on this node and answered.
- `may, reports`: carried out; the answer says what it reached or whom it heard, and
  falling short is not a failure.
- `no: <reason>`: refused at once with that named reason. Never a wait.
- `as Sn`: the same cells as row Sn.

Reasons, one set for both halves (agreed with Dannan): `waiting_for_peers`, `not_founded`,
`no_majority`, `joining`, `not_caught_up`, `stood_down`, `retired`, `copies_unreachable`,
`no_merge_given`, `format_not_read`, `not_a_member`, and Dannan's `capability_missing` and
`version_refused`.

Two names, never one (agreed with Dannan):

- `caught_up` is about data. Since it last joined, restarted from a copy or lost a store,
  the node has merged the heads and claims of more than half of the set that is counted, by
  real count, with no tie-break. Never "heard every member". A cluster of one is caught up.
- `may_decide` is about a vote: in touch with a deciding half (tie-break allowed) and caught
  up on the decided register. Dannan's column.

The set that is counted for anything decided through Dagda, until the boundary is ruled:
the members the agreed list records as running Dagda, in the list's order.

## Rows

| Id | State of the node |
|---|---|
| S1 | fresh: no state at all |
| S2 | waiting for configured peers (first start only) |
| S3 | founded alone |
| S4 | one of two |
| S5 | member, in touch with a majority |
| S6 | joining |
| S7 | restarted with state |
| S8 | holding data from before, with no founded record |
| S9 | wiped |
| S10 | restored from an older copy |
| S11 | kept id, lost stores |
| S12 | cut off in a minority |
| S13 | on a forced side |
| S14 | stood down (yielding, before it rejoins) |
| S15 | silent past `dead_after` (as the members see it) |
| S16 | retired |
| S17 | returning |
| S18 | mixed versions |

S1 has no cells: at its first start it is S3 (no peers configured, or the may-found flag
set and no peer reached) or S2. S9 is S1: a stranger. S15 describes how the members treat
a node; the node itself is in S12.

## Table A: merged operations

Columns:

- W1: an object write at the one-node level.
- W2: an object write that asks for a spread (`replicated`, `durable`).
- R1: an object read.
- C1: a commit to a register space this node holds a head of.
- C2: the first write to a space this node holds no head of.
- R2: a register read, local.
- R3: a register read that asks for a spread.
- X1: an object delete.

| Row | W1 | W2 | R1 | C1 | C2 | R2 | R3 | X1 |
|---|---|---|---|---|---|---|---|---|
| S2 | may | may, reports one copy | may; an object not here: empty, says no peer was heard | may | may, marked (A3) | may, says it may be behind | may, reports none heard | may |
| S3 | may | may, complete at one copy | may | may | may | may | may | may |
| S4 | may | may, reports (A1) | may; other away and no copy here: `no: copies_unreachable` | may (A2) | may, marked when the other is away | may | may, reports | may, reports |
| S5 | may | may, reports | may | may (A2) | may (A3) | may | may, reports | may, reports |
| S6 | may | may, reports | may, from any holder it reaches | may | may, marked | may, says it may be behind | may, reports | may, reports |
| S7 | may, at once | may, reports | may | may, at once | may, marked if no peer is heard yet | may | may, reports | may, reports |
| S8 | may | may, reports one copy | may, local | may | may, marked | may | may, reports none heard | may |
| S10 | may | may, reports | may | may (A4) | may, marked | may, says it may be behind | may, reports | may, reports |
| S11 | may | may, reports | may, from holders; its own copies are gone | may, as a new writer (A5) | may, marked | may, says it may be behind | may, reports | may, reports |
| S12 | may | may, reports short | here: may; elsewhere and unreached: `no: copies_unreachable` | may (A2) | may, marked | may, says it may be behind | may, reports who was not heard | may; owed to the unreached |
| S13 | as S5, within its side | | | | | | | |
| S14 | may | may, reports one copy | as S12 | may | may, marked | may, says it may be behind | may, reports | may; owed |
| S16 | may; nothing spreads until it rejoins | may, reports one copy | as S12 | may | may, marked | may, says it may be behind | may, reports none heard | may; owed |
| S17 | as S6 | | | | | | | |
| S18 | may | may, counts copies only on members that read the format | may | may | may, marked (A6) | may | may, reports | may, reports |

Notes to Table A:

- A1. A spread is the real number of nodes holding the write, never a vote. The even-list
  rule (the half holding the first member decides) is for deciding only (round seven):
  `replicated` in a set of two still means two disks.
- A0. S2, every column: Dagda may, and has no access checks of its own. The host above it
  accepts a write on a waiting node only where it can apply its own checks with what the
  node holds; otherwise the host answers "waiting for the cluster" (round seven).
- A2. One refusal stands in C1: a commit that names an object of which no copy can be
  reached, `no: copies_unreachable`. It is the "unreachable copies give an ordinary,
  expected error at once" ruling, not a majority. See Q1.
- A3. Two kinds of space cannot take C2 as ruled. A space whose owner gave no merge:
  `no: no_merge_given` unless the peers' heads were read (or the space moves to the decided
  kind). A space opened with options other than those it was founded with elsewhere: the
  write is taken, and at the heal the odd head is kept aside, reported and handed to the
  host; nothing is dropped silently. See Q4.
- A4. Round seven: a restored backup takes a new writer id. A restore carried out as an
  operator act marks the store, and the node starts under a new writer (the marker exists:
  replica.cpp:504-506). A disk image put back with no act cannot know itself: it writes on
  under its old writer id until it meets a peer, so it reissues write numbers. That is a
  fork of one writer's chain, and the fallback. Proposal: at a fork the forked
  writer's registers are kept from both sides, and every other writer is judged by the clock
  as usual, so a delete the cluster saw still wins for everything the restored node did not
  itself write. T7.
- A5. A node with no record of what it wrote always takes a new random writer id, so no
  write number is issued twice (replica.cpp:467-474).
- A6. Founding a keep-both space no longer waits for every member to say it reads the form.
  A member on an older build refuses the heads it cannot read (`format_not_read`), and they
  stay with their sender. T2.

## Table B: decided operations asked on this node

D1 is a lease taken or renewed, a write that carries a condition (round eight: every
condition is decided; `RegisterExpect::at` and `absent`), or any other decided operation
carried through Dagda. Who is counted in the vote is Dannan's column. Every decided answer
carries the real number of holders beside "majority", since with the tie-break a set of two
decides on one disk.

| Row | D1 |
|---|---|
| S2 | `no: waiting_for_peers` |
| S3 | may (one of one) |
| S4 | both up: may. Second away: may on the first. First away: `no: no_majority` until a force retire |
| S5 | may |
| S6 | `no: joining` |
| S7 | may once a majority answers; a lease held before the restart is read again before it is acted on |
| S8 | `no: not_founded`, until it founds (upgrade order) or joins |
| S10 | `no: not_caught_up`; a lease remembered from the copy is never acted on |
| S11 | `no: not_caught_up` |
| S12 | `no: no_majority` |
| S13 | may, on the forced side |
| S14 | `no: stood_down` |
| S16 | `no: retired` |
| S17 | as S6 |
| S18 | may, if a majority of the set that is counted can carry the operation (Q3) |

Notes to Table B:

- B1. Round nine: "every condition is decided" covers the conditions a caller asks for:
  `RegisterExpect::at` and `absent`. Such a condition cannot be decided inside a merged
  space: two nodes can each pass it and each reach a majority, and the merge then keeps
  one. It needs a space whose head moves only by agreement, each commit one agreed step
  from the head before it. Proposal: that is the decided kind of space, and it is also
  what a space with no merge given is (A3). A key is of one kind by its space; a merged
  space refuses a caller's condition with a named reason. T11, Q4.
- B2. A node's own guard is part of a merged write (round nine): it is judged on what this
  node holds, read from nobody else, and never refuses for want of other nodes. Dagda has
  three, all as built (register_map.cpp:1225-1247):
  - settling (`RegisterExpect::settling`): "this write replaces exactly these registers,
    which this node showed me". A merged space can always be settled, on any node, alone.
    The merge keeps beside the result any register the settler never saw (959-980), and
    two settles that never saw each other are two writes: the key is unsettled again,
    holding the two results and nothing they replaced.
  - unsettled: a key holding more than one register refuses any write but a settle, and
    shows what it holds.
  - tombstoned: a space where tombstones win refuses a put onto a tombstone.
  In a keep-both space a settle naming one register is the safe form of "if it still holds
  what I read": a lost race shows as an unsettled key, never as a silent overwrite.

## Table C: background work and roles

Columns:

- B1: repair and owed copies.
- B2: collection, the destructive passes (data a space has released, and orphans).
- B3: dropping a tombstone past its window.
- P1: members choose this node to hold new copies.
- H1: heads are exchanged with this node.
- V1: a copy on this node counts toward a spread someone asked for.

| Row | B1 | B2 | B3 | P1 | H1 | V1 |
|---|---|---|---|---|---|---|
| S2 | nothing to do | may (C1) | may | no | none until a peer is reached | its own writes only |
| S3 | nothing to do | may | may | itself | none | yes |
| S4 | may | may | may | yes | yes | yes |
| S5 | may | may | may | yes | yes | yes |
| S6 | receives and sends | `no: not_caught_up` | may | not until joined | yes, both ways, merged by the clock | not until joined |
| S7 | may, at once | may | may | yes | yes | yes |
| S8 | `no: not_founded` | held by the host until it lifts the hold (C3) | may | no | none | its own writes only |
| S10 | receives and sends | `no: not_caught_up` (C2) | may | yes | yes; the fork rule for its writer (A4) | yes |
| S11 | receives | `no: not_caught_up` (C2) | may | yes, once its new incarnation is announced | yes | yes, from then |
| S12 | may, among those it reaches; the rest is owed | may, on its own ledger and the answers of those it reaches (Q2) | may | each side chooses among those it reaches; the rest is owed | within its side | within its side |
| S13 | as S12 | may | may | within its side | within its side | within its side |
| S14 | no | `no: stood_down` | may | no | toward the side it yields to, as a joiner | no |
| S15 | members keep what they owe it until it is retired (C4) | n/a | n/a | skipped; owed | n/a | no |
| S16 | none; what it was owed is dropped (C4) | `no: retired` | may | no | `no: not_a_member` until it rejoins | no |
| S17 | as S6 | | | | | |
| S18 | may, between nodes that read each other's format | may | may | only for formats it reads | per head; `format_not_read` | only for formats it reads |

Notes to Table C:

- C1. A waiting node is a cluster of one for merged data: everything it holds is its own.
- C2. The nodes that must not collect are the ones whose own ledger may be older than what
  they themselves told others: a restored copy, and a node that lost a store but kept other
  disks. A restored node that meets no peer cannot know it was restored; what it can lose
  is what a restore loses anyway, the one-node writes since the copy was taken.
- C3. For Macha's move: collection on a node that has founded or joined while old nodes
  still run the old store stays held until the last node has moved, unless the proof on a
  copy shows a pass at every mixed stage deletes nothing the old side names.
- C4. Automatic retirement is the removal that bounds what is owed to a silent member. A
  returning node catches up by merging, as any joiner, not from debts. Where the bound on
  debts is reached sooner, a member's debts fold into one mark, "compare everything with
  this member", and no commit is refused. T4.

## Cells where today's code differs

- T1. Tombstones in a keep-both space are dropped only when every member has them
  (dagda/heads/register_map.cpp:1581). The table: B3 by age, on each node.
- T2. Founding a keep-both space waits for every member to read the form
  (register_map.cpp:1586-1589; dagda/context.cpp:835-839).
- T3. C2 is refused when the read of the peers was cut short (dagda/heads/space.cpp:535-538),
  and a joiner uses no space until every active peer has answered
  (dagda/heads/exchange.cpp:1466, 1496-1499). A read of a space with no head here finishes
  "nothing" only over every member (exchange.cpp:1514-1520).
- T4. Commits are refused when owed claims reach 262,144 (dagda/heads/spaces.cpp:57-62).
- T5. A later-write-wins space brings back a removed key once its tombstone has gone
  (register_map.cpp:882-886). The table assumes every register carries its writer and
  number, in every form.
- T6. D1: leases stand on heads and on each node's own count of members
  (exchange.cpp:944). The table assumes an agreed register.
- T7. At a fork every register of both heads is kept (register_map.cpp:969), so a restored
  copy brings back everything removed since it was taken.
- T8. Calls to a member that is down and not yet marked away wait 2.5 s to 5 min
  (dagda/heads/exchange.h:59-81). The table says at once.
- T9. An object's holders are worked out on each node from its own view
  (dagda/store/distributed_store.cpp:885-916). P1 and V1 assume the agreed list at a
  version, with the live view used only to skip and owe. Round seven lets the first member
  of a replica set decide "by that set's own recorded order": Dagda records no order for a
  set today. The ranking also reads what each node gossips about itself: whether it hosts
  extents and its capacity (distributed_store.cpp:904, 912-916, `by_capacity`). For
  placement to be a pure function of the agreed list at a version, both must be recorded in
  the list, as capabilities are.
- T10. Nothing tells Dagda of a new incarnation, and Dagda cannot raise one for its own
  stores (S11). Dannan's proposal: the agreed list carries an incarnation number for each
  member and hosted system; a system raises its own by one decided change, and until that
  is agreed the node holds itself as not caught up.
- T11. A conditional write is checked against this node's view only and needs nobody
  (docs/guide/registers.md, "Conditional writes": "it is not a lock"). Round eight makes it
  decided.
- T12. A later-write-wins merge drops the losing value and only counts it. A host that must
  record each loser (Kvasir's changing rows) has no way to be handed it; today it would use
  a keep-both space and settle by stamp itself.

## For the maintainer

- Q1. A commit that names an object of which no copy can be reached is refused (A2). The
  claim that protects an object is placed on a copy on the writer's side; with no copy
  there is nothing to place it on, and the collector elsewhere could delete what the commit
  names. Is this the "unreachable copies" error, as the table has it?
- Q2. Collection in a minority (S12, B2). The ruling of 2026-12-21 says orphans go when
  every node present answers none. The table keeps it as "every node this one reaches",
  because a node drops only its own copy and any claim lives beside a copy on the writer's
  side. Reachability then affects redundancy, not safety. Is that reading accepted?
- Q3. Which set is counted for a lease: the whole list, or the members that run Dagda?
- Q4. The two exceptions to the first write (A3). Round eight answers "create if absent can
  make a thing twice": a condition is decided. What is left: a space opened with other
  options than it was founded with; and whether a space with no merge given is simply a
  decided space (B1).
- Q5. The per-writer marks are never removed (24 bytes a writer, in every head). No removal
  honours rule 6. Accepted as the cost of the delete rule?
- Q6. Answered by round seven: a later write the cluster never saw merges by the ordinary
  rule and may bring the item back. Expiry is not a write: an expired register carries no
  tombstone and is judged by the clock at the read (docs/guide/registers.md, "Tombstones and
  expiry"), which fits.
- Q7. Answered by round nine: a node's own guard is part of a merged write (B2).

## The delete rule: the cases (asked for by Epona and Manannan)

**Owed here from the collection rule (named so it is not lost):** `LedgerPutClaims.ADroppedAuthorsPutClaimsStillGo`, red first. R17 drops a finished author from the clock and from `closed_puts`; a holder that
still has put claims of it must release them, not read the missing entry as "never closed".

A node returns holding a write W to a key. The cluster removed that key while it was away.

| Case | Keep-both space | Later-write-wins space |
|---|---|---|
| The cluster had seen W before the remove | W is not merged again; the key stays removed, whatever W's age | the same, once every register carries its writer and number (T5) |
| The cluster never saw W; the remove's tombstone is still kept | the key holds both, W and the removal, unsettled, the later stamp first; it reads as nothing with W beside it when the removal is the later; one write by the owner settles it | the later stamp wins and the key is settled; the loser is dropped and only counted |
| The cluster never saw W; the tombstone has been dropped (past its window) | W arrives as an ordinary single write, with no sign that a remove ran beside it | the same |
| The space keeps tombstones for good | always the second row | always the second row |

- Today a keep-both tombstone is held until every member has it, so the third row never
  happens to a member that returns. Under the ruled rule it does, after the window. A host
  that must always see the remove beside the write keeps its tombstones for good, or sets a
  window longer than any absence it means to honour.
- Two clusters meeting are the same cases with two writes: in a keep-both space both values
  stand under the key until the host writes over them. Every register a read returns, and
  each of its siblings, carries its stamp and the id of the node that wrote it
  (register_map.h:112-113, register_map.cpp:1276-1278): the node's own id, not the random
  writer id of the dot. So a host can tell which node wrote each value, and from that which
  cluster, if it knows who was in which. Nothing names a cluster.

## Asked for the table in round eight

- Arrived whole (Aonbharr). A local read that finds nothing must let the host tell "not
  here" from "not here yet". Proposal: every local read's answer carries `caught_up` for
  that space on this node, with the reason when it is not. After two clusters merge, a
  node of either side is not caught up on a space until it has merged the other side's
  head for it and holds the tree it names. A host answers "try again" (503) on nothing
  found and not caught up, "not found" (404) on nothing found and caught up.
- No copy dropped before the paths naming it have merged (Aonbharr). It follows from the
  collection rule as chosen on 2026-12-21, with one line added: a node that is not caught
  up answers "cannot say", never "none", and does not collect (B2, `not_caught_up`). From
  the moment the arriving members are in the agreed list they are among "every node
  present", so a drop on the staying side waits for their answer.
- A register's (stamp, node) (Fintan). Handed to the host on every register and sibling, as
  above. The order is (stamp, node id).
- Whether spaces open unfounded (Fintan). Today no: a space stands on a founding commit,
  every founder builds the same one from the options (exchange.cpp:1507-1529), a joiner
  surveys first (1466, 1496), and a keep-both space refuses to found until every member
  reads the form (T-notes). Under the model, as proposed and not ruled ("merged data needs
  no founding"): a merged space opens on any node alone, at once, because its founding
  commit is a function of its options and of nothing else; a host never sees "unfounded"
  for it. A decided space is founded by a decided act and answers `not_founded` until then.
- The per-writer delete horizon (Fintan). The head's clock holds, for each writer, the
  highest number seen. A delete covers a writer up to that number and no further. It is a
  count, never a time: no absence is too long, and nothing is asked of any member. The
  marks are never removed (Q5), 24 bytes a writer, at most 65,536 writers a space.
- An away write from before an expiry, arriving after the key is forgotten (Mimir). Expiry
  is not a write and leaves no mark. If the cluster had seen the away write, it is not
  merged again. If it never had, the write stands by its own expiry: past, it reads as
  absent on arrival and is dropped; ahead or none, it arrives as an ordinary single write
  and the key is back. Design line to hold this: at a merge an expired register counts as
  absent, so the outcome never depends on whether a node had yet dropped it. Not read:
  what today's later-write-wins merge does when one node still holds the expired register
  and another has dropped it; by the lines read (882-886) the two could differ until the
  next mutation of that leaf.

## Folded in from the hosts' check of draft 1 and round nine

Row S19, a stranger with leftovers (Dannan's row): a wiped or newly founded node on a
machine that still holds a host's local state from an earlier life. In every column it is
as S2 or S3, with one difference that matters: it is NOT caught up, on any space, with the
reason `stranger`, until it has merged a head of that space from another node or an
operator says this machine starts the cluster's data anew. S3 is split the same way:

- S3a, founded alone with no peers configured, on a machine with no leftovers: caught up.
  There is nobody else by its own configuration.
- S3b, founded alone with peers configured and none reached: may decide for itself (round
  three), and is not caught up (`waiting_for_peers`). Its reads say they may be behind.

So "a cluster of one is caught up" is withdrawn as written: an empty store that has merged
nothing never reads as whole to a host that holds state from before. Whether a machine has
leftovers is the host's to say; Dagda knows only that its own stores are new, and says that.

`caught_up` is held for each space (and, for objects, for each replica set once sets are
recorded), told to hosts as an event when gained and when lost, and carried on every read
answer.

Two more columns for Table A:

- O1, opening a space. Merged: may in every state, alone and at once, since the founding
  commit is a function of the options only; S18 `no: format_not_read` where this node does
  not read the form. Opened with other options than it was founded with: refused by name;
  none of the thirteen reasons fits, proposed `options_differ` (Q4). Decided: as D1,
  `not_founded` until a decided act founds it.
- C3, a commit asking a spread. May, reports, in every state that may C1; short is never a
  failure, and the host may answer its own client "not confirmed". S3: complete at one.
  S4: needs the other's copy to report two; the tie-break never counts toward a spread.
  S12, S14, S16: reports one copy, or those of its side.

A restored writer (S10; Ath, and the hosts' check: "found and given a new writer id before
heads merge"). What can be done, and where it stops:

- A restore that is known (an operator's act, or the node finds its record behind what it
  had accepted: replica.cpp:492-522) takes a new writer id before it writes. No fork.
- A whole older image, run with nothing to tell it so, reissues numbers until it meets
  another head. It cannot be found before that: nothing on the node differs from an honest
  node. At the meeting it is found: the walk that compares the two heads sees one writer's
  number issued twice (replica.cpp:2089-2153). The node whose writer it is turns its writer
  id there and then (2151), and the merge is told `fork` (space.h:132-135).
- At a fork Dagda's own keep-both merge trusts no clock: every dotted register of both
  sides is kept (register_map.cpp:969). Nothing is dropped silently.
- An owner's own merge is told only a yes or no today, and only if it asks
  (`Merge::reads_fork`). The walk already has the writer and the number in hand
  (2139-2145). Design line: hand the merge each forked writer and the lowest number found
  issued twice, so an owner drops nothing of that writer from that number on.
- Limit: the walk reads the history this node keeps. A fork older than that is not seen by
  this node (2135). How far back that is: not read.

Collection and an absent node (Ath):

- An absent node's hold does not stop collection among the nodes present: nothing may wait
  for every member. So an object can go on the cluster's side while an absent node's head
  still names it.
- What protects the object is on the absent node's side: its commit claimed the object on a
  copy it could reach, or was refused (A2, Q1). That copy returns with it, and repair
  spreads it again. This is the case for keeping A2's refusal: without it, a rename made
  while cut off from every copy names an object that may be gone when the node returns.
- A merge refuses nothing for an object this node does not hold (space.h:163-166), so a
  path can arrive before its bytes. Reads then follow R1 below.
- Two heads with no common ancestor are handed to the owner's merge. The ancestor is given
  only to a merge that asks for it and only where this node still holds it
  (exchange.cpp:1346-1349); a merge must be a function of the two heads alone.

R1, and a path that arrives before its bytes (Aonbharr):

- Today an object read answers "not found" only when every candidate was asked and every
  one said so, or no other node was ever a member; anything else is "try later"
  (distributed_store.cpp:3463-3469, 3484). Not read: whether a holder that is away is
  among the candidates.
- Model: three answers. Found. Not found: every member of the object's set answered none
  and each is caught up. `copies_unreachable`: anything else. An object read does not know
  what names an object, so the rule is stated on the set, not on paths. Design line to
  close the gap: a node that owes a claim for an object (it merged or made a commit naming
  it and reached no copy) never answers "not found" for it.

Reads hand the winner's stamp and node on every register (Fintan); as built. Reasons reach
hosts as distinct values, never as text to match: today some are text (`why` strings); the
register conflict kinds are values already (register_map.h:277-281).

Two names for knowing, and which keeps which (Dannan asked):

- `caught_up` keeps the meaning 0.9.0 gave it, which a host already relies on: behind no
  holder it hears now, and more than half heard. It is gained and lost as the node's
  contact changes.
- `arrived` is the new, latched one: since the node last joined, restarted from a copy,
  lost a store, began a merge of two clusters or was a stranger, it has merged from more
  than half of the set that is counted, by real count. It is lost only by one of those
  events. Everywhere above where this draft says a node "is not caught up" after such an
  event, read "has not arrived": collection (B2), "not found" (R1), S10, S11, S19 and S3b.
- Both are held for each space, told as events when gained and when lost, and carried on
  read answers. Nothing found and not arrived: the host answers "try again". Nothing found,
  arrived, not caught up: nothing as far as this node knows, and it may be behind.

Other points from the check:

- Spread is counted from the members that hold the space, recorded in the agreed list, not
  from all members. Agreed; it is the replica set of a space. Today every count is of the
  whole list (T9).
- R2 in S4 and S7 reads "may, may be behind", as in S12.
- R4, a local read of decided data: may in every state that holds it, and says it may be
  behind; the strict read is D1.
- A node away longer than the tombstone window. The per-writer marks, never removed, tell
  "seen and removed" from "never seen" for good: a register whose number the head's clock
  covers and which the head no longer holds was seen and is not merged again, with or
  without a tombstone, after any absence. Built for keep-both (register_map.cpp:969); not
  for later-write-wins, whose registers carry no writer and number today and so do come
  back (882-886): the delete design closes that. What is left is only a write the cluster
  never saw, made to a key the cluster removed meanwhile: after the window nothing says a
  remove ran beside it. One more thing is knowable with no tombstone and nobody asked: its
  lateness. An unseen register written longer ago than the window arrives after any remove
  beside it may have been dropped. Option for the maintainer: such a late arrival is marked
  on reads and told as an event, and a space may choose to hold late arrivals unsettled for
  the owner instead of taking them. It rests on the writer's wall clock.
- A merged "renew" (Lir): one host's ask, not folded in. It can be said in the model (the
  same version, the greater expiry kept at a merge, any later version winning), but three
  things are not worked through: a renew after the register has been dropped; one version
  held twice in a keep-both entry; and that it is a lease in merged data, which can never
  be exclusive. To the maintainer as an ask.

The expired register at a merge: now read (register_map.cpp:870-887; expiry is read only at
217-224, 1218 and 1334-1335, never in the merge).

- The merge does not look at expiry at all. It cannot read a clock: every node that merges
  the same two heads must make the same commit, so the merge is a function of the two heads
  alone (space.h:141-143). The design line "an expired register counts as absent at a
  merge" is therefore wrong as written and is withdrawn.
- Later-write-wins, a fault of ours as built: where both sides hold the key the greater
  stamp wins, expired or not (883); where one side holds it, it is adopted (885). So an
  older live write W meeting an expired register E with a greater stamp is dropped on a
  node that still holds E, and adopted on a node that has already dropped E. The cluster
  still comes to one answer, but which one (W back, or the key empty) depends on which
  node dropped E first. T13.
- Keep-both: no such fault in what is read. W is unseen and is kept, beside E or alone, and
  a read answers only what has not expired, so the key reads W either way.
- Design line in its place: expiry at a merge is judged against a time the two heads
  carry, the greater of their highest stamps, never against the node's clock. An expired
  register by that time is absent in the merge, on every node alike. It needs clock stamps
  (counted stamps carry no time).

The fork, corrected after Ath's reading (2026-12-25):

- Correction. The walk that finds a fork, and the turn of the writer id it makes, run only
  for a merge that says it reads the fork (exchange.cpp:1357: `merge.reads_fork() &&
  local.forked(...)`). For an owner's merge that does not ask, only the known-restore rules
  remain (replica.cpp:492-522). So "the node turns its writer id when heads meet" is true
  of Dagda's own keep-both merge and false of an owner's merge that does not ask. T14.
- Design lines, replacing the one above:
  1. Finding a fork and turning the writer id never depend on what the owner's merge reads.
     The walk is made for every merge. Its cost is the reason it is not made today, and is
     to be measured.
  2. The merge is handed every forked writer of either side, each with the lowest number
     found issued twice.
  3. "Cannot tell" is its own answer, for each writer and for the whole: the walk stops at
     the oldest history this node keeps (replica.cpp:2135), which can hide the true lowest
     number or the fork itself.
  4. Nodes keep different lengths of history, so two nodes can answer differently and make
     different merge commits. That is already so of today's yes-or-no, as it is of the
     ancestor (space.h:145-150). The promise that makes it settle: a fork once found is
     written into the merged head, on the writer's entry in the head's clock (the writer
     and the number), and joined at every later merge as the clock is. From then on it is
     read from the heads alone, the same on every node, including nodes that could not
     have found it. It adds no entry: a forked writer is already in the clock.

Q1 restated (Ath reads the refusal as a merged write refused for a partition, against rules
2 and 5). Two ways, for the maintainer:

- Refuse (as built): a commit that names an object of which this node reaches no copy
  fails at once, `copies_unreachable`. No path ever names data that is gone; a rename made
  while cut off from every copy fails.
- Accept and report: the commit stands, marked, with its claim owed. If the object was
  collected meanwhile, the path returns naming data nobody holds; once this node has
  arrived and every member of the set answers none, that is told as its own answer and
  event ("named, and gone"), never as "not found" and never silently. This is the reading
  that meets rules 2, 3 and 5 as written. Its price is a file that can return without its
  data. Owed claims must then have no bound that refuses commits (today 262,144, T-notes).

## Round ten (2026-12-25), folded in

Late return: "never merged blind; the host decides".

- A node away longer than a space's delete-marker window, or restored from an old copy,
  rejoins as not arrived. The window is the space's stated, settable limit (it exists: the
  tombstone window, 30 days unless the space says otherwise). Whether a member is past it
  is read from the agreed list's record of when that member last merged, the cluster's
  time and not the writer's.
- What such a node holds is sorted by the head's clock, as for any node: a register the
  cluster had seen is not merged again and is not handed to anybody. Only what the cluster
  never saw is late.
- The late registers are not merged. The returning node's old head is set aside as a late
  head; Dagda works out what it holds that the cluster's head does not, and hands each to
  the host marked late (the key, the register, its stamp and node). For a space with an
  owner's merge, they go to that merge, marked. For a register space the host answers each:
  take it (it is written as an ordinary write now, under the node's new writer id), or
  drop it. In a keep-both space the host may instead have them placed in the entry as
  unsettled siblings, marked late, to settle as any other.
- The late head is kept until the host has answered all of it: keep, drop or ask. Round
  ten: "Dannan and Dagda throw nothing away. Nothing deleted reappears unless a host says
  so." So Dagda never ends a late head by age or by count; only the host's answers or an
  operator's act end it. A host that never answers holds that disk for good, so the node
  reports as an event, and in its figures, how much it holds unanswered and since when.
- S10 and S17 change: C1 and C2 stay "may" (new writes go under a new writer id), and a
  new cell says what was held from before is "handed to the host, late" once past the
  window, "merges" within it.

"If-Match: *" is an own-state guard (merged); a real tag is decided. Dagda has no guard
that says "the key holds something live, whatever it is": the three guards are settling,
unsettled and tombstoned (B2). It would be a fourth, judged on this node's entry alone.
Not built. `RegisterExpect::at` with a real version is the caller's condition, decided (B1).

One commit over both kinds is decided as a whole, all or nothing (Table B, a new line). A
Dagda commit writes one space; nothing commits across two spaces today. So a commit over a
decided space and a merged space is the host's transaction, and Dagda's part is: the
decided step carries the merged writes with it, and they are written when it is decided,
on a majority, or not at all. A commit across spaces as one Dagda act is not designed.

A name held on both sides when two clusters merge (the staying side keeps it; the
yielder's is kept whole under a marked name): for spaces, the yielding side's space of the
same name merges where both were opened with the same options; where they were not
(`options_differ`), it is this ruling's case, and the yielder's space is kept whole under
the marked name for the host. Nothing renames a space today.

## A condition on a whole set (Aonbharr; Lugh's names and Epona's handles the same)

In a decided space (B1) every commit is one agreed step from a named head. Two forms follow,
neither built:

- The name is the key. A unique name is written as its own key, expecting it absent. The
  condition is on one key, so two different names never contend, and one commit can carry
  several such keys, all or nothing (a rename: remove the old name's key at the version
  read, put the new name's key expecting it absent). A rule on how names compare (case,
  width) goes into how the key is formed. This is the intended form for uniqueness.
- The head is the condition. A commit names the head it was checked against and is refused
  if the space has moved since. It carries any rule over the whole set (a count, a rule
  that is not key-shaped), at the price that every writer to the space contends with every
  other. The fallback, for sets that change rarely.

Today a condition names one key only (`RegisterExpect`), in a merged space, checked on this
node alone. No commit names a head as its condition, as far as read.

## Round eleven (2026-12-26), folded in

Q1 is ruled: "Accept, and report 'named, and gone'."

- C1 and C2 lose their one refusal (A2): a commit naming an object of which this node
  reaches no copy is accepted, marked, with its claim owed. Today it is refused
  (space.cpp:702-713). T15.
- If the object was collected meanwhile, the register returns with its name and no data.
  Once this node has arrived and every member of the object's set answers none, a read of
  the object answers `named_and_gone` (a fourteenth reason, proposed name), and the node
  tells it as an event. Never "not found", never silent. Until then the answer is
  `copies_unreachable`.
- The bound on owed claims goes (262,144 today, at which commits are refused,
  spaces.cpp:57-62). Owed claims are then settled by comparing everything with the member
  when it is reached, not by a list that can fill.

A wrong clock never refuses. One path with the late return, two causes.

- A register arriving at a merge stamped further ahead than the bound does not win by its
  stamp, and is handed to the host marked "clock out of bounds", set aside as a late
  register is. Design line: "ahead" is judged against times the two heads and the agreed
  list carry, never the merging node's clock, so every node judges alike (the merge is a
  function of the two heads). The set-aside matters for a second reason: a far-ahead stamp
  taken into a head drags every later stamp in the space ahead with it.
- A node that finds its own clock beyond the bound stamps with the cluster's time. Not
  read: what today's stamp floor and clock checks do with a stamp far ahead.

The guards of a merged write, judged on this node's own entry and never for want of other
nodes (rounds nine to eleven):

| Guard | Says | Built |
|---|---|---|
| unsettled | the key holds more than one register: settle it | yes |
| tombstoned | this space never writes a removed key again | yes |
| settling | this write replaces exactly these registers, which this node showed me | yes |
| held-version | this node still holds the version you saw | yes, as `RegisterExpect::at`, under a condition's name |
| holds something live | the key is not empty here (If-Match: *) | no |
| holds nothing here | the key is empty here (round nine's EEXIST); my reading, to confirm | yes, as `RegisterExpect::absent`, under a condition's name |

So B1 changes once more: a merged space refuses nothing of these; what it cannot give is
the promise "nobody else changed it". The names must say which is which: in a merged space
they are guards and are named as guards; `at` and `absent` as conditions belong to a
decided space only. A real tag on the wire always means the decided form.

"Each host says, per object, which kind it is" (round eleven, ruling 1). In Dagda the kind
belongs to the space, not to the key: a space is decided or merged as a whole (B1). So a
host with objects of both kinds keeps them in two spaces, and a write that must change both
is the host's transaction, decided as a whole (round ten, ruling 4). A kind per key inside
one space is not designed and is not proposed.

## The wrong clock: today's code, now read (2026-12-26; read, not run; stack branch)

A register space is stamped one of two ways. With no hybrid clock given (a counter), a
stamp is one more than the highest the head has carried; it is not a time, nothing is
judged, and every head is admitted. With a hybrid clock given, two things differ from
round eleven's ruling 4. T16.

- A node whose own clock is out of bounds refuses its own writes: the commit throws
  `ClockOutOfBounds` (register_map.cpp:728-733; the test is heads_register_map_test.cpp:
  852-853). Ruled: never refuse; stamp with the cluster's time and tell the operator.
- A peer's head whose highest stamp is beyond the bound is refused whole, not merged, and
  offered again later (register_map.cpp:737-743, wired at 1607; spaces.cpp:447). So one
  far-ahead write holds back every other write in that head for as long as it is ahead,
  and "ahead" is judged against the receiving node's own clock, so nodes can differ on it.
  Ruled: that one write does not win by its stamp and is handed to the host; the rest
  merges. Design line: the bound is judged per register, from what the heads and the
  agreed list carry.

The whole-head refusal is what keeps a far-ahead stamp from dragging the space's later
stamps ahead today (`next_stamp` takes the greater of the clock and the head's highest).
Setting the one register aside, out of the head, keeps that.

## R1 restated: the four answers of an object read (the hosts' common need under round eleven)

This replaces "Model: three answers" above. Anghammarad, Ath, Fintan and Ilmarinen all
depend on telling "gone for good" from "no copy in reach now".

| Answer | Means | Given when | Final |
|---|---|---|---|
| found | the bytes | this node holds a copy, or reached a holder | yes |
| `copies_unreachable` | no copy in reach now; ask again | anything not covered by the other three; names who was not heard | no |
| not found | no member holds it and nothing here names it | this node has arrived, every member of the object's set answered none and each has arrived, and this node owes no claim for it | yes |
| `named_and_gone` | something names it and no member holds it | as "not found", but this node owes a claim for it, or the read came through a name (a register's reference) | yes |

By state:

| The reading node | A copy here | No copy here |
|---|---|---|
| alone, or cut off from any member of the object's set | found | `copies_unreachable` |
| not arrived (S10, S11, S17, S19, S3b) | found | found from a holder, else `copies_unreachable`; never a final "none" |
| one member of the set away, the rest answer none | found | `copies_unreachable`, naming the member; final only when it returns and answers, or is retired |
| every member of the set heard and arrived, all answer none | (cannot be) | not found, or `named_and_gone` |

- A final "none" needs every member of the object's set, not a majority: a copy may sit on
  the one member not heard. That is an answer, not an operation refused, and it does not
  wait for ever: a silent member is retired by a majority after `dead_after` (round one),
  and leaves the set. So "gone" can come later than the loss by up to that time. Stated
  against rule 6 ("nothing may require all members") for the maintainer to see.
- A final "none" can be undone one way only: a retired node that returns holding the bytes
  is a late return, and what it holds goes to the host marked late (round ten). Nothing
  comes back by itself.
- Evidence: every answer but "found" from this node's own disk names the members asked and
  what each said. `named_and_gone` is also told as an event, once, when a claim this node
  owes turns final.
- Today: two answers besides found, "not found" and "try later"
  (distributed_store.cpp:3463-3469, 3484); no owed-claim rule, no `arrived`, no
  `named_and_gone`. Not read: whether a holder that is away is among the candidates asked.

Now read (2026-12-26; read, not run): who an object read asks. T17.

- The candidates come from Dannan's `active()` list narrowed to nodes with the extents
  advert (distributed_store.cpp:900-904, 3407-3413, 3449-3461; dannan/node.cpp:207-213).
  `active()` is "self first, then every node heard of within dead_after"
  (dannan/membership/membership.h:143). A member silent longer than that is not asked.
- "Not found" is given when at least one candidate was asked and every one asked said
  absent (3469, 3548-3551). A candidate that does not reply spoils it, so within
  `dead_after` an away holder gives "try later", correctly.
- So past `dead_after` a holder that is away is not counted at all: a node with at least
  one other storing node in reach answers "not found" for an object whose only copies are
  on members it has not heard for longer than `dead_after`. A cut-off group of two or more
  does this for everything held only on the other side. A node quite alone does not (no one
  asked, and it knows others were members: "try later").
- The model's row closes it: the set asked is the agreed members of the object's set, not
  the nodes heard lately; a member not heard makes the answer `copies_unreachable` until
  it answers or is retired.
- 0.8.6 (the tag, 905cb87f1; read, not run): the same. Candidates from `placement()` and
  then `active()` peers without the advert (distributed_store.cpp:839-844, 2786-2792,
  2818-2831); "not found" when at least one was asked and every one asked said absent
  (2835, 2906). 0.8.6 links Dannan 0.14.x (debian/control:8-9); that Dannan's
  `placement()` ranking `active()` only is read at Dannan's develop, not at 0.14.2.

## Round twelve (2026-12-26): an identity beneath every name, for spaces

Ruled: an identity beneath every named thing, made when it is created; stored data keyed by
it; two things of one name founded apart never merge by accident. For spaces: the name
alone no longer says two spaces are one. Only a space of the same identity merges.

One constraint decides the form. Inside one cluster a first write is never refused and
merges as concurrent (round seven): two cut-off members may each write first to the same
space name, and those must be one space. So a space's identity cannot be a random value
made by whichever node writes first; that would make two identities in one cluster, and
only a decided act could prevent it, which rules 1 to 3 forbid for a first write.

Design line: a space's identity is the identity of the cluster it was created in, with its
domain and name. Nothing is made at the first write, so nothing has to be agreed.

- One cluster, split and healed: the same cluster identity, so the same space; it merges.
- Two clusters founded apart: different cluster identities, so different spaces under one
  name. At a merge of clusters the staying side's keeps the name; the yielder's is kept
  whole, shown under the marked name, never merged in. This replaces both of round ten's
  cases (same options, and `options_differ` across clusters): neither merges.
  `options_differ` remains only inside one cluster.
- A space created after the clusters merged takes the staying cluster's identity. The
  yielder's spaces keep the yielder's for good; that is how they are known.
- "Join" by an administrator (round ten, ruling 3) is a host's act over the two spaces, not
  a store merge: the kept space's registers are handed to the host as a late return is.

For the store's keys this is not awkward; it removes a rename. If a space's records are
keyed by its identity and not by its name, the yielder's space lies beside the staying one
with nothing moved, and the marked name is only how it is shown. What it costs: the space's
identity in the key of every head and history record, on the wire in every exchange, and in
what a host opens a space by (the name means the staying cluster's unless the identity is
given). A layout change; 0.9.0's layout is not released, so it would ride that. Objects
are unaffected: they are keyed by their content within a domain, and equal bytes are one
object whichever cluster wrote them.

It rests on Dannan: a cluster identity made when one node founds, recorded in the agreed
list, and the yielder's identity kept on record after a merge.

Not designed: a space that ended and is made again under the same name in one cluster. It
has the same identity by this line, so writes from before its end that arrive late must be
told apart some other way (a generation carried in the head; not thought through). Not
read: how head and history records are keyed on disk today.

## Round thirteen (2026-12-26), and the fork rows under round twelve

Late data's end is ruled: "the host answers, else an operator". A late head (and a register
set aside for its clock) is held until the host answers each item. Unanswered past a stated
time, settable per space, it is handed to an operator; the node reports how much it holds
and since when. Never dropped by age alone. This settles the open line under round ten.

A forced side takes its own line identity (Dannan). For spaces, with one addition:

- Within one line, one name is one space. A first write made holding no head is already
  marked as made without the others' heads (round seven); its identity is provisional until
  the node meets its own line's holders. If any of them holds the name under an identity
  from before the fork, the write joins that space; if none does, the space is the new
  line's.
- So after a force retire: a space that existed before the fork, and that a member of
  each side holds, keeps one identity on both sides and merges when they meet. A name first
  written after the fork on each side is two spaces, kept apart. A space from before the
  fork held by no member of the forced side is, to that side, a thing it never saw: a new
  write of that name there is the new line's, and the two are kept apart. That is the
  ruling's intent (a name never merges by accident), stated so it is not a surprise.

A name fixed by an outside protocol (a DNS zone): the named exception, merged item by item,
both sides' secrets valid, a doubly changed item kept both ways.

- The merge itself needs nothing new. It is the space's merge over two heads with no
  common ancestor: a key on one side only is taken, a key on both is kept both ways as
  unsettled siblings, a removal on one side does not remove what it never saw. Writer ids
  are random for each node and space, so the two sides' clocks cannot collide.
- It needs the space to be keep-both, or to have an owner's merge (which is handed the two
  heads and no ancestor). A later-write-wins space cannot do it: one side wins by stamp and
  the other is lost.
- What is new is the act: a host asks that the space of identity X be joined into the space
  of identity Y. The join is recorded in Y's head (X, and the head of X taken), so every
  node that later meets a head of X merges it too, and two members asked while cut off
  make the same join. Equal values on both sides should fold to one, not two siblings;
  a detail of the merge, not designed.

## Round fourteen (2026-12-26), folded in

Founded over its existing stores. From what I know of the layouts, not read again for this:
nothing in a released store is unreadable forward, and four things need a stated rule.

- Spaces carry no identity. They take the founding identity made by the operator's act. If
  the identity goes into record keys, that is a rewrite in place, which must not need twice
  the storage (the rule dagda-migrate already works to).
- Released registers carry no writer and number (keep-both and the head's clock are 0.9.0,
  unreleased). A register without them stays valid and is compared by stamp and node as
  now. Nodes must not each stamp them at founding: the same register would take different
  marks on different nodes and look like two writes. The delete rule cannot cover them: a
  removal of a register from before founding is covered only while its tombstone stands.
- Placement. If the first agreed list records each member's storing advert and capacity as
  they were, the sets computed are those of today with every node live, and nothing moves.
  To be proved on the copy, by counting what repair wants to move after founding.
- Leases lapse at the stop; no lease record is carried over.

Objects are content-addressed and unaffected. To read before the table review: which
layout each release from 0.5.0 wrote, and whether released tombstones carry their age.

Stores lost, against founded with nothing yet. The mark of what a node has held must not
live in the store it describes. Dannan's own state is the right place. Dagda's part: each
store directory takes an identity when it is made; Dagda tells Dannan each directory and
each space identity it comes to hold; at start a recorded one that is missing is "stores
lost" for exactly that directory or space, with the named reason, and the rest serve. A
node of several disks that loses one is the case this must get right.

A held retire (ruling 4): the held member stays in every set, so a final "none" (R1) and
collection wait for the hold as well as for `dead_after`.

Q2, worded for the maintainer. On 2026-12-21 the choice was "present nodes answer": an
object nobody refers to goes when every node present says so. Round eleven then ruled that
a cut-off commit may name data it cannot reach. Together: side A accepts a commit naming an
object whose only copies are on side B; B sees no reference and collects it; the data is
lost ("named, and gone") though nothing failed. Two ways:

- Every member answers (recommended): a node drops an unreferenced object only when it has
  arrived and every member of the agreed list has answered that it refers to none, or has
  been retired. A cut-off group collects nothing. Price: one member away holds collection
  back until it returns or is retired; disk is not freed meanwhile; no data is lost.
- Present nodes answer (as chosen): a cut-off group collects on its own. Price: the loss
  above, reported, never silent.

## Round fifteen (2026-12-26), and Q4 and Q5 worded

Q3 is answered: a majority is of the members that hold the thing, so a lease counts its
register's set.

The lease holder's fence, stated on Dagda's side (two parts):

- The holder stops by its own elapsed time, measured from before it asked, and earlier
  than the others may grant again. It never trusts a wall clock for this, and a holder cut
  off from its set stops being the holder without being told.
- A lease's number never goes back, even when a set is re-formed without the lost
  holders' decisions (ruling 2): the survivors cannot know the highest number the lost
  granted, so the number carries the set's formation in its high part, and a re-formed
  set's first grant is above anything the old set could have given. Whatever a holder
  touches checks the number (the fence that exists today, `EpochFence`).

Q4, worded for the maintainer, in two parts.

(a) Two members of one cluster open one space with different options (keep-both against
later-write-wins, another delete window). Opening needs no majority, so both can happen.
- One side's options stand, chosen from the two heads alone (the earlier founding write
  by stamp and node); the other side's writes are handed to the host marked "options
  differ", as late data is, and that node is told `options_differ` when it next opens the
  space. Recommended: the same shape as every other ruling here; nothing lost, nothing
  merged blind.
- Or: neither merges and both are held until an operator chooses.

(b) A space opened with no merge at all (today its heads are simply never reconciled).
- Every space says its kind when opened: merged, naming its merge, or decided. A space
  naming neither is refused at open. A space of this sort in an existing store becomes
  decided at founding, the only kind that keeps what it had: one head. Recommended.
- Or: a space with no merge is taken to be decided without saying so. A host that never
  chose would then find its writes refused when cut off.

Q5, worded for the maintainer. To tell "seen and removed" from "never seen", a space's
head keeps one mark for each writer that ever wrote to it. A node takes a new writer id at
every restore and every new incarnation, marks are never removed, and at 65,536 the space
can take no new writer. That is growth with no removal under a hard limit.
- A finished writer's mark is dropped once every member of the set has merged past its
  last write or been retired. Anything that later arrives from a dropped writer cannot be
  told from a removed write, so it is late data and goes to the host. No limit that
  refuses. Recommended.
- Or: marks are kept for good and the limit raised; 24 bytes a writer in every head, and
  a refusal at the limit.

## Rounds sixteen and seventeen (2026-12-26): ruled as recommended

- Collection (Q2): "When every member answered or was retired", replacing the 2026-12-21
  choice of present nodes. A cut-off group collects nothing.
- The boundary: "In Dagda, on Dannan's engine". Dagda holds decided spaces beside merged
  ones; a host sees one store, a kind for each space, and one commit over both kinds.
  New work this names for Dagda: decided spaces themselves, and a commit across a decided
  and a merged space as one act, decided as a whole. Neither exists.
- A unique name inside one cluster: accept now, confirm when decided; the loser kept whole
  under a marked name.
- Q4a: one side's settings stand (the earlier opening, from the two heads alone).
- Q4b: a space must say its kind; old no-merge spaces become decided at founding.
- Q5: a finished writer's mark is dropped once all have merged past it or been retired.

Dagda's answer for the maintainer against rounds one to seventeen: no objection.

Proposed, for the one thing neither half has designed (a space ended and made again under
one name): ending a space is a decided act. It destroys, it is rare, and it is the kind of
operation that must involve a majority. The agreed record of the end carries a count for
that name; the space's identity is the cluster's identity, its domain, its name and that
count. A write made cut off, under the count the node last knew, that arrives after the
end is late data and goes to the host. A cut-off node cannot end a space and is told so
by name.

## Round eighteen, what an old store carries (read), and the check of the joins (2026-12-26)

Round eighteen, ruled as proposed: ending a whole space is decided; the agreed record of
the end carries a count for that name; a space's identity is the cluster's identity, its
domain, its name and that count. Deleting items inside a space stays merged.

The maintainer's order, relayed by LDC the same day: "No questions to me, all to Dannan".

### What a released store carries (tag 0.8.6, read, not run)

- One layout, v19: `docs/migration.md` 3, and the labels `dagda/heads/19` and
  `dagda/seed/19` (`dagda/heads/sealed_file.cpp` 53-57). The changelog records no layout
  change. Read at 0.8.6 only; not checked release by release from 0.5.0.
- A space's id is SHA-256("dagda/space/1", domain id, name) (`sealed_file.cpp` 39-45).
  It is the directory name, `<state>/heads/<id>` (47), and it is in the associated data
  of every sealed file of the space (53-57). So taking the founding identity and the
  ended count into the id is a rename of the directory and a move of each sealed head
  file's tag, in place, a file at a time. Never twice the store.
- Objects are sealed under the domain and the object id alone (`docs/migration.md` 6-7):
  no space in it, so no object is touched.
- A released register carries flags, stamp, node, the time it was written, an optional
  expiry and its value (`dagda/heads/register_map.cpp` 60-81). So a released tombstone
  carries its age, and "dropped by age" covers old tombstones. It carries no writer and
  number, as said in round fourteen.
- Not read: whether the register record changed between 0.5.0 and 0.8.6.

### The joins with Dannan's draft 2

They hold, with five points.

1. Who decides an end. The count lives in the agreed list, so an end is one decided
   change over two sets: the space's own set and the list, a deciding half of each
   (round fifteen's rule for a change over several sets). That also keeps the count from
   going back when the space's set is re-formed. For a space with no placement the set
   is the members recorded as running and storing Dagda for that domain, never members
   that run Dannan alone.
2. The unit counted is the space, not the key. A space is one head, held whole by each
   of its holders, and its kind is the space's. "The space's identity and key" reads, for
   Dagda's spaces, as the space's identity. A space held everywhere has a replica count
   of "all who store".
3. Objects. An object's set is placement at a list version, but its copies stay with the
   old holders until repair moves them, and an object's set has no formation or arrival
   of its own. So a final "none" (R1) from the set at the newest version alone would be
   the false "not found" again after any change of placement. Rule: until every storing
   member has reported its repair complete for the list's current placement, a final
   "none" needs every storing member's answer (or its retire); after that, the object's
   set is enough. Needed in the list beside "last merged": for each storing member, the
   list version its repair is complete for. For objects, `set_moving` is "the current
   placement is not yet repaired by all".
4. The fence and leases. The voting fence's time plus the longest lease term a space
   allows must be shorter than `dead_after`, so no lease outlives the point at which its
   set may be re-formed. The lease number's high part is the set's formation.
5. Small ones. An ended space's identity leaves the held mark at the end, or a clean
   node reports `stores_lost` for it. `options_differ` is both a reason (the open with
   the losing options is refused) and a mark (on the writes handed to the host).
   `no_merge_given` now means "no kind given" (round seventeen, Q4b).

A local read of decided data, possibly behind and marked: taken as Dagda's column.

T17 and the stop, put to Dannan under "all to Dannan": recommended that it waits for the
model. The mend is D14, which needs the agreed list; without the list a node does not
know the members it has not heard, so no smaller mend on 0.8.6 would be true.

## After the check of the joins (2026-12-26): the repair record, a key moved between kinds, round twenty

All five points are agreed by Dannan. T17: the stop does not lift for it; the false "not
found" stays live in released 0.8.6 until the model is built, and Dannan tells the
maintainer so plainly.

### The repair record (Dagda's own space)

Dannan gives a placement version: the last list version that changed anything placement
reads. Dagda keeps, in a merged space of its own held by all who store, one key for each
storing member and its incarnation, written only by that member: the placement version
its repair is complete for. "Complete for v" means: every object this member holds is
held, confirmed, by a member of its set at v. Until every storing member's record reads
the current placement version, a final "none" needs every storing member's answer or its
retire.

- A node reading the record behind errs only towards asking everyone: safe.
- A record under an older incarnation counts as not complete (a store lost since).
- A member cut off cannot confirm, so it cannot report complete: safe.
- The record is bounded by the list: a key whose member is retired, or whose incarnation
  is replaced, is removed by whoever sees it. No growth without removal.

### A key moved from a merged space to a decided one (Mimir)

Yes: it is one commit over both kinds, decided as a whole, and Dagda's to carry (a remove
in the merged space, a create in the decided space, both or neither; a cut-off node is
refused `no_majority`). One thing the host must know. The remove in the merged space
covers only what the cluster had seen. A write to that key made cut off, which the
cluster had not seen, arrives later by the ordinary rule:

- in a keep-both space it stands as a sibling beside the remove, which carries where the
  key went, and the host's merge settles it (it can replay it as a decided command);
- in a later-write-wins space it either loses silently or brings the merged key back
  silently.

So a space whose keys can move to decided should be keep-both. The remove's mark says
"moved, to this space", readable by the host's merge.

### Round twenty

Cluster, domain and name identify spaces only; a thing a host makes by an explicit act
takes a random identity at creation, its name an attribute. No change to this half. One
line of guidance follows from it: a host that gives each of its things a space of its
own names the space by the thing's identity, never by its human name; otherwise two
things of one name made apart inside one cluster are one space, by round twelve.

### Round nineteen, and Dagda's answer to rounds eighteen to twenty

Round nineteen: "Merged; the old value is the node's own guard." A version an outside
protocol forces on every call is judged on what the node holds, and the write is merged;
a thing moved on both sides of a cut is kept both ways and reported as a conflict to
settle. For Dagda this is the held-version guard, already in the six-guard table. "Kept
both ways" holds only in a keep-both space: in a later-write-wins space two guarded
writes on two cut-off sides leave one winner by stamp and nothing to settle. A host
relying on round nineteen opens that space as keep-both.

Dagda's answer, sent to LDC: no objection to rounds eighteen, nineteen and twenty.

### Round twenty-one, and Dagda's answer to rounds one to twenty-one

Round twenty-one: a cut-off node may accept a plain add to a list or set that became
decided only through pops; the element joins after what the majority holds; keys written
under a condition or by a script stay strict. (And a product rule of Aonbharr's.) On
Dagda the kind is the space's, so the cut-off add is a merged write in the merged space,
standing beside the "moved to decided" mark when the two meet, and the host replays it
as a decided command. The merged space must be keep-both. No change to this half.

Dagda's answer, sent to LDC: no objection, rounds one to twenty-one.

## Dagda's check of the consolidated design, draft 3 (2026-12-26)

Of `2026-12-26-cluster-design.md` in Dannan's tree, read whole. Nothing here is built or
run. "Breaks" means the design as written gives a wrong or unbounded result on Dagda's
side; each has the change that would remove it. B1 to B8 are the breaks; the rest holds.

### 1. Section 10, line by line

Every line holds as written, with one correction of my own wording and one thing missing.

- My wording "running and storing". The list's "stores or not" is about objects. A space
  is held by members that hold heads, which may be more than those that store objects.
  Sets of spaces, cleanup's "every member" and the repair record's holders count members
  that hold heads; object placement counts those that store. The list needs both facts
  for Dagda, or "stores" stated for each. A space whose merge is a host's own code can be
  held only where that code runs: it names that as a capability needed, which `place`
  already takes. (Not read in today's code: which nodes hold a space with no host on
  them.)
- B1, missing: rounds twenty-two and twenty-three, kind (3). A condition decided by a
  majority on a thing whose plain changes stay merged is a third operation on Dagda and
  is in neither half. My half says conditions live only in decided spaces; that is now
  wrong for these calls. What it is on Dagda: a write to a merged space whose condition
  is judged by one round among a deciding half of the space's set, each member answering
  from the register it holds, the write then applied as an ordinary merged write at the
  members that accept. Two such writes are ordered by the round; a plain write is not,
  and merges later ("held as far as a majority had seen"). Needed from the engine: a
  round over a set in which the value read and written at each member is Dagda's own
  register and the engine keeps only the ballot. Needed in 4.7: a merged space has a set
  and formations too, and for it "seeded" is `arrived` (merged from a deciding half of
  the old formation); no value is written by a round. The ballot is kept for a space,
  not a key, or it grows with keys. "Kept both ways and reported" for the late plain
  change needs a keep-both space, as before.

### 2. Sets and formations (4.7)

Holds for decided spaces, for objects and for "gone for good", with three points.

- B2, a hold's reach. A held retire has no time limit and keeps the member in every set
  it sits in. As written, one host's hold on member X stops, for every host: the re-form
  of every set X sits in (case b waits for X's retire), every final "none" X could
  answer, and all cleanup in the cluster (cleanup waits for every member). One host's
  reason then stops another host's decided data and stops disk being freed everywhere,
  for as long as the hold stands. Change: a hold names what it protects (on Dagda, the
  spaces) and keeps X's seat only there; elsewhere X counts as given up, and what X
  brings back is late data. This is a question for the maintainer, because round
  fourteen's reading is that a held member stays in the set.
- B3, the repair record, my own rule. "Complete for v" was a statement about a moment. A
  member that later keeps a copy its set has not confirmed (a write accepted while cut
  off) makes it false, and a reader holding the reference would get a final "named, and
  gone" from the set alone. Change, Dagda's to carry: a member lowers its own mark
  before it keeps such a copy, and the record space is exchanged before any other space
  with a peer, so whoever holds a reference holds a mark at least as new.
- The unit of a round. Membership and formation by the space is right. If the round is
  by the space as well, every decided commit to one space waits in one line. Please say
  whether a round may be finer (a key or a group of keys) under one formation; a commit
  over several keys of one space is then one round at the same members.
- B4, what a member must hold before it accepts. A decided space's value is its head,
  which names a tree held as objects. A member must hold the tree before it accepts the
  head, or a decision can name data only the proposer holds, and "how many nodes hold
  the result" is untrue. Needed in the contract: a check supplied by the set's owner,
  run at each member before it accepts; and the engine's kept state for a set written
  through a store Dagda supplies, since Dannan stores nothing of a host's.

A join on every list change opens a new formation of every space held by all. The
opener's rule that a formation which never opened is passed over keeps this to one move
per space however many nodes joined meanwhile: holds.

### 3. The placement version (4.1)

Holds, with two conditions.

- B5. A node whose clock ran ahead "takes a new incarnation" (4.12), and an
  `incarnation` record is one placement reads. So a clock fault on one node gives it new
  seats in every set, moves the placement version and restarts repair. Its stores and
  its votes are sound; only its stamps are not. Change: the clock is its own subject of
  an incarnation, which placement does not read; Dagda gives the node new writer ids.
- Capacity must be the size offered, changed by an operator's act, never free space, or
  sets move at the pace of data.

The repair record is keyed by member, node incarnation and Dagda's incarnation.

### 4. The held mark and incarnations (4.8)

Holds, with two changes.

- B6. The stamp is rewritten in both places at each start. A stop between the two
  writes leaves them different, and a sound store is then `stores_lost` and given up.
  Change: the store keeps the last two stamps and either matches. Dagda writes the stamp
  inside its store; Dannan hands it over.
- B7. A store directory that is absent (a disk not mounted, an I/O error) is treated as
  lost, and with peers in reach the node proposes a new incarnation at once, which gives
  the seat up for good; when the disk appears its data is late. Change: two states. A
  directory present and writable without the recorded stamp is `stores_lost`. A
  directory that cannot be reached is "store not available": the node does not vote in
  its sets, says so, keeps the seat, and it ends by the store's return or an operator's
  act that makes it lost.

A new incarnation of Dagda takes new writer ids and resets every record I keep for a
member: holds.

### 5. Two lines meeting (4.9)

"Nothing decided is dropped" holds. "Nothing needs putting again" does not, and one
sentence contradicts another.

- B8. Hosts open the same well-known names in every cluster, so at a merge nearly every
  space of the yielding line has a namesake. As written, each is "two things", the
  yielder's under a marked name; and also "merged spaces merge by their rules". Both
  cannot hold for a merged space with a namesake. Change: a space says at open what
  happens to it at a merge of lines: join by its merge rule (merged spaces only; the
  join act is then recorded without being asked for), or kept apart under a marked name.
  Dagda's own spaces (the repair record, the claims) join.
- For a decided space with a namesake the name resolves to the staying side's, and the
  yielder's is whole but inert under its marked name. So round one's hand-over is still
  needed: the host is handed each such space and its values, puts what it will into the
  staying space by decided commits, and ends the marked space.
- A space held by all is, after its move, held by every member of the staying line: the
  whole of the yielder's data is copied to each. Stated, not a break.

### 6. The value at the fork (4.10)

Dagda keeps it: the engine's kept state for Dagda's sets is in Dagda's store, and the
value at the fork is the space's head at the fork, held as a pinned version. It needs an
end: while pinned, everything it names is kept from cleanup, and a forced side whose
other side never returns would pin for ever. The end is the fork resolved, or an
operator's act that closes it.

### 7. Found-over (4.11)

Holds against the four rules, with three points.

- Each node moves its own stores to the founding identity when it takes the chain, not
  at the operator's act, and the move must resume after a stop part way.
- A space that becomes decided needs one first value, and old nodes may hold different
  heads for it. Rule: the head that descends from every other; if none does, the one
  with the greatest stamp and node stands and the others are handed to the host as late
  data. A node not there at the founding brings its head as late data.
- "Repair moves nothing" holds only if the placement function ranks as the released one
  does when given the same members.

### 8. Section 5

- Administrators and the sign-in method as hosts' decided data: holds. Dagda keeps no
  administrators of its own; an operator's act on Dagda is an act on a node.
- `space_ended` in the list for good: the pace is not low enough. Round eighteen's own
  examples (a mailbox store, a tenant, a repository store) end at users' pace, and a
  host that gives each thing a space ends one whenever a thing is removed; every member
  would keep every such record for ever. Change: the record of ends is a decided space
  of Dagda's, one for a domain, held by all who hold heads; an end is one commit over
  the space's own set and that one, and the list is not touched. A space says at open
  whether its name can be used again. If not (a name that is an identity) no count is
  kept, and the record of its end is dropped once every holder has merged past it or
  been retired. If so, a count is kept for the name.
- Late returns and the clock's bound are judged from what each holder last merged, for
  each space. Draft 3's list has no such field; Dagda keeps it with the space (it is
  the same record that drops a finished writer's mark). The list's `silent` time is
  advice only.

### 9. Section 11

1, 2, 3: right for Dagda (2 subject to B2). 5: answered above. 6: a node whose store is
already keyed to another line refuses to move it again. 7: not Dagda's.

4, the restore nobody announced. For merged data the harm would be writer numbers used
twice: the cluster has seen them, so the restored node's new writes are dropped as seen.
Dagda closes this without the vote count: a writer id lives for one run of the store. A
restored store starts, so it writes under a new id. The old id is finished at each stop,
and round seventeen's rule drops its mark. The gap then touches decided data only.

## Six joins from the hosts' answers on draft 3 (2026-12-26)

Dannan's six questions, answered. Nothing here is built or run. Two things above change
with these answers and are marked "replaces".

### J1. Round twenty-two: the conditional write and the majority read on a merged key

Dannan's outline holds: Dagda owns the operation; Dannan gives the deciding half, the
formation and the fence. One phase ("judge and hold") is not enough, for two reasons.

- Holders of merged data hold different values. If each judges on what it holds, two
  may pass and one fail for the same call. The condition is judged once, on the merge
  of what a deciding half holds ("everything the majority has seen").
- A conditional that fails to reach a deciding half must leave nothing behind. If
  members held its write on judging it, a refused write would still be at some of them
  and would spread by ordinary exchange.

So it is a round of the engine for the key, two steps:

1. Ask. Each member of the space's set, in the open formation and inside the fence,
   promises the round's number for the key and answers with the entry it holds (every
   sibling or the tombstone) and any conditional write it accepted and has not seen
   finished.
2. With a deciding half's answers the caller's node finishes an unfinished write first,
   if one shows. Then it merges the entries and judges the condition. Failed: the call
   is refused with the merged value as evidence. Passed: the write is offered under the
   same number; a member accepts unless it has promised a higher one. Accepted by a
   deciding half, the write is decided and each member applies it as an ordinary merged
   write, which then spreads to the other holders by ordinary exchange.

- Two conflicting conditionals cannot both pass: the later number refuses the earlier
  at the member they share, and the later asker sees the earlier write.
- The majority read is step 1 and the finishing of what is unfinished, with no write.
  So yes: the write's own change shows to the next such read and to the next
  conditional. A plain local read elsewhere shows it when it has merged.
- A plain change is never held up by this and is not ordered against it. In a keep-both
  space it shows as a sibling beside the conditional write and is reported. In a
  later-write-wins space the conditional write's stamp is above every stamp the
  majority held, and a cut-off change with a later stamp still wins when it arrives:
  the promise is exactly "as far as a majority had seen".
- A cut-off node refuses this one call with `no_majority`, naming the set.
- Replaces "the ballot is kept for a space" in B1. The promised number and an
  unfinished write live in the key's own entry, only for keys that have taken such a
  call, and go when the entry goes. No growth without removal.
- Needed in 4.7 (as B1): a merged space that takes these calls has a set and formations;
  a new member or a new incarnation does not answer step 1 until it has `arrived`
  (merged from a deciding half of the formation before), or a decided conditional
  write could be forgotten.
- Mimir's key that "turns decided" is not this: it is the key moved from a merged space
  to a decided one, the commit over both kinds already agreed.

### J2. The join act and what surrounds it

All four are Dagda's; Dannan supplies the merge event (merge id, both line ids, which
stays). What a host calls (names are proposals):

- At open, a space says `at_line_merge`: `join` (merged spaces only) or `keep_apart`
  (the only choice for a decided space). This is B8's change. `options_differ` covers
  two sides that said different things.
- `open(domain, name, ...)` answers with the space's identity. `open_identity(identity)`
  opens exactly that space whatever its name now means, and answers "ended" for one
  that has ended.
- `namesakes(merge id)` lists, for a domain: the name, the staying identity, the
  yielding identity, each one's kind, and the state (apart, joining, joined here,
  joined at every member).
- `join(from identity, into identity)` is a decided act of the staying line, for merged
  spaces: `from`'s entries merge into `into` by `into`'s rule, writers kept. A delete
  on one side covers only what that side had seen, so the other side's value stands.
  For spaces that said `join` Dagda asks it itself at the merge event.
- A decided space is never joined. It is handed over (J3).
- Events: `join_complete_here(from, into)`, and `joined_everywhere(from, into)` when
  every holder has it or was retired; only then is `from` ended.
- The rule that answers Louhi: on a node, a name changes meaning only at
  `join_complete_here`, when this node holds `into` with its own `from` merged in.
  Until then the name opens what it opened before on this node. For `keep_apart` there
  is no such moment that is safe to choose for the host: the name keeps opening the
  node's own (yielding) space until the host has handed over and ended it; a host that
  wants the staying side's sooner opens it by identity.

### J3. The hand-over and "settled"

Agreed, with these points.

- Reading is Dagda's: `read_handover(identity)` walks a whole space and gives for each
  key, keys held on one side only included: after a merge of lines, the yielding
  side's value and the staying side's; after a fork, the value at the fork, this
  side's now and the other side's now. It is a read of pinned versions, so it does not
  move while the host works.
- Each fork value is marked `decided` or `not known to be decided`. With rounds by the
  key the entry holds the newest write known decided and at most one accepted write
  above it; the mark is read from that. Agreed that the kept state must say it.
- `settled(system, line)` in the list, one for a system and a line: agreed; it is
  bounded by systems and lines. Dagda's own `settled` means every set of the yielding
  line's spaces has moved and every namesake pair is joined everywhere, handed over
  and ended, or said by its host to be kept apart for good. A host on Dagda settles a
  space with Dagda; Dagda does not wait for a host's `settled` in the list to know it.
- The pinned values keep everything they name from cleanup, so the operator's act that
  ends the wait must also be able to end the pins (my point 6 above).

### J4. One decided commit over two decided spaces, one from each line, during a merge

Holds, on three conditions the engine must meet. It is the same shape as ending a
space (one change over two sets, a deciding half of each).

- A round over two sets must not assume one list: each set is counted under its own
  line's list, formation and fence until the yielding one has moved.
- The node that asks need not be a member of both sets (there may be none that is). A
  node outside a set may ask it for a round.
- If either set moves formation during the round, the round fails whole and is asked
  again; nothing is half applied.

### J5. Rounds by the key (Ath)

Holds, and replaces my "unit of a round" question and the wording of B4. Membership is
by the space, one formation; a round is by the key. What is decided is then the key's
entry, not the space's head. The head of a decided space is what it is in a merged
one: the digest holders compare to catch up. Unrelated keys do not wait for each other,
and each Ath lock stays its own register and its own round.

- B4 restated: before a member accepts a key's value it must hold what the value names
  (the value itself, or the objects it points to).
- One commit over several keys is one offer that a member accepts for all its keys or
  none, in one space or two. The engine has to state this round and how an unfinished
  one is finished by another node; it is the hardest piece and the one Epona's J4 and
  the ending of a space both rest on.
- A strict list of a range is a majority read of every key in the range and of the
  range's absence elsewhere: a deciding half's digests for the range, compared. It
  costs with the range, and says so.

### J6. Found-over: the kind and rule of spaces that exist already

Agreed that the founding names them, and it is safe because the founding is one act
with every node stopped: the kind and rule of each existing space go into the
`founded` record, so every node, and any node that comes later, takes the same from
the chain. A space not named becomes decided (round seventeen). A node whose host
build does not know a named rule is refused with `capability_missing`. What a released
space can become depends on what it is:

- A released register space (later write wins) is merged already and stays so; its
  entries are not stamped again.
- The same space named keep-both: a released entry has a stamp and a node and no
  writer and number. Each is given a mark derived from its own stamp and node, the
  same at every holder, in a class of its own. Among marks of that class the greater
  stamp and node replaces the lesser, which is what the released rule did, so holders
  that differed at the founding settle as they would have and no false sibling
  appears. Writes after the founding carry real marks and cover what they saw.
  Released tombstones go the same way and keep their age. Safe: for released data the
  outcome is the released outcome.
- A released head with no merge (one head a holder, changed by version) holds no keys
  Dagda can read. It cannot be named keep-both. It becomes decided (first value by the
  rule in point 7 above), or merged by the host's own merge code, which Dagda cannot
  check is safe (same result in any order, any number of times): the host states it,
  and it needs that code at every holder. A host that wants registers instead moves
  the content itself after the founding, by a hand-over into a new space.

### Dannan's two other changes

- Administrators and sign-in as "each host's own data, of the kind the host states":
  holds; nothing of Dagda's depends on which.
- No lease in a set re-formed without the old formation's consent until the guard and
  the longest lease term have passed: holds for Dagda's leases, if the longest term is
  an option of the lease's space fixed at open (so `options_differ` covers it); a term
  each caller chooses has no longest.

## Round twenty-four (2026-12-26): clusters do not merge; read against this half

The maintainer's answers: "No merging" (a node may join only if it is new or was once of
this cluster; a node founded elsewhere is refused by name), and "It never founds, and we
eliminate the 'may found' flag." No objection. Nothing here is built or run.

### What falls away in this half

- J2 whole (`at_line_merge`, `namesakes`, `join(from, into)`, `open_identity`,
  `join_complete_here`, `joined_everywhere`), J4 as a commit across two lines (one offer
  over two sets inside one cluster stays, under J5), B8, `settled` for a merge of lines,
  the copy of a yielder's spaces held by all to a staying line, and point 6 of my check
  of section 11.
- In the earlier sections: "two clusters meeting" under the delete rule and under
  `caught_up`; "began a merge of two clusters" among the events that lose `arrived`
  (it becomes "rejoined after a fork"); the name kept by the staying side and the
  yielder's space under a marked name; the yielder's identity kept on record; the
  provisional identity of a first write after a fork and "a name first written after
  the fork on each side is two spaces" (replaced below); the join act in what Dagda
  is to build.
- S14 (stood down, yielding) stays for the losing side of a fork only.

### One identity across a fork (Dannan's proposal)

Holds for merged spaces and is simpler than what I had: a fork is a long cut-off, a
name is not a created thing (round twenty), and what a host creates carries its own
random identity. A merged space of one name is one space on both sides, made before or
after the fork, and merges when the sides meet, with the late rule. For a decided space
the winner's stands and the loser's is handed over (J3). Two conditions:

- R24-1, ended counts. An end is a decided act, so on the losing side it is handed
  over, not applied: the winner's side may hold writes the ender never saw. And a count
  raised on a side while the fork is open must not equal a count raised on the other,
  or two unrelated spaces share one identity (side A ends the name and makes it again;
  side B does the same later). So a count raised during an open fork carries the fork's
  mark of the side that raised it. An unchanged count is the one identity on both
  sides. An end on the winning side applies to the loser at the meeting, and the
  loser's writes to that space since the fork are late data, handed to the host.
- R24-2, what waits for "every member answered or was retired". A force retire is made
  without a majority. If it counts as a retire for cleanup, a forced side can collect
  an object whose only references lie in spaces held wholly on the other side, and
  drop tombstones, finished writers' marks and records of ends that the other side has
  not merged; if that side then stands, or the other side's references return, the
  data is gone or returns from the dead. Change: on a forced side, a member retired by
  force does not count as retired for any of these until the fork is closed, by the
  sides meeting or by the operator's act that says the others are gone for good (the
  same act that ends the pins). The side that kept a majority retires the others in
  the ordinary way and their return is a late return, as now.

### What else changes

- R24-3, the cluster's id in a space's identity. With no merging, no two clusters ever
  exchange a space, so the cluster's id need not be in each space's id on disk or on
  the wire. Proposal: a space belongs to its cluster by its store being bound to the
  founding once (the held mark and its stamp), and a session between nodes states the
  founding once; the id of a space with count nought is then the released id, byte for
  byte. Two gains. Found-over renames nothing and moves no tags: released heads are
  not touched at all, and the proof on a copy is that nothing changed. And a node with
  peers configured that has reached none (it never founds, by this round) must still
  accept merged writes (rules 2 and 3); it does not know the founding yet, and with the
  founding in each space's id its store would have to be moved at its first join. What
  is given up: a head file copied by hand between two clusters' stores under one key
  would open. A store bound to another founding is refused whole, with the reason
  Dannan names for "founded elsewhere". Round eighteen's words ("the cluster's
  identity, its domain, its name and a count") hold in meaning; say if you read them
  as fixing the bytes.
- R24-4, "new". A node that waited with peers configured and took merged writes holds
  data and has never founded and never been a member. "New" must mean that, not
  "empty", or rule 3 fails at a first start. Its merged data merges at the join; it
  holds nothing decided, since decided calls there answer `waiting_for_peers`.
- R24-5, numbers across a fork. "Lines crossed" in the formation number has no merge
  to count now, but a fork still needs it: both sides re-form and advance the
  placement version alone, so (0, v+1) can be made on each side with different
  members, and two leases would carry one number. Needed: numbers made on the two
  sides of an open fork are never equal, and every number made after the sides meet is
  above both. The same for the placement version my repair record cites: it must name
  the list record, not a bare count, and at the meeting every member's record counts
  as not complete until written again.
- A kind or options stated differently on the two sides for a name first opened after
  the fork is round seventeen's case (`options_differ`); nothing new.
- Unchanged: J1, J3 for forks, J5, J6, B1 to B7, the ends of spaces in a decided space
  of Dagda's, late returns judged from what each holder last merged, keep-both for
  what must be kept both ways, a restored or returning node (it was once of this
  cluster).

## Rounds twenty-five and twenty-six (2026-12-26), and "bound once" ruled

Relayed by Dannan. Nothing here is built or run.

- R24-3 ruled as proposed: "Bound once". A store is bound to its founding once, a session
  states the founding once, a space's id is its domain, name and count, and with the
  count nought it is the released id byte for byte. Given up: one head file copied by
  hand between stores under one key opens. So found-over (D16) renames nothing and moves
  no tags; that part of this half and of what Dagda is to build is deleted.
- R24-4 taken: "new" means never founded and never a member, not empty.
- Round twenty-five: "No, we need to keep per-set voting." J1, J5, J6 and B1 to B7 stand.
- Round twenty-six: (1) no forks, a force is founding over: the forced nodes become a
  new founding from their stores, record 1 carries the old member list; a returning old
  node that cannot decide joins by itself as a former member, its merged data late
  data, its decided values handed to the host; two sides that can both decide refuse
  each other by name and the operator rejoins nodes. (2) An explicit "found here" act;
  an unfounded node waits whatever its configuration. (3) A hold names what it protects
  (B2 as proposed). (4) Bound once.

Dagda: no objection to rounds twenty-five and twenty-six. R24-1 and R24-5 as written
lose their subject. What is left of them, and what the former-member join needs:

- R26-1, the one place one identity fails: a count raised after the force. Ids carry no
  founding, so if the old founding ends a name and makes it again (count 1) and the new
  founding does the same, the returning node brings a space with the new founding's
  bytes that is no relation of it, and it would merge. The store's binding says which
  founding the node was of, not when a count was raised. Change: a count above nought
  carries the founding it was raised under. Count nought stays the released bytes.
  Then: what the node brings under an id the new founding holds live is the same space
  (late rule for merged, hand-over for decided); under an id the new founding has ended,
  it is late data for an ended space; under a count raised in the old founding, it is a
  space the new founding never had, handed to the host whole. An end decided in the old
  founding after the force is handed over with it, not applied.
- R26-2, a question on the form R24-2 was accepted in. As relayed it names deletion
  marks, finished writers' marks and records of ends. My R24-2 had a fourth and it is
  the one that loses data: objects that existed at the founding are not collected on the
  new founding while an old member in record 1 has neither rejoined nor been declared
  gone. Without it the new founding collects an object whose only references lie in
  spaces held wholly by old nodes, and what a returning node brings names data that is
  gone. Objects written after the founding are collected as ordinary.
- R26-3, Dagda's to carry at a former-member join. The node's old spaces are not served
  as the new founding's. At the rebind they are set aside as brought data, kept by the
  old founding and the space's id (the one place the old founding's id is needed), and
  the node arrives in each space from the new founding's holders as a new seat: new
  writer ids, leases void, its repair record not complete, the engine's kept state for
  its old sets dropped once its decided values are in the hand-over. The rebind resumes
  after a stop part way. `read_handover` gives, for each key: the new founding's value
  as founded, its value now, and what the node brought, marked decided or not known to
  be decided. The pins and the brought data end when the host has answered each item,
  or by the operator's act.
- R26-4, a remark, not an objection. With the marks of R24-2 kept against it, a
  returning node's merged data could merge by rule with nothing coming back from the
  dead. Ruled as late data it is safe too, and hands hosts more to answer.
- R26-5, for Dannan to state. A second force makes a founding from a founding: a node
  of the first that returns to the third is a former member of an ancestor, so record 1
  must reach back, and the keeps of R24-2 are against every ancestor's members not yet
  rejoined or declared gone. A lease number is bound to its founding; a token a host
  hands to an outside resource needs an order across a force, so it leads with the
  founding's generation (the old one's plus one) and carries the founding's id. Two
  foundings forced from one are of one generation and are not ordered: that is said in
  the token, and no claim of one holder is made across a force.
- The "found here" act: before it, decided calls answer `not_founded`. "Merged data
  needs no founding" is still proposed; bound once makes it possible (the store binds
  at the act or at the join) and rules 2 and 3 ask for it.
- A hold names spaces on Dagda; the member keeps its seat in those sets only.

## Round twenty-seven (2026-12-26), and "when a member last merged"

Relayed by Dannan. Nothing here is built or run. Dagda: no objection to 27.1 to 27.4.

### 27.1, "Collect after a time limit" (my R26-2, ruled the other way)

Objects that existed at a founding-again are kept for a settable time after it, then
collected as usual; a former member returning later may bring references to objects
that are gone, and they go to its host as late data. Mine to state:

- Where the time is kept: in the act and as a setting in the list, one for the
  founding, as Dannan has it. Not by the space: objects belong to a domain, not a
  space, and one object may be named from several. It is counted from the founding
  record's time by the cluster's time. It ends early, at once, when every old member
  in record 1 has rejoined or been declared gone. Nought is allowed and means collect
  as usual from the start; no value is refused.
- Default: 30 days, proposed, the figure the maintainer's to change. The reason for a
  long one: only objects from before the founding are kept, so the cost can never pass
  what the stores held at the founding; and a force follows the loss of more than half,
  which may take an operator weeks to mend.
- What it needs of a node: to tell an object it held at the rebind from one written
  after. Not read: whether today's ledger keeps a time of arrival for each object.
- The mark in `read_handover`. Each brought item that names objects carries one of
  three: `held` (the new founding holds what it names); `brought` (only the returning
  node's own store holds it: objects are sealed by domain and object id with no
  founding in the seal, so its copies are good; putting the item puts the object back,
  at one copy until repair); `named_and_gone` (no member and not the brought store: the
  existing reason, final). So the brought store's objects are part of the hand-over and
  are kept on the returning node until the host has answered or the operator ends it.
  The loss is then only objects whose every copy lay on forced nodes and was collected.

### 27.2, an unfounded node

A node with stores from before, awaiting found-over, serves merged reads and writes
from them and refuses decided operations with `not_founded`; a new node with no store
serves nothing and takes no write until founded or joined. No objection. R24-4 loses
most of its subject: a new node never has merged data to bring. What follows for Dagda,
to be stated in 4.11:

- On such a node, from its first start on the new build until the act: leases are
  refused, and so are writes to a released space with no merge (it becomes decided at
  the founding and its kind is not known before). Hosts that lean on either stop
  writing on that node for that gap. The upgrade order that makes the gap nothing is
  the one round fourteen gives: every node stops once, the new build goes on all, the
  act is run, they start.
- Does an unfounded node exchange with its peers, or serve from its stores alone?
  Recommended: alone. A write is kept here at one copy and the evidence says so. That
  keeps the released wire and membership by hearing out of the new build. The cost: a
  node of the old build beside it sees it as down.
- A store from before on a node that record 1 of the found-over names, absent at the
  act: it binds at its join and brings what it holds as late data (point 7 of my check
  of draft 3). On a node record 1 does not name it is refused whole.

### 27.3 and 27.4

A memory-only kind founding by a flag on its start command with no peers configured;
and a returning node that could decide alone but durably knows it decided nothing
since: no objection, nothing new for Dagda.

### "When a member last merged": no, as written; it is not a time and not in the list

Draft 4 has Dagda keep a key for each member, incarnation and space in the repair
record's space, written at each merge. Three faults: it is members times spaces keys
(hosts make a space for each thing); it changes at the pace of merges, which is the
pace of data; and merging that space is itself a merge to record. And the late
judgement does not need a time:

- Each space carries what has been dropped from it: for each writer, the highest
  number whose tombstone or mark was dropped. It changes only when something is
  dropped (by age), merges as the greater, and is bounded by writers.
- A returning member carries what it has merged, by writer: its own summary, from its
  own head.
- It is late for that space exactly when its summary does not cover what was dropped.
  Then what it holds that the others also hold stands, and everything else it holds
  for that space is late data. If its summary covers what was dropped, it merges by
  rule however long it was away.

So nothing is kept in the list or in the record space, the list's `silent`, `returned`
and `retired` records are not bounds for it, and it is no choice for the maintainer:
it is Dagda's to carry inside the space. It rests on a writer and number on every
register in every form, which the delete rule already asks. A member whose stores are
lost brings nothing to judge.

`arrived`, `caught_up`, `may_decide` and the "arriving" answer restored in the contract:
agreed. For a merged space that takes round twenty-two's calls, `arrived` is "merged
from a deciding half of the formation before" (J1).

### Correction to 27.2's third point (2026-12-26, Dannan asked)

"Binds at its join and brings what it holds as late data" said too much. A node that
record 1 of the found-over names, absent at the act, comes back as a member; its store
binds at the join; and:

- A merged space with a merge rule merges ordinarily, by its rule.
- A space that had no merge rule and became decided at the founding: if the node's head
  is the first value or one the first value descends from, nothing is handed over; any
  other head goes to the host as late data.
- Whatever the late judgement finds late, and only that. For released data the summary
  is coarse: a released entry has a stamp and a node, and holding a node's stamp does
  not show that every earlier one was merged. So: while nothing of the released class
  has been dropped from a space since the founding, the node merges whole; once
  something has, what the node holds that no other holder holds is late data.
- In every case, what it holds that equals what the cluster holds stands and is never
  handed over.

## Round twenty-seven's addendum from the hosts (2026-12-26): two joins

Nothing here is built or run.

### The merge rule named at open on a waiting node

Dannan's 4.4: "The merge rule that counts is the one the new build names when it opens
the space on the waiting node; it is recorded in the store then, and the found-over
takes the same." Right for this half; a released store records no kind or rule, they
are in the host's code. (Read at 0.8.6 for the head files and the register record;
not read for every file of a store.) With these, which are Dagda's to carry:

- Recorded once on a node, at the first open that names a kind. A later open on that
  node naming another is refused `options_differ`. `no_merge_given` only where an open
  names no kind.
- Each waiting node records alone. The found-over reads the records and does not ask
  again: for a space, every node's record must agree, or the act refuses, naming the
  space and the nodes that differ, before it changes anything. A node absent at the
  act that recorded another rule meets `options_differ` at its join, and the
  founding's stands (round seventeen).
- J6 stays for what was never opened on the new build before the act: the host names
  it at the act, else it becomes decided. This catches a host that opens a space for
  each thing on demand: a space nobody touched in the gap would become decided
  unasked. So the act also takes, for a domain, one kind and rule for every existing
  space of that domain, with exceptions by name. A domain with nothing said stays
  round seventeen's case.
- A consequence to state in the upgrade: a write taken on the new build is written in
  the new record (a writer and number on every register), so after its first write on
  the new build a store is not read by the old build.

### The 27.4 mark: "known durably held by more than half of its set"

One thing is needed beyond the engine's acknowledgements. A member that was away
receives decided entries by Dagda's exchange (it compares digests and fetches), not by
the engine's offer, so the engine sees no acknowledgement for them. Dagda gives it:
"this member durably holds everything decided in this set up to here", by the set, sent
when the member's store has written the entries and holds what their values name
(B4). The node that decided alone counts that. It is by the set, not by the decision:
the node keeps, with the set's state in Dagda's store, the point of its last decision
made while the mark was set, and the mark of the node is "any set so flagged". With a
space for each thing the flags are many and each goes when its set is acknowledged.
An accept's own acknowledgement is likewise sent only after the store has written the
entry and holds what it names.

## Draft 4b (2026-12-26): a space's settings change as a list record

Dannan's file `build/cluster-design-draft4b-2026-12-26.md`; read for this change (4.1's
record table, 4.7 "The first formation", 4.6's lease rule), not whole. Nothing here is
built or run.

The change: a space's settings after birth (replica count, spread, capabilities needed)
change by a list record, `space_settings`, carrying the space's identity, the settings
and their count; the formation number is (generation, the list version the set is
placed at), the newer of the placement version and the space's newest `space_settings`
record. Birth, count and end stay in the directory entry.

- Dagda can live with it. A settings change is an act of an operator or a host's own
  decision, not a data path; it needs a majority either way; and nothing in this half
  reads a settings version from a directory entry (none was defined here: options are
  compared at open, `options_differ`).
- S1, growth with no removal. A host with a space for each thing that changes a policy
  ("three copies, not two") makes one list record a space, and each stays in the chain
  after its space has ended. Two changes: a record may name a domain, and then sets the
  settings of every space of that domain that has no record of its own (one record for
  a policy); and a record for a space that has ended has no effect and goes whenever
  the chain is folded. If the chain is never folded, say so, and the first of the two
  is then needed, not only wanted.
- S2, the repair record. It cites the placement version, which a `space_settings`
  record does not move. That is right only if the placing of OBJECTS reads nothing
  from a space's settings. Objects belong to a domain. So: the settings objects are
  placed by are the domain's; a change of them is a list record that moves the version
  objects of that domain are placed at; and my record cites that version (the newer of
  the placement version and the domain's newest such record). Not read: whether
  today's code lets a single put or a space carry its own copy count for objects.
- A merged space that takes no decided calls has no directory entry; its count of
  settings is then read from the chain alone (nought at birth), which the record's
  rule already allows.

Also read, nothing wrong: the lease wait (F + term) x fast rate / slow rate at each
member of a formation opened without consent, where term is the longest the space
allows, an option fixed at open (as this half asked); a term counted on the holder's
clock from its request; `change_pending`; the held mark carrying the system
incarnation; a directory set re-formed with a reported loss; the late-arriving named
node; the engine clearing the 27.4 flag for sets a host keeps in it directly.

## The one check of section 10, draft 4c (2026-12-26)

Dannan's `build/cluster-design-draft4c-2026-12-26.md`: section 10 read whole; the six
new items judged from Dannan's statement of them, their sections not read. Nothing here
is built or run. Round twenty-eight (relayed): the late judgement is Dagda's by the
space; 30 days kept after a founding again; a hold moves a set only where nothing is
lost; no exception for a set of one member. No objection.

Section 10: every line holds against this half, with three conditions.

- C1. The repair record's space is "held by all who store". It is written by members
  that store, and read by any node that answers an object read, so it is held by every
  member that runs Dagda for the domain.
- C2. Two calls across the boundary are not listed as joins and should be: the owner's
  check run at a member before it accepts (B4), and Dagda's telling "this member
  durably holds everything decided in this set up to here" (the 27.4 flag).
- C3. S1 as taken: accepted. The chain is folded only by a founding again, so entries
  stay until then; with one record for many spaces or a domain, the growth is by acts,
  not by data.

The six new items:

1. A change over several keys of one set, accepted at all its keys in one durable
   write or none, with a "whole" mark and a reader settling an unmarked offer: yes.
   One durable write is one change of the space's head, which Dagda has. It holds
   within one space only; two spaces at one member have two heads and no one write,
   which `change_pending` covers.
2. The opening as one act: yes, on a condition. A member far behind differs in many
   registers, so the values travel by Dagda's exchange and the "opened" mark names the
   level (the digest) and the stamp floor; a member acknowledges only when it holds
   what the digest names. Values inside the mark only when they are few.
3. The loss mark in a name's count at birth: yes for decided spaces. A merged space's
   id must never depend on the directory, or a cut-off node cannot make a plain write
   to it; so for a merged space that takes decided calls the loss mark belongs to its
   directory entry and its set, not to its id.
4. The lease wait in the set's state, noted durably when waited out: yes. A lease call
   refused `lease_wait` says how long is left (no call waits without a deadline).
5. The hand-over: yes to original stamps, a removal handed over as a removal, merged
   writes taken between foundings and handed over as late data, and the same keep for
   a retired member's late data, out-of-clock writes and differing-options writes
   (already this half's). One condition: protection ending "only at the host's explicit
   answer" needs the operator's act as its other end, as ruled ("the host answers, else
   an operator"); a host that never answers would otherwise keep data for ever.
6. The durable bit, and a set's flag going when more than half of the set as it stood
   hold every register decided on exactly half: yes; Dagda's telling by the set gives
   exactly that.

## Before draft 4d (2026-12-26): domains at run time; several keys, rewritten

Dannan's working copy `build/cluster-design-draft4-wip.md`, 4.1 (the `domain` record)
and 4.7 ("A change over several keys of one set") read; the rest not. Dagda's code read
on the main checkout (feature/register-gc cf4974b30): `dagda/context.h` 290-298,
`dagda/store/distributed_store.h` 177-205 and 284-295, `dagda/heads/space.h` 56-68,
`dagda/domain/domain.h`. Nothing built or run.

### 1. Domains made while the cluster runs: yes, with five conditions

What the code does today (read): a store is opened with ONE domain, with the node-local
one beside it (`DistributedStoreOptions::domain`; `Context::Domains::list()` "today the
one it was opened with"). The copy count for objects is one figure for the store
(`replication = 3`); a write names no count (`WriteOptions` has the acknowledgement
level only); a space's `replicas: N` policy is refused at open. A catalogue of domains
was always in the plan and is not built. So many domains a node is not something the
released store takes; it is Dagda's to build, and it is the design's direction, not a
reshaping.

Why domains and not volumes inside one domain: a domain is already the unit of key, of
scope and of collection. A volume that ends as a domain ends whole: the record says so,
each member drops its objects and its key when it reads the record, and no walk of
references is needed. The other way would put a second such boundary inside the first.

- D1. Growth. A host that makes and ends volumes as ordinary work adds two list
  records a volume, kept until a founding again. That is growth with no removal. A
  `domain` and its `domain_ended` must both go from what a node keeps and a joiner
  reads once every member has read the end or was retired. If the chain cannot drop
  them, a domain's birth belongs where a space's does: a decided, unchanging entry in a
  catalogue of the system's own (one root directory in the list), and a member with no
  entry opens nothing of the domain.
- D2. A `domain` record moves no placement version and restarts no repair.
- D3. Cut off. The domain's record-to-be (identity, table size, counts, object
  settings) is fixed by its maker and travels as merged data; peers in reach take the
  domain's objects and merged writes and place by it, so a cut-off side of four gives
  it copies on four, not one. The decided record is the maker's, unchanged; the
  identity is random, so there is nothing to judge. Ending is decided, as a space's is
  (R18); a domain told to no peer may be dropped by its maker.
- D4. Kinds of object with different counts are ONE domain with a small fixed set of
  object classes named at its birth, each with its count and spread; a write and a
  reference name the class; a class's settings change by `space_settings` naming the
  domain and class. Not two domains: a value in one that names objects in the other
  would make a holder in one domain keep objects alive in another, which collection
  does not do and should not. This changes Dagda's contract and is general (any host
  with bulk and metadata); it goes to the maintainer as a choice, through Dannan.
- D5. Cost. Built so that a domain costs a node a key, an entry and the roots of its
  ledgers: no file, thread, pool or timer of its own; repair and collection walk
  domains under the one background share. Sized for thousands a node; not measured.
  Asked of the engine: a set with no round in progress costs no message and no timer,
  and a domain's directory table may be of size one. The repair record becomes one key
  for each member and incarnation, carrying the version it is complete for and the
  domains that are exceptions, not one key for each member and domain.

### 2. Several keys, rewritten: yes to (a) to (d), with four conditions

Each of (a), (b), (c) is one change of the space's head, which Dagda has.

- K1 (a). A value kept beneath an offer is a holder: what it names is kept from
  collection until the offer is whole or let go.
- K2 (b). The exchange brings an offer whole: the receiver sets entries aside and
  applies them in one head change when it holds every key the offer's record names; it
  fetches by that list, not by the order the comparison finds them. The owner's check
  (B4) is given the whole offer, once.
- K3. A local read at a key that holds an offer not yet whole answers the value kept
  beneath, marked `behind`; a watch fires when the offer is whole, never at an accept
  that may be put back. The store has both values, so it need not show one that may
  never have been.
- K4 (d). "Levelled by a seed" is brought equal to a named digest by Dagda's exchange,
  only what differs travelling, applied as one head change; it never lowers a promise
  the member made in this formation; the member's refusal while behind has a reason
  (`not_caught_up`), and the set goes on deciding without it.

### Also

- Louhi's "an open that never makes": yes. For a decided space, and a merged space
  with a directory entry, the answer "never born" or "ended" is the directory's. For a
  merged space with no entry a node can say only "not held here", never "does not
  exist": a cut-off node cannot know.
- The opening: a member holds the "opened" mark only when equal to the level, merged
  data merged and never replaced: yes. A register removed there lets go what it named
  by the ordinary rule.

## Draft 4d (2026-12-26): the check of section 10 and of 4.7's several keys

Dannan's `build/cluster-design-draft4d-2026-12-26.md`: section 10 whole, 4.7 "A change
over several keys of one set" whole with its reason, and 4.1's text on domains, the
catalogue and object classes. The third safety review itself (N1 to N22) not read; its
items taken from Dannan's statement and from 4.7 as written. Nothing built or run.

No objection. Section 10 carries C1, C2, D5's repair record, the one head change and
the open that never makes as given; 4.1 carries D1 to D5; 4.7 carries K1 to K4. N16,
N17 and N18 need nothing of this half beyond what an entry already holds (one value
beneath a key at most).

Four readings, each a condition if it is not what the text means:

- R1 (N19). "A member behind the cap answers nothing in the set but a close" is said of
  the round's messages. A local read of a decided value it holds still answers, marked
  `behind`, as on any member that is behind.
- R2 (N20). A learning is not an accept, but (i) where it lands on a key holding
  another offer not yet whole, that offer is put back at its other keys in the same
  change of the head, as in the rule for an accept, or the member would hold it at
  some of its keys only; and (ii) at a learning the owner's check is told and not
  asked: a decided value cannot be refused by a member that learns it late, which
  takes it and fetches what it names afterwards. A check that could refuse there
  would leave a member never able to catch up.
- R3 (N21, N22). The summary covers each register as stored, the mark's ballot being
  applied when a register is read; over the ballot as read, every opening would
  rewrite the whole tree. It leaves out what is a member's own (its promises, the wait
  it has noted). So it is a second digest beside the space's head, which covers all
  that is stored; Dagda keeps both in the one tree.
- R4 (4.1). A retired or former member that returns with data of a domain whose entry
  has gone cannot tell "ended" from "made cut off and never decided"; either way the
  data is handed to the host as late data, said to have no entry, never dropped
  unasked.

## Before draft 4e (2026-12-26): six joins from the hosts' answers on 4d

Round twenty-nine (relayed): "Classes in one domain (Recommended)" and, on rule 2 and the
two stops, "Accept both (Recommended)". R1 to R4 taken as written. Read: the working
copy's 4.1 (domains, classes) and 4.7's new bullets; in Dagda's code
`dagda/store/distributed_store.h` 482-501 and 512-521. Nothing built or run.

1. Ending a domain: the judgement is right; two changes.
   - What the end carries. Lateness is judged as at a space's end: by writer, the
     highest number the ender had merged, for each space of the domain. That is too
     much for a catalogue entry where spaces are many, so the end entry carries the
     digest of an end summary (space, writer, number), and the summary is an object
     the entry names: by the owner's check (B4) a deciding half of the catalogue set
     holds it before the end is decided, and every member keeps it, numbers only,
     until the entry goes. An object is unseen when a late write names it, or when it
     was put on this member and nothing the summary covers names it.
   - "The rest it drops at once" is wrong, and the fault was in Dagda's own words. A
     late write may name objects the cluster had seen (a file changed while cut off
     still names its old extents); dropped at once elsewhere, the host is handed a
     write whose objects are gone. Round sixteen already rules it: cleanup when every
     member answered or was retired. So: from the end the domain takes nothing and
     answers nothing; each member answers once for the domain, "nothing late" or
     "late, and these objects are named"; the domain's objects and key go when every
     member has read the end or was retired, the moment the entry goes, save what
     late data names, kept until the host answers or an operator ends it. Still no
     walk of references on a member with nothing late. A retired member that returns
     later gets `named_and_gone`, as ruled.
2. Object classes. C1 (a class carries the capability its holders need): as written;
   today's placement already passes over nodes without the extents advert. C2: from
   the store first. A released store keeps two kinds apart, DATA objects in the DATA
   pool and CONTROL objects offered to every node, and an object's kind is read from
   where it lies; the founding names the class each of the two becomes for a domain.
   A finer split is the host's naming, and until named an object stays in the class
   the act gave it. "Unknown class" is then only an object neither rule reaches: kept
   as written. An id written under two classes is held for each; the proof counts by
   class. Read in the header's contract, not in the disk format.
3. A decided removal's record, and one count floor a set: no clash with the delete
   design (a merged tombstone carries writer and number and goes by its own rule; a
   removal's record carries ballot and count; a key may hold both). Nothing per key on
   the wire or on disk. Three conditions: (i) the telling is equality over a part of
   the tree that HOLDS the record; "nothing at the key and a floor at or above its
   count" is not a telling, since such a member may never have learnt the removal and
   can still learn the old value from one that is behind; (ii) a member that holds
   nothing at the key takes the record when offered, again if need be; (iii) the
   floor lies beside the root, never inside the tree's nodes, or raising it rewrites
   every digest. A member keeps in memory, for each record not yet dropped, which
   members it has been equal with over it; a restart loses that and only delays the
   drop.
4. An offer in a merged space held out until whole: yes. The offer not yet whole lies
   in the decided part of the entry, outside the digest the merged exchange compares
   (the tree carries three: all that is stored, the merged data, the engine's
   summary). One condition: the offer carries the mark its result will bear as merged
   data (writer and number, or stamp), fixed by its proposer, so the result is one
   merged write at every member however it arrives, and never a sibling of itself.
5. A system's fixed domains in the list record, and the catalogue's wanted count of
   three: as written, save that a founding over old stores carries the identities the
   stores already have (the released domain's is a constant of the format), a random
   identity being drawn only for a domain made new; else the released space id does
   not stay byte for byte.
6. Read your own change: as written. The mark is applied before the answer and is
   durable with the next change of the head; the member tells no other it holds the
   offer whole before the mark is durable; after a crash between, the offer is not yet
   whole there, which is safe. A passed-on answer carrying the new counts: as written.

Owed by Dagda when the contract changes for object classes: tell every host,
Ilmarinen by name.

## Before draft 4e (2026-12-26): a brought domain decided by its host (Ath)

Dannan's text (4.1): a domain a returning node brings that the catalogue does not
know may be answered by the host with "decide this entry" (same identity and
settings, objects and merged data standing where they are, placed and repaired from
then), refused `domain_ended` where the catalogue still holds the end; until the host
answers, local reads and merged writes of that domain go on at that node as for a
former member holding stores. Reasoned from Dagda's half; nothing read anew, nothing
built or run.

It can be so, and the same identity is needed (the domain is in every object's AAD;
a new identity rewrites every object). Four conditions and one reading.

B1. No new path: it is the former-member join with brought data, for a whole domain.
    The decided entry names the bringer. `read_handover` (held, brought,
    `named_and_gone`) answers that domain's object reads until the bringer has told
    that its objects stand at their owners; until then every member's repair record
    carries the domain as an exception. Without it the owners by placement hold
    nothing yet and a read answers a false "not found" (T17's shape). The bringer
    out of reach meanwhile is `copies_unreachable`, never "not found".
B2. The entry carries the digest of a brought summary (space, writer, highest number
    the bringer held), an object the entry names, as an end carries its end summary.
    What arrives later from a writer of before the deciding and lies above the
    summary is late: handed to the host, never merged. Without it, when the brought
    domain is one that was ended and whose end has gone, a second retired member
    returning merges back, unasked, what the end deleted: the reborn spaces know only
    the bringer's frontier. Writers of after the deciding are new incarnations and
    are untouched.
B3. The catalogue answers "no entry", never "never made". Once the end has gone it
    cannot tell an ended domain from one it never knew, and it keeps nothing to tell
    them by (kept for ever is growth with no removal). So "decide this entry" may
    bring back an ended domain, with only what the bringer holds: an object its data
    names and it does not hold answers `named_and_gone`. That is the host's explicit
    act, in line with "never merged blind; the host decides"; with B2 nothing else
    returns unasked. For the maintainer's review beside the delete rule (Dannan's
    to list).
B4. Decided spaces of the brought domain do not stand where they are: a count above
    nought carries its founding and its set is gone. They open anew in the present
    formation, as at a founding over (J6, by the space's kind), what the bringer
    holds being the opening level, from one member and marked as possibly behind
    (27.4). Only objects and merged data stand, as Ath's words say.
Reading. While the host has not answered, a write of that domain is held at that
    node only and its evidence says one copy, here; a write that asks for more copies
    is refused by name. From the node's reading of an end the catalogue still holds,
    the domain takes nothing (item 1 above), with no wait.

## Draft 4e (2026-12-26): the check of Dagda's joins

Read in ../dannan/build/cluster-design-draft4e-2026-12-26.md (frozen,
2440 lines): 4.1 lines 466-570 (fixed domains, ending a domain, a brought domain, a
domain made cut off, object classes); 4.7 lines 1124-1154 (the summary), 1270-1322
(learning, read your own change, the cap), 1347-1380 (a merged space's offer, a
removal's record, the count floor); section 10's last bullet (2219-2225); section 11
items 41 to 44. Round thirty (relayed): "Host may decide it (Recommended)" on B3.
Nothing built or run.

No objection. The six answers and B1 to B4 stand in the text as given. Two sentences
offered and one list to fill, none of which holds the draft:

E1. The end summary, a gap in Dagda's own words. "The highest number the ender had
    merged" covers only the spaces the ender holds, and a set may be fewer than all
    members. As written a space outside the summary is "not covered", so every holder
    hands the whole space as late and keeps its objects: safe, but an ended domain
    then frees nothing until the host answers. Words: for a space of the domain the
    ender does not hold, the numbers are those of a member that holds it, asked
    before the end is offered; a space none of whose holders the ender reached is
    named in the summary as not covered, and only that space is handed whole.
E2. A reading on the count floor. It lies beside the summary's root and is part of
    the level a summary names; two members that exchange take the higher floor, so
    members with equal trees come to equal summaries. The telling over a part of the
    tree does not see the floor.
E3. Section 10's last bullet names four joins; the others checked are not in it:
    deciding a brought domain's entry (4.1; Ath), a founding over old stores keeping
    its domains' identities (4.1; Mimir), and the whole mark's durability at read
    your own change (4.7; Epona, Mimir).

## Draft 4f (2026-12-26): one reading corrected, a ballot floor, two host notes

Read in ../dannan/build/cluster-design-draft4f-2026-12-26.md (frozen,
2471 lines): the change note (89-93), 4.1 lines 525-531, 4.7 lines 1386-1400. E1, E2
and E3 are in as given. Nothing built or run.

F1. Corrected, and Dagda's reading was wrong: a write in a brought domain not yet
    decided that asks for more copies is taken, held at that node only, and reported
    as short of its spread (3.4), not refused. Dagda's half can do it: a write's
    evidence already counts the copies made; the change is that a shortfall is a
    report where the write is merged. (A commit that names an object with no copy
    anywhere is a different case, T15.)
F2. The ballot floor (Mimir): no objection. Kept, answered and merged as the count
    floor is. It refuses a prepare or an accept at an empty key, never a learning: a
    removal's record or a decided value brought to a member that holds nothing at the
    key is taken whatever the floor, since the floor is one for the set and a decided
    value at another key may lie below it.
F3. N1 (Aonbharr), as Dagda does it. Later-write-wins: the proposer takes the mark
    from its hybrid clock after reading the value the condition is judged against,
    and the clock moves past every stamp it has read, so the mark ranks above that
    value whatever the wall clock says. Keep-both: the result names the value read as
    what it replaces. Either way the mark is fixed after the read, never before.
F4. N2 (Macha), Dagda's part. A member's one answer for an ended domain is "nothing
    late" only when its spaces say so AND every registered consumer on that node
    whose references lie outside Dagda's spaces has answered "nothing late" for the
    domain. A consumer that has not answered keeps the domain's objects on that node:
    never dropped unasked, and an operator may end it. That is the consumer
    registration already planned for v20 (planned, not built).

The maintainer's ruling on how work starts (relayed by Dannan, not a lift of the
stop): stable parts built, the several-keys rule modelled first, the hosts' agreement
in place of the maintainer's own review. Dagda's stop lifts only through LDC.

## Found-over: the revert, and what a released Dagda does with files it does not know (Macha, 2026-12-26)

Macha asked what going back costs after a founding over old stores, and whether Dagda
0.5.0 opens a store directory that still holds the founding's binding and mark files.
Nothing here is built or run. The 0.5.0 reading was made at the tag by a delegated read
of the code (lines below are the tag's); the paths not read are named.

### What 0.5.0 does with names it does not know

- **Top of the state directory:** never listed; a name it does not know is ignored
  (`store/state_layout.cpp:41-76`). The `storage-layout` file must read exactly
  `dagda-state-layout-v19 <domain>`; any other text refuses the node (`:62-63`).
- **Top of a storage directory** that carries a valid backend marker: never listed; an
  unknown name is ignored (`store/storage_pool.cpp:287-467`). A marker not of five fields
  beginning `dagda-backend-v19` takes that backend offline and the node still opens
  (`:339-340`, `:463-465`). A storage directory with NO marker and no identity is refused
  if it holds anything but the lock file (`:366-372`).
- **Inside `objects/` and `packs/`:** a file whose name holds `.tmp` or begins
  `.compact-` is deleted at the scan; a name shaped as an object or a pack is read as
  data; any other name is ignored but counted as used bytes
  (`store/local_store.cpp:661-789`, `:1974-2071`).
- **Inside a ledger trie directory:** every `nodes-*` entry but the current generation is
  deleted; a `root` of another format and a journal of another version throw
  (`ledger/object_trie.cpp:400-457`, `:570`).
- **Under `<state>/retention`:** `claims.current`, `claims.meta` and `checkpoints/` are
  deleted at each checkpoint (`ledger/retention.cpp:43-49`, `:212-220`, `:302-307`).
- **A heads space directory:** named files only, never listed (`heads/replica.cpp:132-238`).
- Not read: Dannan's own files (key custody, the lock), `migrate/`, `local_format.cpp`,
  the rest of `replica.cpp` and `node.cpp`.

### What that makes the design hold to

1. The founding's binding and each store directory's mark are files at the TOP of the
   state directory or of a marked storage directory, never inside `objects/`, `packs/`, a
   ledger or `retention/`, and their names hold no `.tmp`. A released Dagda then opens
   over them as if they were not there.
2. The founding act does not rewrite `storage-layout`, a backend marker, a trie root or
   a journal. Object bytes are never rewritten (already ruled).
3. **The layout is the point of no cheap return.** Step 6 moves the store to layout v20
   (the dropped frontier, the per-writer marks). A released Dagda refuses a state that
   is not v19. So a store is revertible by the plain act below only until its layout
   moves; the move to v20 is therefore its own step after the founding, taken when the
   operator says the cluster is not going back, and never as part of the founding act.
   A revert after it is a migration back, which is not designed and is not offered.

(Superseded 2026-12-27: the state's marker moves at the first open, and what ends a revert is the first removal; `2026-12-27-collection-rule.md`, "The state's marker".)

### The revert, before the layout moves

- The founding act records in each store, beside the mark, the point its own writes
  began after: for each ledger the journal position, for each heads space the head held.
- Reverting a node: stop it; hold collection; move aside, by rename within the same
  directory tree (no second copy), every object written after that point and every head
  and ledger entry newer than it; remove the binding and the mark; start the released
  build. What was moved aside is kept for the operator and named in a report, never
  deleted by the act.
- What it costs is therefore "sets aside what was written since the founding", not
  "loses it"; getting it back into a reverted cluster is the host's own work.
- Every node reverts or none: a reverted node and a founded node are two clusters.

### The revert, corrected (2026-12-26; replaces the first two points of the section above)

LDC asked, with Macha's pins (0.5.0 live now; 0.6.1 if Macha 0.98.0 goes out first), whether those builds open what the
new build writes and whether setting aside by rename is enough. Answered by reading 0.5.0 against the base; 0.6.1 was
not read file by file, and nothing was run. **Rename alone is not enough**, for two reasons.

1. **Custody.** The new line needs Dannan 0.15.0 or later, whose `dannan-custody upgrade` rewrites the node's custody
   (a new node key, node-local counters sealed again, `identity/revocations` renamed). The old builds read only the
   earlier form, and the changelog calls the move one way. Not read: whether the upgrade keeps the old files aside,
   and what a counter restored to an older value may repeat.
2. **Files appended in place.** The claims journal, the ledger tries (`journal.log`, `nodes-*`, `root`), the heads'
   history and the packs hold old and new entries in one file, and a checkpoint or a history cut rewrites them. What
   is newer than a point cannot be renamed away, and a journal position recorded at the act means nothing after a
   checkpoint.

What the old build would make of the files themselves:

- Read as unchanged from 0.5.0 to the base: the sealed journal's frame, the retention journal's operations and state,
  the trie's frames, the heads' sealed files and history frames. The base adds `author-proofs.meta` to a space's
  directory, which 0.5.0 never lists.
- NOT compatible: a head whose tree or register records use the forms added since (the spill leaves, and the
  keep-both spaces' records). 0.5.0 has no reader for them. Whether any space of Macha's comes to hold one is to be
  established on the copy.
- Not read: the packs' own format file, the backend marker, the reference counts, the full list of new files.

**The revert that replaces it.** At the act, with the node stopped, each node preserves its metadata whole beside
itself: custody, the ledgers, the heads. That is small against the objects, which are not copied. Hard links serve only
for files that are replaced and never for those appended in place, which need a real copy. A revert moves the newer
metadata aside whole and puts the preserved set back; objects written since stay where they are, are claimed by
nothing in the old ledgers, and collection is held until the operator has the report. Packs are the open point: the
old build scans them and would find objects its ledgers do not name. Restored writer counters are the
other: a preserved author sequence put back may issue the same dot twice, and 0.5.0 has no check for a restored
copy. All of this is to be proved on a copy, at Macha's
real pin, before any live act.
