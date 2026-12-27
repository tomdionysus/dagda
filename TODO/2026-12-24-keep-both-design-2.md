# Keep both: no acknowledged register write is dropped at a heal (design, draft 2)

Status: draft 2, 2026-12-24, whole. **Accepted by the coordinator 2026-12-24 with four
mends, written in below (sections 7, 9, 10 and tests 9, 20, 28); the names and the 1 KiB
threshold (subject to test 24 as a measured run) are accepted.** It
replaces `2026-12-23-keep-both-design.md` (draft 1 and its appended sections), which
stays as the record of how each answer was reached. No keep-both code exists. Read
against the 0.9.0 candidate (801473c58); file and line references are to it.

## 1. What is ruled

The maintainer, 2026-12-23 and 2026-12-24, each answered interactively:

1. "accept the loss - no". A node alone "must persist it".
2. "Kept, not yet safe": a cut-off node persists the write and answers with how many
   disks hold it. Nothing is dropped at the heal. No answer claims more than is true.
3. "Keep durable, add evidence".
4. Siblings go "Only when the owner settles".
5. A blind write to a conflicted key: "Refuse, showing both".
6. "Hold 0.9.0 for it": 0.9.0 is not tagged until this is in and gated.
7. "Count the agreed members": a majority is of the members, never of the nodes present.
   (Built apart from this design, on `feature/commit-evidence`.)
   Under L2 (a space on `replicas: N` holders) the rule becomes "count the space's holders":
   a majority and a lease are of the holders of that space, never the roster (the
   coordinator, 2026-12-24, with the maintainer's storage order). An every-node space's
   holders are the roster, so nothing in this design changes until L2 places holders.
8. "Yes, by name, never default": a space may be opened as later-write-wins, asked for
   by name; every other space keeps both.
9. The reverted disk: "Stated limit now, close in 0.10.0" (section 12).

The coordinator's, taken: an existing space stays later-write-wins until its owner
reforms it explicitly; over-keeping across a fork that spans the reform is the right
price; no dots in spaces that did not ask; for the sweep gate, "held back since when and
by which members" is enough.

## 2. What happens today

`RegisterMerge::merge` (register_map.cpp:494-565) keeps per key the greater (stamp, node
id) and nothing else. It cannot tell a replacement from a concurrent pair, so the lesser
of two concurrent acknowledged writes is discarded with no flag. The forced case
`SimStore.BothSidesOfALongSplitFinishTheSameConditionalMajorityCommitAndTheHealKeepsOne`
shows it. A conflict needs no split: two nodes that write one key before either sees the
other's commit are enough, in a healthy cluster.

## 3. The two rules, and which space has which

A register space's recorded form gains one rule, `concurrent`:

- **`keep_both`**: two acknowledged writes to one key, neither of which had seen the
  other, are both kept until the owner settles them. This document.
- **`later_write_wins`**: today's rule, byte for byte. The lesser of a concurrent pair
  is dropped at the merge. Asked for by name, and the guide's first lines say what it
  costs.

Which a space has:

- A space **founded by 0.9.0** keeps both unless its founder asks for
  `later_write_wins` by name.
- A space **founded before 0.9.0** holds a `DGRGHED1` head and stays later-write-wins
  whatever a host's options default to. It becomes keep-both only by an explicit
  **reform** (section 9). No consumer meets a refused write by upgrading.
- A map reads the rule from the head it is given, not from its options. Opening a
  keep-both head while asking for `later_write_wins` by name is refused at the open:
  nothing reforms backwards.

## 4. The encodings

The on-disk layout (v19) is not touched and nothing here needs v20: no journal, ledger,
AAD or object format changes, no migration, no rewrite of an existing space's nodes. A
later-write-wins space's head, leaves and deltas are today's bytes exactly.

What the read found: the head already carries a vector, `RegisterHead::clock`, "the
highest sequence a head has incorporated, per author" (record.h:152), every commit has a
`Dot` (author, sequence) whose author is a fresh random id per author chain
(record.h:142-149), and `clock_covers(clock, dot)` exists (record.h:155). What is missing
is the dot on the register.

| Where | Later-write-wins (unchanged) | Keep-both |
|---|---|---|
| Head | `DGRGHED1`; the form is 11 bytes | `DGRGHED2`: the form with its rule byte, then the **reform dot** `R` (24 bytes: the author's 16-byte id and its u64 sequence), the count of unsettled entries and the widest entry (u64, u32) |
| Leaf record | flags: tombstone, expiry | further flags: the writing commit's dot follows (24 bytes); adopted; siblings follow, inline or as one child object; answered marks follow (section 9; a reformed space only) |
| Delta | `DGRGDLT1`, flat registers | `DGRGDLT2`: the same with dots and siblings |
| Tree | one child sequence per record | a second child per record: its siblings' object |

- `R` is the dot of the commit that reformed or founded the space. In a keep-both head a
  register with no dot is one that commit held, and stands as if it bore `R`. Every
  register written afterwards bears its commit's dot. So a reform rewrites no leaf.
- **A leaf's size.** Today's worst leaf is 128 entries (`entry_max_fanout`, tree.h:68)
  of a key of 8,192 bytes, a value of 64 KiB and eight inline refs: about 9.5 MiB,
  against the node bound of 16 MiB (`NodePack::max_node_bytes`). Two 64 KiB registers on
  every key of a full leaf would be 19 MiB, so siblings cannot all be inline. An entry
  keeps inline its value and as many siblings as fit in 1 KiB together (small records
  with two registers, the common case, cost no extra object); the rest go to one child
  object the record names, bounded by a count and past it a child sequence. The worst
  leaf then grows by about 135 KiB. The threshold is a constant of the keep-both form.
  A test writes the worst leaf.
- **Measured (test 24, `TheWorstLeafConflictedOnEveryKeyStaysWithinTheNodeBound`,
  build-host-1, 2026-12-24).** Without the spill, two registers on every key of the worst
  leaf made one node of 17,909,256 bytes against the bound of 16,777,216 (red at
  816ae119e). With it (ab53996e5): one register a key, the largest node 9,478,920 bytes
  and the tree the same; two, the largest node 9,484,168 bytes (5,248 more, the leaf's
  spill references) and the tree 17,914,888 bytes over 128 spill nodes, each within
  `TreeLimits::spill_max_bytes` (1 MiB). The other conditions held: a later-write-wins
  leaf of the largest register is today's bytes (a); a spilled sibling is counted,
  collected and claimed (b, c); siblings past one spill node's bound go to a second (d).
  Case 24's green: `HeadsRegister*:HeadsTree*:HeadsReplica.*:HeadsReconcile.*`, 210 of 210.
- A build that does not know `DGRGHED2` cannot decode it and does not misread it
  (section 10).

## 5. Entries, tokens and the order

An **entry** is what a key holds: one or more registers. Each register has a **token**,
32 bytes: the hash of its encoded record with its dot. A token names exactly one
register's bytes; a host treats it as opaque. (A version, (stamp, node id), does not
name one register: a node that lost its disk writes again under its node id and Lamport
stamps can repeat, register_map.cpp:739.)

The order of two registers is: a tombstone first under `tombstone_wins`; then (stamp,
node id), as ruled 2026-11-20 (`register_before`, register_map.cpp:826-829); then the
token. It is total and the same on every node. The entry's **value** is its greatest
register that has not expired; the others are its **siblings**.

## 6. The merge

Per key, with L's entry and head clock and R's:

- a register of L is kept if R's entry holds it too (the same dot), or if R's clock does
  not cover its dot (R never saw it);
- otherwise it is dropped: R saw it and no longer holds it, so a later write replaced or
  settled it;
- and the same for R's against L.

It reads no common ancestor and nothing of the node that runs it, so every reconciler of
a pair mints the same commit (H8). It is one rule for a put against a put, a remove
against a put (a tombstone is a register) and a key one side no longer holds.

- **Equal content** (value, refs, tombstone, expiry) is not a conflict: one register is
  kept, the greater. Two removes, or two sides writing the same bytes, show no sibling.
  Equal meaning with different bytes (a record that carries who and when) is a conflict.
  **A known non-associativity (accepted by the coordinator, 2026-12-24).** With x at A
  and y at B alike in content, and C having seen y and overwritten it with z: (A,B)
  then C gives {z}, since the one kept of x and y may be y, which C's clock covers; A
  then (B,C) gives {x, z}, since x was never seen by C. Nothing a writer had not seen
  is lost in either: z's writer saw that content. The two results merged give {z} (the
  first holds no register of x's dot and its clock covers it), so every node converges.
  Keeping both of an equal pair stored and hiding one from reads would be strictly
  associative, but a token would then no longer name what a host was shown. A named
  case asserts both groupings and their merge.
- **One dot with two contents** (a forked author chain) is two registers, two tokens.
- **Host origins** in the clock (`clock[identity->origin]`, register_map.cpp:751-754)
  are kept out: coverage is asked only of commit dots.
- **References.** Every register of an entry keeps its refs claimed: the merge's claims
  (register_map.cpp:536-537), the mutation's, and the record shape the collector walks
  all cover siblings. Neither side's objects are collected while the entry is unsettled.
- **Expiry** works per register: an expired sibling is not shown and is swept as an
  expired register is; an expired value yields to the greatest live sibling.
- **Tombstones.** A tombstone is swept only when its window has passed **and** every
  holder's last reported head covers its dot (the caught-up tracker's table,
  caught_up.h:65-88). Today the sweep (register_map.cpp:771) asks nobody, so a put from
  a side that never saw the remove returns alone: a remove is an acknowledged write too.
  During a split nothing is swept. **A member gone for good holds every sweep in
  keep-both spaces until it is retired** (`Nodes::retire()`); the guide says so beside
  how a member is retired, and status says since when the sweep is held and by which
  members. A tombstone sibling is never dropped by the window while its entry is
  unsettled.
- **HLC admission** (`admit_head`, register_map.cpp:419-425) refuses a head stamped
  further ahead of the receiver's wall than `max_ahead`. That delays the merge and
  drops nothing: the head stands on its writer, is owed, and is merged once the wall
  passes the stamp or the space is restamped. Its evidence until then is held 1. Proved
  by a forced test.
- **Restamp** is offline and per holder; a restamped head and a holder of the head it
  rewrote refuse each other until both are rewritten alike (register_map.cpp:900-923),
  so no merge crosses a restamp. It maps the stamps of every register, siblings
  included, by one table, and leaves dots, adopted marks and `R` alone. Tokens read
  before a restamp are stale.

## 7. Writing

A new expectation, `RegisterExpect::settling(tokens)`: the write passes when the entry on
this node's view holds exactly those registers, and replaces them all. A remove settles
the same way. A settle may write a value that is none of the registers (a per-field
merge is that). One commit may settle some keys and put others, all or nothing.

On an entry holding **one** register, `settling` naming that register's token passes: it
is a conditional write by token, stricter than `at(version)` since it names the bytes.
Naming any other set is refused as `stale`. It is one rule in every case (the entry holds
exactly these registers), and it holds in a later-write-wins space too, where an entry
never holds more than one. Naming no token is `absent`.

On a key whose entry holds more than one register:

- `at(version)`: refused, even when the version is the value's.
- `absent`: refused while any register is live.
- `any` (a blind write): refused.

Every refusal is a `RegisterConflict` carrying, for **every** conflicted key the commit
touched, the whole entry: each register's token, version, value, tombstone, expiry and
refs. It says which of three things happened as a value, not text: `stale` (the key
moved; read again), `unsettled` (settle it), or `tombstoned` (a `tombstone_wins` space,
where a key once removed is never written again, register_map.cpp:706: such an entry
settles only as a remove naming every token).

- A commit of several keys with one conflicted is refused whole; one retry can settle
  them all from the refusal.
- Automation that never settles has its writes to that key refused until someone does.
  It is visible: `registers_unsettled` and the widest entry in status, the `unsettled()`
  list, and a warning at most once per interval per space. A space whose owner wants
  the later write to win without being asked is the `later_write_wins` form.
- A settle is a local-view check, as every condition is. Two nodes settling one entry
  differently in a split make a new conflict of two, never a loss; settling alike makes
  equal content, one register.

**The bound.** An entry holds at most one register per **author chain** that wrote the
key unseen by the others: one per member in ordinary running, plus one for each time a
member lost or restored its disk while the entry stayed unsettled. A node writes nothing
more to an entry it sees as unsettled, so an entry does not grow on a node's own writes.
Removed only by a settle or expiry. The node warns when an entry passes the member
count.

## 8. Reading

- `get`, `list`, `list_at`, `get_at` answer one value per key, the entry's value, the
  same on every node that holds the same entry, with the siblings beside it (empty for
  nearly every key). **What a host reading only the value fields sees is what it sees
  today.**
- A value that is a tombstone with a live put as its sibling answers absent, with the
  conflict shown: a host that looks only at the value sees the remove win, and the put
  is held, claimed, counted and listed. `list` and `list_at` carry such a key as an item
  with its siblings, so a mirror built from them sees it.
- `changed(from, to)` and the watch report a key whose entry changed even when its value
  did not; `RegisterChange` gains the siblings before and after.
- `unsettled(space, cursor, limit)`: the keys whose entries hold siblings, in key order,
  paged, bounded per call by leaves read as well as by `limit`. The head's count says
  how many without a walk. An index is the mend if a host needs the list cheap on a
  large space; not in the first cut.
- Status, per node: the members counted in a majority and how many of them show Dagda
  (every member of the roster counts whether or not it runs Dagda; the guide says so).
- Status, per space: `registers_unsettled`, `registers_unsettled_widest`, since when the
  tombstone sweep is held and by which members, and heads refused as an unknown form.
  The unsettled count is of entries as stored; an expired sibling counts until swept.
- What a reader may conclude from `registers_unsettled_widest` (the head's `widest`): no
  entry in the space holds more registers than it says. It is an upper bound, a high-water
  mark, not the size of any entry now: a merge raises it to the widest entry it formed, a
  mutation never raises it (a write never widens an entry), and a settle does not lower it
  while any entry stays unsettled, since finding the new widest would need a walk. It is
  zero exactly when `registers_unsettled` is zero, and set to zero by the commit or merge
  that settles the last entry. So a reader may size a buffer or a page of one entry's
  registers by it, and may not read it as how wide any entry is now (pinned by
  `TheWidestIsAHighWaterMarkUntilNothingIsUnsettled`).
- `conflicts_created` keeps its meaning (equal versions, different bytes).

## 9. The reform

The reform is one ordinary commit, asked for explicitly by a host (a call, never an
option's default). It writes the head as `DGRGHED2` with `R` its own dot, as a full
record (`head_delta` already answers none when the form changes, register_map.cpp:243).
It rewrites no leaf and waits for nobody's acceptance.

- **The check (c).** It is refused, naming them, unless every agreed member has told
  this node it reads the form. Nothing tells a node a peer's build today (the contract
  version is between a host and its own node, context.cpp:182-194), so the word rides
  the node's advert, remembered per member. A member away that said so earlier does not
  block; one never heard on 0.9.0 blocks until it is heard or retired.
- **Founding in a mixed-version roll.** Founding a keep-both space asks the same check.
  A 0.9.0 host that founds a space by default while a member has not said it reads the
  form is refused with a value (`form_not_read`) that carries the members not yet heard.
  It is retryable and nothing is written: the host retries once those members are
  upgraded and heard, or retired. **The node never founds it as `later_write_wins`
  instead**: a space's rule is only ever what its founder asked for, and a host that
  wants the space now on the old rule asks for that by name. The refusal is a value on
  the open's own answer too (Louhi's ask), so a host tells "wait and retry" from a
  failure without reading text.
- **Which members the check counts (Louhi's question; accepted by the coordinator).**
  The word is the node's, not a space's, so a member that has not opened the space
  counts by its build like any other. A member of the roster that runs no Dagda never
  says anything of Dagda and must not block for ever: the check blocks on a member that
  shows any Dagda advert without the word (an older Dagda), on a member not yet heard
  (it may be an older Dagda that is down: it blocks until heard or retired, Louhi's
  mend), and not on a member that has been heard and shows nothing of Dagda. An old Dagda that shows nothing at that moment can then meet the
  head later; that is section 10's case, safe and mended by its upgrade. The check is a
  courtesy against that, never what the design's safety rests on.
- **A member that said so and comes back on an older build** (rolled back): what a node
  remembers of a member is its latest advert, so from that advert on it counts as not
  reading the form and blocks a later reform or founding. A space already keep-both is
  not undone: that member is the old binary of section 10 (it stores nothing of the
  space, serves its own stale head, is owed, and recovers when upgraded). The check only keeps an old binary from meeting a
  head it cannot read; what makes a concurrent old-form write safe is the merge below.
- **Keep-both against keep-both, same `R`:** section 6, a register without a dot tested
  as `R`.
- **Keep-both against keep-both, different `R` (two reforms at once, b):** the lower dot
  governs, a pure function of the two heads. The other side's registers without dots
  that the governing side does not hold alike are written with that side's `R`
  explicitly; those both hold alike stay as they are. A head descended only from the
  other reform may see a register it replaced return as a sibling: an over-keep.
- **Later-write-wins against keep-both (a write on the old form across the reform, a):**
  the old head's clock is not covered by the other's (else it is behind and no merge is
  made), so it holds commits the other never saw, and which registers they wrote is not
  recorded. Every register of the old head that the keep-both side does not hold alike
  (stamp, node, content, tombstone, expiry) and has not answered (below) is kept as a
  sibling, marked adopted. The keep-both side's registers are tested against the old
  head's clock as always. The result is keep-both with the keep-both side's `R`. Nothing
  is judged by a stamp: a node cut off before the reform stamps from its own head.
- **An adopted register bears no dot (the fifth mend; the coordinator, 2026-12-24).**
  Draft 2 put it "under the merge commit's dot". A merge has none to give: the merged
  state is a function of the two heads alone, with nothing of the merging node in it
  (H8, R3; space.h:120-122), so a dot minted there would make two reconcilers mint two
  commits, and a dot in no clock is never covered, so a settle would never carry. An
  adopted register is known by its token, which for a register without a dot is the hash
  of the old form's own record: the same on every node that adopts it, so two adoptions
  of one register are one register.
- **The token's input, exactly.** SHA-256 over the domain string
  `dagda/register/token/v1`, then the register's flat encoding as a `DGRGDLT1` delta
  carries it (register_map.cpp, `write_flat`): the flags byte (tombstone, expiry), the
  stamp (u64), the writing node's id (32 bytes), the commit's wall time (i64), the
  expiry (i64) when the flag says so, the value with its length, the count of refs (u32)
  and the refs in the register's order; then, for a register that bears a dot, the dot
  (author 32 bytes, sequence u64). The key is not in it (a token names a register within
  its entry), nor is the adopted mark, nor anything of siblings. An old build never
  computes one: only a 0.9.0 node does, from the old form's fields as it decodes them,
  so two builds cannot differ on it. The once-by-hand run with a real 0.8.6 binary
  includes one adoption and reads its token on two 0.9.0 nodes.
- **Answered marks: how a settle of a register without a dot carries.** A clock cannot
  say that a register without a dot was replaced. So when a commit on a keep-both head
  replaces or settles a register that bears no dot (an adopted one, or one the reform
  held), the entry keeps an **answered mark** for it: its stamp and its token, 40 bytes.
  A mark is not a register: it is never read, listed, counted as a sibling or claimed
  for. **A remove is a replacement like any other:** a put, a settle and a remove each
  leave a mark for every register without a dot they take out of the entry, so a removed
  adopted register does not return from the next old-form merge, before or after the
  tombstone is swept (the tombstone's own dot says nothing of a register that had none).
  Then:
  - against an old-form head, a register whose token the keep-both entry has marked is
    dropped as answered. This is the coordinator's case: `r` is adopted, the owner
    settles it, a cut-off node writes another key on the old side, and its head, which
    still holds `r` untouched, is merged again; `r` is marked, and does not come back.
  - between keep-both heads, an adopted register of one side is kept if the other holds
    it alike, dropped if the other's entry has its mark, and kept otherwise (the other
    never saw it). The marks of the two entries are joined. A register without a dot
    that is not adopted stands as `R`, as section 6 has it.
  - an entry may be marks alone (its key removed and the tombstone swept): it is kept in
    the leaf, shown to no read.
- **Why not the old register's own stamp as a cover** (the coordinator's two ways, both
  read): a per-node highest stamp answers "this head's history held every write of that
  node up to here" only while a node's writes are one chain. A node that loses its disk
  writes again under the same node id (section 5), so a write of its that only a cut-off
  peer still holds would sit under the cover and be dropped unseen. Marks name one
  register each and err only towards keeping.
- **The marks are bounded and removed.** An entry keeps at most eight, the greatest by
  (stamp, token), the same choice on every node; one pushed out can only let an old
  register come back as a sibling once more, never drop one. A commit writes no mark,
  and sweeps those in the leaves it touches, once every holder's last reported head
  covers `R` (the caught-up tracker's table, as the tombstone sweep asks): no member
  then holds the old form. A member away on the old form holds that sweep; status names
  the members holding it and since when, as it does for the tombstones' hold, until each
  returns or is retired. The cap of eight is metadata whose overflow costs one extra
  settle, not a limit on a user; the limits doc says so in those words. A space founded
  keep-both never writes one: no old-form head of it exists.
- **What still over-keeps:** a register the keep-both side's history replaced on the old
  form, before the reform (nothing was marked then), comes back as a sibling at the
  first merge with an old head that still holds it; and a register whose mark was pushed
  out or swept. Each is settled once and is then marked. It never drops.
- **Later-write-wins against later-write-wins:** today's rule.

## 10. Mixed versions

- 0.8.6 and 0.9.0 nodes run together for later-write-wins spaces exactly as now.
- An old binary that meets a `DGRGHED2` head all the same: its codec cannot decode the
  payload, so the record is not stored and not accepted (`Replica::store_commit` answers
  false, replica.cpp:1756-1760; the history store :1697-1717), the proposer never counts
  it a holder and goes on owing it; a merge that cannot decode sets the other head aside
  until the membership changes, warned and counted (exchange.cpp:1214-1221,
  space.cpp:316-318). It keeps serving and writing its own head, stale. Its writes reach
  the upgraded nodes as an old-form head and are kept by section 9. It recovers when
  upgraded. Nothing acknowledged is lost and nothing is repaired as corrupt.
- 0.9.0 gains a count and a warning for a head refused as an unknown form, for the next
  such change.
- **This section is from reading 0.8.6's code.** It is checked once with a real 0.8.6
  binary beside a 0.9.0 node holding a keep-both space, by hand on a build machine: the
  old node stores nothing of it, serves its own head, and its write is kept after it is
  upgraded. Seen once and reported with the commands; not a standing test (28).

## 11. Evidence

Built first and apart (`feature/commit-evidence`): every commit's evidence says `held`,
`needed` and `members`, finished or short. A majority is of the agreed members, so a
node alone among three keeps its write and answers `short_of_majority`, 1 held of 2
needed. A space that asks no majority answers 1 of 1. `finished` is false for a short
commit, as now.

## 12. The stated limit (ruled: documented in 0.9.0, closed in 0.10.0)

The merge is sound only while a dot names one write. A restart, a lost author file, a
directory copied or put back by cp, tar or rsync (`OwnFiles`, own_files.h:64-73), a
replaced head set and a head lacking an accepted mutation never reissue a dot; a peer's
head that shows this node's author numbered past what it reserved turns the author
(replica.cpp:1866-1894).

**Not detected:** a virtual machine snapshot or a file system snapshot reverted, or a
disk image written back, on a node that then takes a write before it hears its members.
That write bears a dot the peers' clocks already cover.

- Inside the history a peer still keeps (re-rooted at 256 records or 64 MiB,
  exchange.h:112-113: none to about 256 commits of that space, no bound in time), the
  head is told as a fork for certain only when a non-merge commit in the covered head's
  history is covered by the other head's clock and is not an ancestor of the other by its
  links; a cut met inside that walk means not a fork, 0.8.6's behaviour, within this limit.
  Being covered by clock and not an ancestor by the links (replica.cpp:1018-1047) is not
  enough alone: after an ordinary three-way heal, Z = merge(P, Q) and Y = merge(P, merge(Q, R))
  give clock(Y) > clock(Z) with no link from Z, and every register Z alone kept would come
  back (amended at the coordinator's word, 2026-12-24). The reconciler tells the register
  merge, coverage is not trusted for that merge, and every register either side holds that
  the other does not hold alike is kept. The restore mark is raised and the author turned.
- Outside it the reverted head is pruned as behind by clock, with its write. **This is
  0.8.6's behaviour too, it is not closed in 0.9.0, and the guide states it plainly.**
- 0.10.0 closes it in v20: the head clock carries each author's latest commit hash, so a
  fork is told with no links. The head clock's missing removal (an author entry is
  never dropped) goes with it.

## 13. The consumers' spaces

Each owner's own answer, 2026-12-24; every owner asked has answered. An existing space stays
later-write-wins until its owner asks. Where an owner's settling rule is its session's
proposal and not yet the maintainer's, the row says "proposed".

| Consumer | Space | Writes | Rule and settle |
|---|---|---|---|
| Lugh | every space it opens, in the domains lugh/scope and lugh/secrets; none holds data today, all founded on 0.9.0 or later | versioned, never blind, from every node | keep-both as founded. A fixed rule per kind, equal bytes from two settlers: attributes merge per field; removed, disabled and revoked are live values that win (no `tombstone_wins` space); a credential change keeps the newest and revokes the losing branches' sessions in the same commit. Applies the same merge on read while siblings are present |
| Louhi | one records space: projects, quotas, task definitions, tasks, task stops, task and node statuses | projects, quotas, definitions and stops blind from any node; each task from the node that took the call; statuses from the node they describe | keep-both, by a reform made only by a Louhi release that serves settling (waits on Dannan 0.16.0's kit). Fixed rule with equal bytes only where versions mean the same (two stops, records alike but for times); a node settles its own statuses with its next report; projects, quotas and definitions that differ wait for a person, so entries can stay unsettled long |
| Lir | retained messages | blind put or remove, one key a commit, any node, no majority | later-write-wins by name |
| Lir | client ids | claim blind (up to 1,000 a commit), refresh `at(version)`, reclaim `absent`; no majority | later-write-wins by name |
| Lir | wills | one writer per key, a majority asked | keep-both (proposed; the wills design is to be redone and goes to the maintainer, the settle with it) |
| Kvasir | one head space, founded on 0.9.0 or later: `manifest/<range>` | conditional, never blind, by whichever node folds; either side may fold and the manifests may differ | keep-both. Settles itself: reads the range's agreement register (a majority), writes the manifest it names, naming every token; if out of reach or none named, nothing is settled and every reference stays held |
| Epona | every space it opens, all new on 0.9.0 or later | versioned, from every node, a majority asked; blind only for records derived again from Agreement | keep-both. A fixed rule per kind (a per-field merge, or derived again), equal bytes. Proposed |
| Manannan | manannan/keys, zones, upstream, nodes, admin | coordinator keys by the lease holder (blind but for fence/retire), per-node keys one writer, zone heads and update keys versioned from many nodes, materialised sets blind and deterministic | keep-both for all, by reform at its 0.9.0 one-way stop. Per key kind: recompute (materialised sets), keep the greater generation (keystate), union (retired), drop both and ask again (sign), to the operator (a zone head, an update key, a target). A first reading, to be confirmed key by key |
| Aonbharr | a tenant's paths, one space per tenant | PUT `at(version)` or `absent` with a bounded retry, DELETE blind; a majority asked | later-write-wins by name: two PUTs at once, one stands, HTTP's meaning. Cost accepted by name. Proposed |
| Aonbharr | the tenants' records, one space | never blind, a majority asked, under a lease | keep-both. A retired record beats any other; otherwise the value is served, each node warns, and the operator's next change names every token. Proposed |
| Tir ML | `tirml.checkpoints`: `run/<run>/latest` | one blind put per checkpoint by the leading learner (each side's in a split); no majority | the existing space stays later-write-wins, no reform asked. Founded on 0.9.0: keep-both, every put a settle naming the tokens read, the record with the highest masters' version kept, ties by its SHA-256. Proposed |
| Anghammarad | ang.agreement, ang.mail.0, ang.keep, ang.dir, ang.queue, all founded on 0.8.6, one writer node today | versioned (agreement, refresh tokens) and blind (the rest) | later-write-wins until it runs across nodes, then a reform to keep-both with a fixed rule per space: greater (epoch, node) with maxima of the counters; re-applied as a late change; the union of refs; per kind in the directory; a remove wins in the queue |
| Hearth | credentials (one key a person); the cluster's settings; both new | versioned, never blind, any node, a majority asked | keep-both. A fixed per-field rule, a revocation beating a value. Proposed. What must happen once only is on Dannan agreement, not here |
| Mimir | none in what it ships: everything is under agreement on DurableStore. (Checkpoint pointers: a stopped branch, no space founded in any deployment; if ever revived it would be founded on 0.9.0 or later, written per shard by whichever node checkpoints, and its rule and settle are not designed: it would go to the maintainer with the revival.) | | |
| Ath | none: head spaces with its own merge, no register space | | |
| Macha | none: it opens Dagda with heads off, so no register space exists | | a space it ever opened would be new and keep both |
| Dagda | leases | not a register space: one head, a majority of the members | unchanged |

What the answers rely on, all as designed: a later-write-wins space is founded without
the form check and its bytes are today's; naming `later_write_wins` when opening a space
founded before 0.9.0 is accepted; `settling` works in both kinds of space; held, needed
and members come on every commit in both; a `get` is a read of this node's own head and
answers the entry with its siblings without waiting on anyone; a register does not
record whether its commit reached its majority.

## 14. What a host that never settles pays

Per conflicted key: its registers (section 7's bound) and their objects stay claimed;
writes to that key are refused; reads show the value with the siblings beside it; status
and `unsettled()` name it. Unconflicted keys behave as today.

## 15. Tests, red first

Each is forced, not waited for, and written before its code.

1. The split case rewritten: both acknowledged values held after the heal on all three
   nodes, one value read on each, the other its sibling.
2. A three-way split with a partial heal first: three registers.
3. A remove against a put: a conflict, whichever is the value; `get` answers absent with
   the conflict shown when the tombstone is the value.
4. A settle: one register on every node after; the settled registers' refs released,
   the kept one's not.
5. Two settles of one entry in a split: differently, a conflict of two; alike, one.
6. A restart between the heal and the settle: the siblings are on disk.
7. One register per author chain at most, over repeated splits.
8. Equal content from both sides: no sibling. Equal meaning, different bytes: a sibling.
9. Each expectation against an entry with siblings: `at`, `absent`, `any` refused with
   the entry and the reason as a value; `settling` with the wrong tokens refused, with
   the right ones passes. `settling` on an entry of one register: its token passes, any
   other is refused as stale.
10. The collector frees neither side's objects while the entry is unsettled.
11. An unsettled tombstone sibling outlives the tombstone window.
12. A tombstone older than the window on one side of a split, a put on the other: both
    kept at the heal; a sweep held by a member away, shown in status, released when it
    is retired.
13. A multi-key commit with one conflicted key: refused whole, every conflicted entry in
    the refusal; one commit settling one key and putting another.
14. Equal versions with different bytes: two tokens, a settle names one of them.
15. The value expired with a live sibling: the sibling is read.
16. A member that loses its disk in the middle of a split and rejoins with a fresh
    author chain: its earlier write, held by a peer, is kept and never mistaken for a
    new one.
17. Sibling growth over repeated disk loss: bounded by the author chains, warned past
    the member count.
18. A reissued dot inside the peers' history: both writes kept, the restore mark raised. With it, red first: (18a) the three-way heal (P, Q, then Q merged with R) yields no false sibling and no superseded register comes back; (18b) a reissued dot on another key is kept as a fork.
19. A head refused by HLC admission is merged once the wall passes its stamp, its write
    the value or a sibling.
20. The reform: (a) a node cut off before it, its stamps behind, writes on the old form
    after it in real time: kept at the heal; (b) two reforms at once on two sides: one
    head on every node after the heal, nothing dropped; (c) refused while a member has
    not said it reads the form, naming it; a member that said so and returns on an older
    build blocks the next reform, and a space already reformed stands; (d) founding a
    default space refused with the member named, nothing written and no later-write-wins
    space made, then passing once the member is heard; (e) the coordinator's case: an
    adopted register settled, another key written on the old side, that head merged
    again: the settled register does not come back, on any node, and two reconcilers of
    each merge mint one commit; (f) a node that wrote on the old form loses its disk and
    writes again under its node id while a cut-off peer alone holds its earlier write:
    that write is adopted at the peer's heal, not dropped as answered; (g) the ninth
    mark on one entry pushes out the least, and the marks are swept once every holder's
    reported head covers `R`, held while a member is away on the old form with status
    naming that member; (h) an adopted register removed, the tombstone swept, the old
    head that still holds it merged again: it does not return.
21. A head of a rule byte this build does not know: not stored, own head serves,
    counted, taken once the build knows it.
22. A space opened before the reform reads and writes after it; later-write-wins asked
    by name on a keep-both head is refused at the open.
23. A later-write-wins space founded by name: the lesser of a concurrent pair is dropped
    at the heal, as today, and its bytes are today's.
24. The worst leaf: every key of a full leaf conflicted with the largest registers, the
    node within its bound.
25. Restamp on two holders of a head with a conflicted entry: the same bytes on both,
    siblings and their order kept, old tokens refused as stale.
26. The merge's properties: commutative, associative, idempotent; two reconcilers, one
    commit.
27. `get`, `list`, `list_at` for a host that reads only the value fields: unchanged;
    `changed` and the watch gain a notice when siblings change.
28. Not a standing test: section 10 run once with a real 0.8.6 binary, by hand, reported
    with its commands.

## 16. What it touches

The head, leaf and delta codecs; the merge; the mutation, the sweep and the new
expectation; the tree's record shape and the collector's walk; the read, list, changed
and watch answers through `RegisterMap` and `Context::Registers`; the reform and its
check; the advert byte; restamp; status; the guides; the tests above.

## 17. Settled and open

- Accepted by the coordinator: the names `keep_both`, `later_write_wins`, `settling`,
  `unsettled`; the 1 KiB inline threshold, subject to test 24 as a measured run.
- Open: each consumer's row in section 13 (Dagda collects them; the coordinator chases
  who has not answered). Two things Epona relies on, both as sections 5 and 7 say: a
  token is opaque and the same on every node for one register's bytes; one retry can
  settle every conflicted key of a commit from its refusal.
