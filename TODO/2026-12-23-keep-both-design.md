# Keep both: no acknowledged register write is dropped at a heal (design, draft 1)

Status: draft 1, 2026-12-23, for the coordinator and then the maintainer. No code yet.
Read against the 0.9.0 candidate (9f4855d73); file and line references are to it.

## The rulings this answers

The maintainer, 2026-12-23: "accept the loss - no"; a node alone "must persist it"; and,
answered interactively to the coordinator the same night:

1. "Kept, not yet safe": a cut-off node persists the write and answers with how many disks
   hold it (1 of 3). Nothing is dropped at the heal. No answer claims more than is true.
2. "Keep durable, add evidence".
3. Siblings go "Only when the owner settles": the strict form.

The consumers' requirements (Aonbharr, Kvasir, Louhi, Manannan, asked directly): every
sibling's references stay held; a put against a remove is kept as a conflict; get, list,
list_at and changed show siblings, with an answer for a host that settles nothing; one
value for a read, the same on every node that merged both; a bounded list of unsettled
keys and a write that settles one by naming the versions it saw; what `RegisterExpect::at`
and `absent` mean on a key with siblings; `held` and `needed` on a finished commit.

## What happens today

`RegisterMerge::merge` (register_map.cpp:494-565) keeps per key the greater (stamp, node
id) and nothing else. It cannot tell a replacement (b was written by a node that had seen
a) from a concurrent pair (neither writer had seen the other), so the lesser of a
concurrent pair is discarded with no flag. The forced case
`SimStore.BothSidesOfALongSplitFinishTheSameConditionalMajorityCommitAndTheHealKeepsOne`
shows it: both sides' conditional commits are acknowledged and one value is read nowhere
after the heal.

## The layout answer

**The on-disk layout (v19) is not touched, and nothing here needs v20.** No journal,
ledger, AAD or object format changes; no migration; no rewrite of an existing space's
nodes. What changes is the register space's own three encodings, each additively, and
only in a space whose recorded form asks for it.

What the read found:

- **The head already carries the vector.** `RegisterHead::clock` is a `HeadClock`
  (record.h:152), "the highest sequence a head has incorporated, per author", and every
  commit has a `Dot` (author, sequence) whose author is "a fresh random id per author
  chain, never a node id" (record.h:142-149). `clock_covers(clock, dot)` exists
  (record.h:155). The merge joins the two clocks (register_map.cpp:512), a delta carries
  the entries that moved (:245-252). So "had this head seen that write" is already
  answerable for any write whose dot is known. The sketch's per-node highest stamp is
  not needed, and would have been wrong for a node that lost its disk and came back
  (Lamport stamps can repeat; a fresh author chain cannot).
- **What is missing is the dot on the register.** A register in its leaf is: flags (u8),
  stamp (u64), node id, written_ns, an optional expiry, the value, then its refs as none,
  inline, or a child sequence (register_map.cpp:62-83, :285-300). It names the node that
  wrote it and the stamp, not the commit's dot. The flags byte uses two bits and a reader
  refuses any other (:76, :348).
- **The head's form is fixed-width.** `write_form` is the stamp kind, the tombstone kind,
  the window and one byte 0 or 1 for `tombstone_wins` (:114-135); a reader refuses any
  other value. After the form come the highest stamp and, only when present, the 40-byte
  restamp record (:160-166); `finish()` refuses anything further.
- **The delta carries registers flat** (key, then `write_flat`, :206-221), under the
  magic `DGRGDLT1`; `form_version` reads the digit (record.h:208-210).
- **The tree's record shape names one child sequence** (`TreeRecordShape::child_root`,
  tree.h:192-198); the node-level shape already holds several (tree.cpp:576, :604-611).

So the change, all of it in a keep-both space only:

| Where | Today | Keep-both |
|---|---|---|
| Head | `DGRGHED1`; form is 11 bytes | The same bytes, with the form's rule byte taking a second bit (`keep_concurrent`), and a count of unsettled keys (u64) written after the highest stamp under head form 2 (`DGRGHED2`) |
| Leaf record | flags: tombstone, expiry | Two more flags: the writing commit's dot follows (40 bytes); siblings follow the refs (a count, then each one's fields, dot and refs) |
| Delta | `DGRGDLT1`, flat registers | `DGRGDLT2`: the same with the dot and the siblings |
| Tree | one child sequence per record | several per record (a sibling with more than `child_inline_max` refs has its own) |

A record with neither new flag is byte for byte today's record, so no existing node of
the tree is rewritten: a register gains its dot when it is next written.

**A node that does not know the form refuses the space, loudly.** Its reader throws
DecodeError on the head ("bad register map head"), on the flags ("bad register flags")
and on the delta. It never misreads, and it never merges such a space by the old rule,
which is what must not happen. A test proves the refusal is said and counted (to write).
So the form is asked for on a space only once every node runs a release that has it.

## The rule

A space's form gains one rule, `concurrent`: `greater` (today) or `keep`. Recorded in
every head like the rest of the form, so two nodes cannot disagree.

**An entry** is what a key holds: one or more registers, each with its dot. The entry's
**value** is the greatest by the space's order (`register_before`, tombstone_wins
honoured), exactly as today: every read answers it, the same on every node that holds the
same entry. The others are its **siblings**.

**The merge**, per key, with L's entry and clock and R's entry and clock:

- a register of L is kept if R's entry holds it too (the same dot), or if R's clock does
  not cover its dot (R never saw it);
- otherwise it is dropped: R saw it and no longer holds it, so a later write replaced it
  or settled it;
- and the same for R's against L.

This needs no common ancestor and no clock of the merging node, so every reconciler of a
pair still mints the same commit (H8). It is the one rule for a put against a put, a
remove against a put (a tombstone is a register: it can be the value with a live sibling,
or a sibling), and a key one side no longer holds at all (a register the other side saw
and swept is not brought back, which today's merge does).

Two registers of an entry whose content is equal (value, refs, tombstone, expiry) are not
a conflict: the greater is kept. Two sides that each write the same thing (Louhi's stop
key, Kvasir's one manifest) never show a sibling.

**References.** Every register of an entry, value or sibling, keeps its refs claimed: the
merge's claims (register_map.cpp:536-537), the mutation's, and the record shape the
collector walks all cover the siblings. Neither side's objects are collected while the
entry is unsettled.

**Expiry and tombstones.** An expired sibling reads as absent and is swept as an expired
register is. A tombstone sibling is not dropped by the tombstone window while the entry
is unsettled: dropping it would settle the conflict for the put with nobody deciding.

## Writing to a key with siblings (strict settle)

A new expectation, `RegisterExpect::settling(versions)`: the write passes when the entry
on this node's view holds exactly those versions (value and siblings), and replaces them
all. A remove settles the same way. The versions are `RegisterVersion` (stamp, node id),
as `at()` names today; a host never sees a dot.

What the other expectations mean on a key with siblings:

- `at(version)`: refused, even when `version` is the value's. The writer read one value
  of several.
- `absent`: refused while any register of the entry is live. If every register is a
  tombstone they are equal content and already one.
- `any` (a blind write): **refused, with the entry's versions in the refusal**
  (recommended; see the choice below).

Every refusal is a `RegisterConflict` carrying the whole entry, so a host that wants
"the next write wins" does it in two calls, knowingly: write, be refused with the
versions, write again settling them. That is the host's decision, made with both values
in hand, which is what "reach the owner" requires.

A settle is still a local-view check, as every condition is. Two nodes that settle one
entry differently in a split make two new concurrent registers: a new conflict of two,
never a loss.

### The choice inside strict: what a blind write does

- **A. Refused (recommended).** Nothing is ever replaced unseen. The entry cannot grow
  while it is unsettled on a node, because that node writes nothing more to it: the
  registers of an entry are at most one per side that wrote the key in the split, so at
  most one per writing node (a node that lost its disk mid-conflict can add one, as a
  new author chain). The cost: a host that never settles cannot write that key again
  until somebody does. Its reads go on as before.
- **B. Accepted, replacing the value and leaving the siblings.** An unaware host keeps
  writing. The cost: the entry grows by one register for every later split in which the
  key is written on both sides, with no bound but the host's settling, under a leaf that
  has a hard size. That is growth with no removal under a hard limit, which this project
  counts as a fault of the design, so B is not recommended.

## Reading

- `get`, `list`, `list_at`, `get_at` answer one value per key, the entry's value, as
  today. **A host that settles nothing and reads nothing new sees exactly what it sees
  today**, on every node alike: this is the answer to Louhi's question.
- Each answer gains the siblings (empty for nearly every key) beside the register:
  additive fields.
- `changed(from, to)` and the watch report a key whose entry changed even when its value
  did not (a sibling arrived or was settled); `RegisterChange` gains the siblings before
  and after. A host that ignores them sees a notice whose value is unchanged.
- `unsettled(space, cursor, limit)`: the keys whose entries hold siblings, in key order,
  paged. Draft 1 walks the tree and filters, bounded per call by a count of leaves read
  as well as by `limit`, returning its cursor either way; the head's count says how many
  there are without a walk. An index (a second small tree of the unsettled keys) is the
  mend if a host needs the list to be cheap on a large space; not in the first cut.
- Status: `registers_unsettled` per space, from the head's count.
- `conflicts_created` keeps its meaning (equal versions with different bytes).

## What a host that never settles pays

- Space: per conflicted key, at most one register per node that wrote it in the split
  (each at most 64 KiB and 4,096 refs), and their objects stay claimed.
- Writes to that key are refused (choice A) until it is settled.
- `list` and `get` show the value; the siblings ride beside it; `registers_unsettled`
  is not zero and `unsettled()` names the keys.
- Nothing else: unconflicted keys behave as today.

## How an existing space takes the form

Today a form never changes: opening with another is refused (register_map.cpp:960-964),
a mutation on another is refused (:697), and two heads of different forms do not merge
(:506-509). Keep-both adds one change of form, `greater` to `keep`, made by one explicit
commit (`reform`), which:

- is made only when **every member** holds the parent head, and finishes only when every
  member holds the reform (the evidence says who). A member away refuses it. This is the
  point of the rule: at that instant no acknowledged write exists that some member lacks,
  so every register without a dot is one every head has seen;
- changes nothing in the tree. A register without a dot is replaced by any register with
  one, and two without are ordered as today (they are equal on every member anyway).

A head of the old form meeting a reformed one can then only be a disk put back from
before the reform; it is refused as two forms are today, loudly. A new space is founded
with the form and needs none of this. Founding entries (stamp zero, no node, no dot) are
registers every head has seen. `dagda-restamp` moves stamps and leaves dots alone; a
sibling's stamp is moved with the rest.

## Evidence on every commit ("Kept, not yet safe")

Separate from keep-both and first (0.9.0): every register commit's evidence says how many
nodes hold it and of how many: `held`, `needed` (when the space asks for a majority) and
the count of members. Today the count is taken and thrown away on success
(`(void)confirm_majority`, space.cpp:437) and filled only when short (context.cpp:692-699).
A node alone answers 1 of 3. Red first.

## Where it lands: the facts for the maintainer's choice

- It does not need v20 and does not depend on anything in 0.10.0. It can be a release of
  its own.
- It is not small: the leaf, delta and head codecs; the merge; the mutation and the new
  expectation; the tree's record shape and the collector's walk; the read, list, changed
  and watch answers through `RegisterMap` and `Context::Registers` (both forms); the
  reform commit; status; the guides; and the tests below with a property test of the
  merge (any order, any grouping, twice over gives one head).
- 0.9.0 as it stands neither adds the loss nor widens it: 0.8.6 merges the same way.
  With the docs corrected and the evidence on every commit, it says plainly what it
  lacks.
- This session's recommendation: 0.9.0 goes out saying so; keep-both is the next thing
  built, ahead of the v20 work, as its own release.

## Tests, red first

1. The split case rewritten: both acknowledged values are held after the heal, on all
   three nodes, the same value read on each, the other as its sibling.
2. A three-way split: three registers, one per side; a partial heal first.
3. A remove against a put: kept as a conflict, either as the value.
4. A settle: the entry is one register on every node after; the settled registers' refs
   are released, the kept one's are not.
5. Two settles of one entry in a split: a conflict of two, nothing lost.
6. A restart between the heal and the settle: the siblings are on disk.
7. One register per writing node at most, over repeated splits (choice A).
8. Equal content from both sides: no sibling.
9. Each expectation against an entry with siblings: `at`, `absent`, `any` refused with
   the entry; `settling` with the wrong set refused; with the right set passes.
10. Sibling refs held: the collector frees neither side's objects while unsettled.
11. An unsettled tombstone sibling outlives the tombstone window.
12. The reform: refused with a member away; after it, a register without a dot is
    replaced by one with; a head of the old form is refused.
13. A node without the form refuses the head and says so.
14. The merge's properties: commutative, associative, idempotent; H8 (two reconcilers,
    one commit).
15. list, list_at, changed and the watch for a host that reads only the value: unchanged.

16. A member that loses its disk in the middle of a split and rejoins with a fresh author
    chain: its earlier write, held by a peer, is kept and never mistaken for a new one.

## Ruled since draft 1 (the maintainer, 2026-12-23, through the coordinator)

- "Hold 0.9.0 for it": keep-both is part of 0.9.0, which is not tagged until it is in
  and gated. This session's recommendation (0.9.0 first) was put and not taken.
- "Refuse, showing both": the blind write is choice A.
- Draft 2 owes: whether a new register space takes `keep` by default; how each
  consumer's existing spaces are reformed; the leaf-size measurement.

## Open, to settle before code

- Whether `reform` may instead be offline (a tool, as restamp is). Draft 1 says online,
  with every member present.
- The size of a leaf holding conflicted entries against the node store's object bound:
  to measure before the codec is fixed.
- Whether the lease space and a host's own opaque head spaces want the same rule: not
  asked for; leases count members and refuse the minority already.

## Findings on draft 1 (the coordinator's second reader, 2026-12-23; each to be answered in draft 2)

The reader checked the draft against record.h, register_map.h and register_map.cpp. The
merge rule held: commutative, associative and idempotent over three-way and staged
heals; settle against a write and settle against settle keep both; a restart between
heal and settle loses nothing. The findings are the reader's, not yet verified here:
answer each with the line that settles it, or show it wrong. **No code until the
coordinator has draft 2.** The coordinator ranks 4 and the HLC case of 8 first: each is
another way an acknowledged write is dropped. If either cannot be closed inside this
design, say so plainly and it goes to the maintainer.

1. **The reform is not fenced.** Between minting the reform on head H and every member
   holding it, another member can acknowledge an old-form write on H; two forms never
   merge (register_map.cpp:506-509), so that write is stranded. A member away for ever
   blocks the reform; joins mid-reform are unsaid. Mend offered: each member persists a
   write fence on H before the reform is minted, the roster corrected first.
2. **After the reform every open map refuses the space:** `_options.form` is const
   (register_map.h:423); `check()` (:965), `edit()` (:697) and `head_delta` (:243)
   refuse a form that differs from the opened one. Say how an open map takes the new
   form, and that the reform travels as a full record.
3. **A settle names (stamp, node), which does not name one register:** stamps repeat
   after disk loss and the node id is reused (:739). Two siblings can share a version,
   so a settle naming it discards one the owner never saw; equal order also leaves "the
   value" undefined (`register_before`, :826-829). Mend: the settle names the dot (an
   opaque per-register token), and the order breaks ties on the dot.
4. **The rule is sound only if a dot names one write and clocks have no gaps.** A
   restored disk image or a clone that continues an author chain reissues a dot; the
   other side's clock covers it and an acknowledged write is dropped silently. And
   `clock[identity->origin] = identity->sequence` (:752) puts host-supplied sequences in
   the same clock. Show a chain can never resume from old state (or what detects it),
   and keep origins out of the coverage test.
5. **"One sibling per writing node" is one per author chain:** each disk loss or rejoin
   can add one, removed only by a settle. State the true bound, and what holds a leaf's
   size (sibling bodies out of line?).
6. **Refusing a blind write wedges more than the draft says;** say what each does: a
   multi-key commit with one conflicted key (all or nothing, register_map.h:343); an
   `at()` retry loop (a distinct refusal it can tell from a lost race); a key written by
   automation that never settles; a `tombstone_wins` space where a put can never settle
   (:706). The ruling stands; the API and the guide must make these plain and status
   must make a wedged key visible.
7. **A tombstone swept before the heal** on the side that never saw the put (:771): the
   remove vanishes and the put returns with no sibling. A remove is an acknowledged
   write too. Hold it or show why it is not a loss.
8. **Unsaid:** what get and list answer when the value is expired or a tombstone and a
   live sibling remains (the acknowledged put is then invisible, :1063, :1098); whether
   the unsettled count includes expired siblings, and that expiry works per register;
   `RegisterConflict::found` holds one register (register_map.h:213); test 15 says
   "unchanged" while the watch gains notices; **a head refused by HLC admission
   (:419-425) is never merged, so its write is not kept: is that an acknowledged write
   dropped?**; which bytes win when one dot carries different stamps after a restamp.
9. **Mixed versions:** an old node throws (rule byte :132, head magic :178, flags
   :76/:348, delta :226/:467) and cannot misread; say what a DecodeError from a peer's
   record does upstream (a loud refusal of that space, or the peer treated as corrupt
   and repaired against), with a test. The table's head row is ambiguous between
   DGRGHED1 and DGRGHED2.

Tests to add: the reform racing a write; equal versions with different bytes; a reissued
dot; a multi-key commit with one conflicted key; a tombstone swept before the heal;
sibling growth over repeated disk loss; the value expired with a live sibling.

## What the consumers need said (for draft 2 and the guide)

- Lugh (from its P8.3; writes are versioned, never blind; every Lugh node takes writes):
  how the owner reads a conflicted key's versions and names the outcome; **whether a
  settle may write a merged value that is none of the versions** (a per-field merge is
  exactly that: yes by this design, a settle is an ordinary put that names what it
  replaces); whether a read of a conflicted key answers the versions or refuses; whether
  "Kept, not yet safe" is in the write's own answer.
- Louhi: list, list_at and changed for a host that settles nothing; a put against a
  remove. Kvasir: every sibling's references held. Manannan: the API when settled.
- **Lir (2026-12-23; a real case for the old rule surviving, by asking):** retained
  messages (key = topic) and client ids (key = client id, up to 1,000 claims in one
  all-or-nothing commit) are blind puts from any node, both sides of a split writing one
  key is normal, and Lir's settlement is always "keep the greater (stamp, node id)":
  MQTT wants the last message. Under `keep` with refused blind writes a topic could not
  be updated after a heal until settled, and one conflicted client id would refuse every
  other CONNECT in its commit. Its question (a): may the owner declare that rule when
  opening the space, so Dagda settles by it. **That is the form's `greater` value, asked
  for by name; whether it survives is the maintainer's (it touches "only when the owner
  settles"): put through the coordinator, recommended yes, named for what it does
  (last writer wins, the loser dropped at the heal), never the default.** Its other
  questions for draft 2: does a refusal carry every conflicted key of the commit or the
  first; is a settle one conditional commit naming the versions; two nodes settling one
  key at once with the same choice (equal content: one register, no conflict); put
  against remove, two removes (equal content: none), equal bytes (none), an expired
  value against a live one; what list, get, get_at, changed and heads().watch() show;
  sibling refs held (yes); whether `finished` stays true for "kept, not yet safe"
  (Lir accepts a CONNECT on `finished`). Wills: one writer per key, two removes possible.

## Read for finding 4 (2026-12-23; the facts, the answer still to write)

A dot is `{_author.id, _author.reserved}` (replica.cpp:487-512). `reserved` is persisted
before the dot is returned (:505-506), so a restart never reissues one. An author chain
is left for a fresh random author when: the author file is missing (:456-468, the node
id never reused as an author); the head set was replaced (:494-496); the head lacks a
mutation this node had accepted (:497-498); the directory is a copy, told at open by
`OwnFiles::settle` comparing the recorded identity of its own file (own_files.cpp:250-265,
`Opened::copy`, a restore mark and a turn); or a peer's head shows this author numbered
past what this node reserved (:499-500 and replica.cpp:1860-1895, `found_by_peer`).
**What is left:** a directory rolled back in place with its file identity unchanged (a
snapshot revert) on a node that then writes while cut off: it reissues dots the peers'
clocks cover, and nothing on its own disk can tell. Options to weigh in draft 2: the
merge treats one dot with two contents as two registers and raises the restore mark
(catches it only while the peer still holds the original); the register's token is the
dot plus the commit's hash, and coverage is asked of the head's history, not its clock;
or the chain's author is renewed at every open (closes it, and grows the clock by one
entry per restart, which needs a removal rule). To read next: replica.cpp:1860-1895,
what `_options.identity` is, and `clock[identity->origin]` (register_map.cpp:751-754).

## Louhi on draft 1 (2026-12-24; for draft 2)

- **Correction:** its stop key will show siblings: the meaning is equal, the bytes are
  not (who asked, why, when); projects and quotas hold a time too. Louhi settles those by
  a fixed rule, so two nodes settling at once write equal bytes. Strike the draft's
  "Louhi's stop key" as an example of equal content.
- **A conflict needs no split:** by the merge rule two nodes writing one key before
  either sees the other's commit is enough, in a healthy cluster. True, and intended by
  the ruling (both were acknowledged); the guide must say it in its first paragraph, and
  it is the second reason, with Lir's, that a space may need to ask for `greater`.
- Needs: (1) a refusal carries every register of the entry with version and value,
  tombstones included; (2) one commit may settle one key and put another, all or
  nothing; (3) list, list_at and changed carry the siblings' values and versions (it
  serves reads from a mirror built from those three); (4) `settling` accepts a set whose
  registers all name one node id (a node that lost its disk meets its own old register
  held by a peer): a further reason the settle names per-register tokens, finding 3.
- Question: who makes the `reform` commit on an existing space, the host at start or an
  operator. Louhi's plan: its TODO/2026-12-24-settling-records.md, feature/dagda-090.
  Owed: tell Louhi when draft 2 or the API is on develop.

## Finding 4, read further (2026-12-24; conclusions for draft 2, to check by test)

- The replica already catches a restored author two more ways. A head arriving that
  shows this node's author numbered past what it reserved turns the author
  (replica.cpp:1866-1870). And when this node accepts its own commit while it holds a
  head that does not descend from it yet bears its number, that is "certain evidence;
  the commit is made again" under a fresh author (:1877-1894, `numbered_elsewhere`).
- **The remaining case, exactly:** a directory reverted in place (file identity
  unchanged), the node cut off, a write acknowledged alone under a reissued dot (A, n),
  then the heal. The peer's clock covers (A, n); by the draft's rule the write is
  dropped. The evidence is there to be used: the reverted head's clock is covered by
  the peer's, yet the head is not the peer's ancestor by history
  (`accepted_head_is_ancestor_locked`, `Behind::by_clock` against `by_history`). With
  unique dots a covered clock implies ancestry, so "covered and not an ancestor" is a
  forked author chain.
- **Mend proposed for draft 2:** the reconciler hands the register merge the fact
  "these two heads fork an author"; the merge then keeps every register of either side
  that the other does not hold byte for byte (coverage is not trusted for that merge),
  the restore mark is raised and the author turned. It over-keeps (a replaced register
  can return as a sibling) and never drops; the event is a revert, which is rare and
  loud. One dot with two contents is two registers always.
- **What this does not close, to say plainly to the coordinator:** a reverted head
  older than the peers' history floor cannot be told from a stale ancestor, there or
  here: it is dropped whole today as behind, and would be under keep-both. To read:
  `accepted_head_is_ancestor_locked` and what a head below the floor does. If it stands,
  it is a stated limit for the maintainer (a node reverted past the history window that
  takes writes while cut off), not something this design closes.
- Host origins (`clock[identity->origin]`, register_map.cpp:751-754): the coverage test
  must use the commit's dot only; a register never carries an origin, so origins in the
  clock cannot cover a register's dot unless a host names an origin equal to an author
  id (16 random bytes): to refuse at the API if an origin may be chosen by the host.

## Finding 8's HLC case, read (2026-12-24)

`admit_head` (register_map.cpp:419-425) refuses a peer's head whose highest stamp is
further ahead of the receiver's wall than `max_ahead`. The head is not merged then; it
is not dropped either: it stands on its writer, is owed, and is admitted once the
receiver's wall passes the stamp or `dagda-restamp` rewrites the space
(register_map.h:233-236). Until then its evidence is held 1. To prove by a red test
(a head refused for its stamp is merged after the wall passes it, and its write is a
sibling or the value, never gone), and to check that restamp keeps dots and siblings.

# Draft 2: the answers to the findings (working, 2026-12-24 00:05Z)

Each answer says whether it is read from the code or proposed. Where an answer changes
draft 1, draft 1's text above is superseded by it. Still to read before this is sent as
draft 2 whole: what the exchange does with a DecodeError from a peer's record (9); what
a space knows of what each member holds, for the tombstone gate (7); how a head from
before a restamp merges with one after (8); the leaf measurement (5).

## 1 and 2. The reform: no ceremony, no fence, and the forms merge one way

Draft 1's reform (a commit every member must hold) is withdrawn: the reader is right
that it strands a write made on the old form meanwhile, and a member away blocks it.

- **A map no longer has one form.** It reads the form of the head in the view it is
  given. Its options say what it founds a space with and what it asks for. `refusal`,
  `check`, `edit` (register_map.cpp:697, :960-966) refuse only a head whose stamp kind or
  tombstone policy differs from the options, or whose rule this build does not know; a
  head in `greater` under options asking `keep` is not refused.
- **The reform is the first commit made on a `greater` head by a node whose options ask
  for `keep`.** That commit writes the form `keep` and records `reform_at`, the parent's
  highest stamp, in the head (kept by every later head, as the restamp record is). It
  travels as a full record: `head_delta` already answers none when the form changes
  (:243). Nobody runs anything: Louhi's question is answered "the host, by opening the
  space asking for `keep`".
- **Why no fence is needed.** Every commit's stamp is above its parent's highest
  (`next_stamp`, :412-415, Lamport and HLC alike). So a register without a dot whose
  stamp is at or below a head's `reform_at` is one that head descends from: seen. A
  register without a dot above it can only have been written on the old form past that
  reform: not seen. The merge therefore takes a `greater` head and a `keep` head
  together (the result is `keep`): the old side's registers without dots follow the
  rule with "the other side's clock covers its dot" read as "its stamp is at or below
  the other side's `reform_at`". An old-form write acknowledged while the reform was in
  flight is kept as a sibling, never stranded and never dropped.
- Two nodes reforming at once make two `keep` heads with their own `reform_at`; the
  merge keeps the lower. Two registers without dots, each seen by neither side's reform,
  are both kept. Between two registers that both predate both reforms the old rule
  applied when they met, before any reform: nothing new is lost.
- It can over-keep: a register without a dot written after one side's reform, merged
  into it and then replaced there, returns as a sibling at a later merge with a head
  that still holds it. Safe, bounded by the old-form writes made during the changeover,
  and ends when every node has committed on the new form.
- Precondition unchanged: every node runs the release before any host asks for `keep`.
  `dagda-restamp` must carry `reform_at` through its mapping (to write).
- Tests: a reform racing an old-form write on another node (both kept); two reforms at
  once; a map opened before the reform reads and writes after it.

## 3. A settle names tokens, and the order has no ties

Read: `RegisterVersion` is (stamp, node id) (`register_before`, :826-829); a node that
lost its disk writes again under its node id (:739) and Lamport stamps can repeat, so
two siblings can share a version. Accepted as found.

- Each register has a **token**: 32 bytes, the hash of its encoded record with its dot.
  Opaque to hosts. It names exactly one register's bytes, so one dot with two contents
  (a forked chain) is two tokens, and a register without a dot has one too.
- `RegisterExpect::settling(tokens)` names tokens. Every read and every refusal gives
  each register's token beside its version. Louhi's need 4 (a set whose registers all
  name one node id) holds.
- The order is (tombstone under `tombstone_wins`), then (stamp, node id) as ruled
  2026-11-20, then the token: total, the same on every node.
- A restamp changes stamps, so tokens read before it are stale: a settle naming them is
  refused as any stale condition is, and the host reads again.

## 4. A dot names one write, except after a revert; what catches that, and what does not

Read (above, "Finding 4, read further"; replica.cpp:487-512, :1018-1047, :1866-1894;
own_files.cpp:250-265). A restart, a lost author file, a copied directory, a replaced
head set and a head lacking an accepted mutation never reissue a dot. The code already
says where clocks lie: "a head whose clock covers another's ... has incorporated every
mutation the other holds. That is so only while no author numbers two commits alike,
which a node put back from an older copy can do, so the clocks are asked only where the
links cannot answer" (replica.cpp:1030-1034).

- **Within the history both nodes keep:** a head covered by another's clock and not its
  ancestor by the links is a forked chain, certainly. The reconciler tells the register
  merge so, and for that merge coverage is not trusted: every register either side holds
  that the other does not hold byte for byte is kept. The restore mark is raised and the
  author turned, as now. Nothing acknowledged is dropped. Test: a reissued dot.
- **Past the history a peer keeps (the links are cut):** the peer cannot tell the
  reverted head from an ancestor it has truncated; it is pruned as behind by clock
  (:1035-1046), whole, with the write it carries. **This is today's behaviour, it is not
  closed by this design, and it should go to the maintainer as a stated limit:** a
  node whose state directory is reverted in place to before the peers' history floor,
  which then takes a write while cut off from every peer, loses that write at the heal.
  What would close it is a head that proves its own lineage past the floor (the latest
  commit hash per author in the clock), which changes the head for every space and is
  v20-sized. How long the window is, in commits and time at the default settings, is to
  be measured and stated beside it.
- Host origins (:751-754) are kept out: coverage is asked only of commit dots.

## 5. The bound, truly

At most one register per **author chain** that wrote the key unseen by the others: one
per member in ordinary running, plus one for each time a member lost or restored its
disk while the entry stayed unsettled. Removed only by a settle (or expiry). Not bounded
by the members alone: draft 1 was wrong to say so. Status shows the largest entry
(`registers_unsettled_widest`) beside the count, and the node warns, at most once per
interval per space, when an entry passes the member count.

A leaf's size: a record's siblings are held out of line, in one child object the record
names, once their encoded size passes a threshold, so a leaf stays within today's bound
(128 records of at most 64 KiB inline). The threshold and whether the first sibling
stays inline wait on the measurement.

## 6. What refusing a blind write does, case by case

- **A commit of several keys with one conflicted:** refused whole (commits are all or
  nothing), and the refusal carries the entry of **every** conflicted key the commit
  touched, so one retry can settle them all. One commit may settle some keys and put
  others (Louhi's need 2).
- **An `at()` retry loop:** the refusal says which of two things happened, as a value
  and not text: `stale` (the key moved; read again) or `unsettled` (the key holds more
  than one register; settle it). `RegisterConflict` carries the whole entry, with
  tokens, values, versions and tombstones (Louhi's need 1, Lir's b).
- **Automation that never settles:** its writes to that key are refused until someone
  does. Visible as `registers_unsettled` per space in status, the paged `unsettled()`
  list, and a warning at most once per interval. A space whose owner wants the later
  write to win without being asked is the `greater` form, if the maintainer allows it.
- **A `tombstone_wins` space:** a key once removed is never written again there (:706),
  so an entry that holds a tombstone settles only as a remove naming every token; a put
  settling it is refused with that reason.

## 7. A remove is not swept until every member holds it

Found right: the mutation's sweep drops a tombstone past its window (:771) with no
regard to who has seen it, so a put from a side that never saw the remove returns alone.
In a `keep` space a tombstone is swept only when the window has passed **and** every
member holds a head that covers it (this node owes that head to no member). During a
split nothing is swept, so tombstones made in it are held until the heal; a member gone
for ever holds the sweep until it is removed from the members, as it holds other things.
Proposed; what the space knows of each member's head is still to read. Test: a tombstone
older than the window on one side of a split, a put on the other, both kept at the heal.

## 8. The rest

- **What a read answers.** The value is the greatest register of the entry that is not
  expired. Expiry works per register: an expired sibling is not shown and is swept as an
  expired register is; an expired value yields to the greatest live sibling. If the
  value is a tombstone and a live put is its sibling, `get` answers absent, with the
  conflict flag and the siblings beside it: a host that looks only at the value sees the
  remove win, as it would today, and the put is held, claimed, listed by `unsettled()`
  and counted. `list` and `list_at` carry a conflicted key whose value is a tombstone as
  an item with its siblings, so a mirror built from them (Louhi's need 3) sees it.
- The unsettled count is of entries holding more than one register as stored; an
  expired sibling counts until it is swept.
- `RegisterConflict::found` (one register) is joined by the entry.
- Test 15 is reworded: what a host reading only the value fields of get, list and
  list_at sees is unchanged; changed and the watch gain notices when siblings change.
- **HLC admission:** read above; not a drop, to be proved by a test.
- **Restamp:** to read; the token rule above already makes stale tokens refuse.
- A conflict needs no split (Louhi): said in the guide's first paragraph.

## 9. Mixed versions

The head table, corrected: a `keep` space's head is `DGRGHED2` (the form's rule byte,
`reform_at`, the unsettled count and widest entry); a `greater` space's head stays
`DGRGHED1`, byte for byte. What a node does with a peer's record it cannot decode is
still to read; the requirement is a loud refusal of that space on that node (counted,
in status, logged at most once per interval), never repair against the peer as corrupt.

## Default and the consumers' spaces

- A register space founded by 0.9.0 takes `keep` unless its owner asks for `greater`
  (if `greater` survives: the maintainer's, asked 2026-12-24).
- An existing space reforms itself at the first commit by a host that asks for `keep`,
  which after the default changes is every host that does not ask otherwise, so every
  node must run 0.9.0 first: the upgrade note says so and the old node's refusal is
  loud. A host that must not reform yet asks for `greater` by name.

## Ruled 2026-12-24 00:04Z, to fold into the sections above

- **Later-write-wins survives, by name, never default** (the maintainer). The form's rule
  is asked for at open under a name that says what it does (proposed: `concurrent:
  later_write_wins`, replacing draft 1's `greater`), and the guide says in its first
  lines that the other write is dropped at the heal.
- **A majority space counts the agreed members** (the maintainer): a lone node answers
  `short_of_majority`, 1 held of 2 needed. Not keep-both's, but the same evidence.
- **An existing space stays later-write-wins until its owner reforms it** (the
  coordinator's lean, taken): this replaces "Default and the consumers' spaces" above.
  A space founded by 0.9.0 keeps both unless its founder asks otherwise; a space
  founded before 0.9.0 holds a `DGRGHED1` head and stays as it is whatever a host's
  options default to. The reform happens only when a host opens the space with an
  explicit reform request (not the default), so no consumer meets a refused write on
  upgrade. The reform's mechanics are as in "1 and 2" above.
- Owed: a table, per consumer, of its register spaces and which rule each takes.

# The coordinator's three arguments on the working answers (2026-12-24 00:10Z), answered

## 1 and 2 again: `reform_at` is withdrawn; nothing is judged by a stamp

The coordinator's case (a) breaks the stamp rule: a node cut off before the reform stamps
from its own head, so its write made after the reform in real time is stamped below
`reform_at`, judged seen, and dropped. "Every commit's stamp is above its parent's
highest" holds only for descendants of the reform's parent, never for a concurrent
branch. The rule below uses only what a head held: dots and head clocks.

- **Where dots are.** A later-write-wins space is byte for byte today's: `DGRGHED1`, no
  dots on its registers. A keep-both space's head is `DGRGHED2` and carries one **reform
  dot** `R`, the dot of the commit that reformed it (or founded it). In a keep-both head
  a register without a dot is one the reform held, and stands as if it bore `R`. Every
  register written after the reform bears its commit's dot. (The other choice, every
  0.9.0 commit writing dots in every register space, makes a later reform exact but
  costs 40 bytes a register in spaces whose owner asked for no such thing and changes
  every space's leaves at the upgrade. Not taken; said here so it can be argued.)
- **The reform** is one ordinary commit by a host that asks for it explicitly: it writes
  the head as `DGRGHED2` with `R` its own dot, as a full record. It rewrites no leaf.
- **Keep-both head against keep-both head, same `R`:** draft 1's rule; a register
  without a dot is tested as `R`.
- **Keep-both against keep-both, different `R` (two reforms at once, case (b)):** the
  lower dot governs, a pure function of the two heads, so the same on every node. The
  other side's registers without dots that the governing side does not hold alike are
  written with that side's `R` explicitly; those both sides hold alike stay as they
  are. A head descended only from the other reform may then see a register it replaced
  come back as a sibling: an over-keep, never a drop.
- **Later-write-wins head against keep-both head (a write on the old form across the
  reform, case (a)):** the old head's clock is not covered by the other's (else it is
  simply behind and no merge is made), so it holds commits the other never saw, and
  which registers they wrote is not recorded. Every register of the old head that the
  keep-both side does not hold alike (same stamp, node, content, tombstone, expiry) is
  therefore **kept as a sibling**, written with the merge commit's dot, marked adopted.
  Two registers alike but for adopted dots are one register; the lower dot is kept. The
  keep-both side's registers are tested against the old head's clock as always. The
  result is keep-both, with the keep-both side's `R`.
  This over-keeps: across a fork that spans the reform, every key either side wrote
  becomes a conflict for the owner to settle. It never drops. It is the price of
  reforming while a member is cut off, and it ends at that one merge.
- **Later-write-wins against later-write-wins:** today's rule, unchanged.
- **A map reads the form from the head** it is given. A host whose options ask for
  later-write-wins by name on a keep-both head is refused at the open: nothing reforms
  backwards.
- **Case (c), the check.** The reform is refused, naming them, unless every agreed
  member has told this node it reads `DGRGHED2` (its version as the exchange learns it,
  or one byte in the space's advert, remembered per member; where it rides is to settle
  in the code). A member away that said so earlier does not block; one never heard on
  0.9.0 blocks until it is heard or retired. No acceptance by all is asked: the merge
  rule above is what makes a concurrent old-form write safe, the check only keeps an
  old binary from meeting a head it cannot read.
- **What an old binary does if it meets one all the same** (read: replica.cpp:1697-1717
  and :1756-1760; exchange.cpp:1214-1221; space.cpp:316-318): a record whose payload its
  codec cannot decode is not stored and not accepted (`store_commit` answers false), so
  the proposer never counts it a holder and goes on owing it; a merge that cannot decode
  sets the other head aside until the membership changes, warned and counted
  (`heads_set_aside`). It keeps serving and writing its own head; nothing is repaired as
  corrupt. Its writes reach the upgraded nodes as an old-form head and are kept by the
  rule above. Its reads are stale until it is upgraded, when it decodes the head it was
  owed. Nothing acknowledged is lost. The old binary's refusal is quiet on that node (it
  cannot be changed now); the upgraded nodes show it as owed. 0.9.0 gains a count and a
  warning for a head refused as an unknown form, for the next time.
- Tests, all forced: (a) a node cut off before the reform, its stamps behind, writes on
  the old form after the reform in real time: kept at the heal; (b) two reforms at once
  on two sides, the same head on both nodes after the heal, nothing dropped; (c) a
  reform refused while a member has not said it reads the form, naming it; a head of a
  rule byte this build does not know, offered: not stored, own head serves, counted, and
  taken once the build knows it (the same code path an old binary takes).

## 4 again: the four things asked

- **The window.** A peer keeps the links back to where it last re-rooted its history:
  once it holds one head and the history passes 256 records or 64 MiB
  (`ExchangeOptions::truncate_records`, `truncate_bytes`; exchange.h:112-113) the head
  becomes the root. So between none and about 256 commits of that space, and no bound
  in time: a busy space passes it in minutes. A reverted head inside it is told as a
  fork for certain (covered by clock, not an ancestor by uncut links); outside it the
  head is pruned as behind by clock (replica.cpp:1035-1046). It is best taken as: not
  caught.
- **How an operator comes to be in it.** Not by a file-level restore: `OwnFiles`
  (own_files.h:64-73) tells a directory put back by cp, tar or rsync at the open, before
  the node writes or hears a peer, by its own file's inode and birth time, and the node
  writes as a new author. What it does not see, in its own words: "a whole file system
  or virtual machine put back, whose birth times come back with it, and a backup older
  than own.meta"; and a file system that keeps no birth time. So: a virtual machine
  snapshot reverted, a file system snapshot rolled back (ZFS, btrfs, LVM), or a disk
  image written back. Then, as well, the node must take a write before it hears any
  peer: once a peer's head shows its author numbered past what it reserved, the restore
  is marked and the author turned (`RestoredBy::peer`, whose own comment names the gap:
  "commits made between the open and then may bear numbers used before").
- **Can the open detect it cheaply and refuse to write until a peer is heard?** It
  cannot detect it: anything in the directory comes back with the directory. A fence
  (no write after any open until a peer is heard) needs no format change but refuses
  every write of a node that restarts while cut off, which the maintainer's first ruling
  forbids (a node alone accepts and persists). **What closes it without refusing
  anything and without a format change: a node that has not yet heard its members since
  the open writes as a provisional author.** A fresh random author for the commits made
  between the open and the moment every agreed member's head has been heard since it
  (single-member clusters excepted: nobody else holds anything). No peer's clock covers
  a provisional author's dots, so such a write is never judged seen and its head is
  never pruned as behind. When the members are heard, the old chain is either shown
  forked (as now) or proven whole, and the node returns to it. Hearing one peer is not
  enough: the peer may lack the very commits the revert removed. The cost: one clock
  entry (40 bytes in every later head of that space) for each open after which a write
  came before the members were heard. The head clock has no removal today, so this adds
  to a growth that already exists (every restore and every lost author file adds an
  author) and must come with a removal: an author entry dropped once every member's
  head covers it and the author is ended. That removal is new work, the same "every
  member holds it" gate as finding 7.
- **Does the lineage proof belong in v20?** It would close it at the merge instead (the
  clock carrying each author's latest commit hash, so a fork is told with no links),
  and v20 is the right place for it if it is wanted. It makes the provisional author
  unnecessary but not wrong. Recommendation: the provisional author with clock removal
  in 0.9.0 if the maintainer wants the hole closed before keep-both ships; otherwise
  stated as a limit in 0.9.0 and the lineage proof in v20 (0.10.0).

## 7 again

Taken: a member gone for good stops all sweeping in keep-both spaces until it is retired
(`Nodes::retire()`), said in the docs beside how a member is removed. What the gate reads
is the caught-up tracker's table (caught_up.h:65-88): the heads each holder last
reported, fetched, so their clocks are here; a tombstone is swept when its window has
passed and every holder's last reported head covers its dot. Status: the age of the
oldest unswept tombstone would need a walk of the tree (the sweep sees only the leaves a
commit touches), so what is free is offered: since when the sweep has been held back and
by which members. If the true oldest age is wanted, the maintenance walk can compute it.

## Ruled 2026-12-24 00:17Z

The reverted disk: "Stated limit now, close in 0.10.0" (the maintainer). No provisional
author in 0.9.0; the docs state the limit; the lineage proof goes into v20. The
coordinator accepts (a), (b), (c) with their forced tests, the over-keep across a fork
spanning the reform, no dots in every space, and for the sweep gate "held back since
when and by which members". Draft 2 is written whole as its own file.

## Read for draft 2 (2026-12-24 00:30Z)

- **Restamp** (register_map.cpp:981-1038, :900-923). `dagda-restamp` is offline and
  per holder: it rewrites the stamps ahead of `--at` in one head, in order, bumps a
  fixed author (`restamp_author`, so two copies of one head restamped alike give the same
  bytes), clears the merge parents and records `{rewrote, at_ms}` in the head. A head
  restamped and a holder of the head it rewrote **refuse each other**, each saying which
  command to run on the other; nothing merges across a restamp until both are rewritten
  alike. So there is no merge rule to write for it. What keep-both owes: restamp walks
  every register of an entry, siblings included, maps their stamps by the same table
  (order kept), and leaves dots, adopted marks and the reform dot alone; a token is the
  hash of the record with its stamp, so tokens read before a restamp are stale and a
  settle naming them is refused as stale. Test: restamp a head holding a conflicted
  entry on two holders, the same bytes on both, the siblings and their order kept.
- **A leaf's limits** (tree.h:63-78, register_map.h:312-315, node_pack.h:48). A leaf
  holds 32 entries on average and at most 128 (`entry_max_fanout`); a key is at most
  8,192 bytes; a register's value at most 64 KiB inline, its refs at most 4,096, kept in
  the leaf up to 8 (`child_inline_max`) and past that in a child sequence of their own;
  a node is at most 16 MiB (`NodePack::max_node_bytes`). Today's worst leaf is therefore
  128 x (8,192 + 65,536 + 8 x 32 + about 70 of fields) = about 9.5 MiB, under the bound
  with 6.5 MiB to spare. With siblings inline the worst leaf is that times the registers
  per entry: two registers of 64 KiB on every key of a full leaf is 19 MiB, over the
  bound. **So siblings cannot all be inline.** The rule for draft 2: an entry keeps
  inline its value and as many siblings as fit in 1 KiB together (the common case: small
  records, two registers); the rest of its siblings go to one child object the record
  names, itself bounded (a count; past it a child sequence). A leaf then grows by at
  most 128 x (1 KiB + one child name) = about 135 KiB over today's worst. The threshold
  is a form constant of keep-both spaces, fixed at the reform; to confirm by a test that
  writes the worst leaf.
- **Where "reads the form" can ride.** The contract version (`context_version`,
  context.cpp:182-194) is checked between a host and its own node, not between peers;
  nothing in Dagda tells a node a peer's build today. So the word rides the node's
  advert (a byte under Dagda's own advert key, which Dannan's `Nodes::advertise`
  carries and every member remembers): proposed, to settle in the code. Mixed running
  of 0.8.6 and 0.9.0 is served for later-write-wins spaces exactly as now; a keep-both
  space is founded or reformed only when every agreed member's advert says it reads the
  form.
- **The head clock has no removal** (register_map.cpp:512 joins, :1033 adds; nothing
  erases an author): the growth is one entry per restore or lost author file. Not
  widened by 0.9.0 now that the provisional author is not taken; the removal goes with
  the lineage proof in v20.
