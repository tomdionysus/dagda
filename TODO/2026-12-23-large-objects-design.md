# Large objects: the design for 0.10.0 (draft 3, 2026-12-23)

**State: draft 3. Aonbharr has corrected draft 1 (its points are marked A1 to A3, B1 to B5, C1 to C4 where they
land) and agrees with recommendations 1(a), 2(a), 3 and 4; Mimir has corrected it too (marked M1 to M8), confirms
that nothing of its own computes a Dagda id, and holds one point open that is its own to design (M7, section 5).
Then to the maintainer
through the coordinator. No code is
written and none starts before the maintainer has answered the decisions at the end.** The inputs, each caller's needs
in full and what the code does today are in `2026-12-23-large-objects.md`; this file does not repeat them.

Ruled: "In Dagda 0.10.0" (the maintainer, 2026-12-23). Callers: Mimir (strings from 1 MiB to 512 MiB and more),
Aonbharr (any length, multipart), Epona and Hearth (resumable numbered parts), Ilmarinen and Tir ML (streamed whole
writes, ranged reads), Macha (extents, as a v20 consumer).

## The shape in one paragraph

The store gains no upload state machine. It gains five things, each small, each built on what P0 stage 2 and the v20
cut already bring: **a hold** (what keeps a written, not yet named copy, and frees it at once when the naming never
comes); **a manifest** (an ordinary immutable object that lists the pieces of a larger one, so a large object is still
one id and one reference); **a ranged read and a stat** (any range, any node, the length without the bytes); **a
streamed writer** (bytes in under backpressure, one id out); and **segment seals** (so a range opens only what it
touches). Numbered, resumable parts are a thin component over these and Dagda's own registers, not a part of the
store. A value of one extent or less stays exactly what it is today: one object, nameable from the caller's own
commit.

## 1. The hold

**What it is.** A hold is a writer's statement to a holder: "keep this copy until I name it, or until this time; if
I do neither, it is garbage at once." One hold covers one upload, EXEC or command, however many objects.

**The calls** (contract additions, each with a deadline, an executor and evidence, as every call):
- `Objects::hold(duration)` gives a `Hold`: (this node, a serial). No message is sent.
- `WriteOptions::hold` puts a write under it. The put carries it, so a holder records the copy and the hold in the
  one durable step.
- `Objects::extend(hold, duration, ...)` and `Objects::drop(hold, kept | abandoned, ...)`: one small message a
  node the hold was used on, whatever the number of objects.
- `WriteOptions::claim` (class, space, dot) (M2): the put carries the claim, so a holder records the copy, the
  hold and the tagged claim in the one durable step, and a writer that has its dot before it writes pays no trip
  for the retain: write, then the commit. A dot is what it is today, an origin and a sequence that origin never
  uses again; it is the caller's to mint and is not the commit's ballot, so a round tried again commits under the
  same dot. Claims are a record an id, so a second retain under one dot with more ids adds to it.
- A put of content a holder already has takes the hold and copies no bytes: the writer first asks the set which of
  them hold the id (one small round, on by default for whole extents, off for small values) and sends the bytes only
  to those that lack it. A redone upload therefore rewrites nothing it had finished.

**The rule on a holder.** A copy that exists only by holds (no claim record, never put outside a hold, not made by
repair) is freed when its last hold ends or is dropped: no grace, no vote, no audit. Any other copy keeps today's
rules whole. So:
- a plain `write` with no hold behaves exactly as it does today (the unclaimed rule, 30 days by default, then stage
  3's answers);
- a second writer who puts the same bytes with no hold moves the copy to the ordinary rule, and the first writer's
  drop then frees nothing;
- **a claim made under a hold is provisional (M5)**, whether the put carried it or a retain named the hold. It
  counts as a claim at once. `drop(kept)`, or the hold's lapse, makes it ordinary: a writer cut off for longer
  than `hold_most` loses nothing it claimed. `drop(abandoned)` is the writer's word that the dot never committed
  and never can: the claim goes with the hold and a copy nothing else keeps is freed at once. Dagda takes that
  word as given and cannot check it. A caller whose round may be finished by another node under the same dot must
  not say it once the round has left its node; such a decline is left to the audit, through the space's word that
  the dot is settled (section 5, the open point).

**Why it is safe.** The fast free is safe only for a caller that keeps stage 2's rule: *claim, then name*. The order
is hold, write, `Claims::retain(space, dot, ids)`, the commit that names them, drop. The retain is the check: a
holder whose hold lapsed early, for any reason, answers "not present", the retain's evidence says so, and the caller
does not commit. No path leaves a committed name pointing at a copy a hold freed. A register commit makes its own
claims, so a caller that names from a Dagda register has nothing to add.

**Clocks.** A hold's time runs on each holder's own clock from the moment the put or the extend arrives; no host
clock is ever compared with a holder's. Holds are kept in the claims ledger (a new operation in the v20 format), so
a holder that restarts still frees what was only held. **A restart begins each hold's count again from its
whole duration**: a node counts only time it has run, so after a stop of any length, of one node or of the whole
cluster, every unfinished upload has a fresh period (the maintainer's ruling 3 of 2026-12-15, kept). A clock that jumps forward ends a hold early, which the retain
then reports, and one that jumps back keeps a copy longer: both are the safe direction. A hold has a most
(`hold_most`, an option; a day by default), so nothing is held for ever by a writer that died. The most bounds the
time since the hold's last extend, not its whole life (C3): a very large PUT on a slow line may run for days, and
the Writer extends its own hold while it is fed.

**What it answers.** Mimir: the reference is not collectable between the write and the key's commit for a time Mimir
states; a client dropped before the round, or a guard declined on the node before it, frees the bytes at once
(`drop(abandoned)`); a guard declined in the round leaves a provisional claim made ordinary, for the audit. Aonbharr and Ilmarinen: nothing is
claimed or left on refusal or abandonment (G7). EXEC: every object of the transaction under one hold, dropped
together. A long RESTORE: each staged part is retained as it is written, so no hold lasts a command.

## 2. The manifest, and what an id is

**A manifest is an object.** Immutable, content-addressed, sealed, replicated and collected as any other. It lists
entries (id, kind, the running end offset), with a format version. It carries no digest and no name: it is pure
structure, so equal content cut the same way gives the equal manifest.
- **A tree with a bounded node.** A node holds at most 4,096 entries (about 233 KiB at v20's sizes), and an entry may
  name a manifest. Two levels cover 4,096 x 4,096 extents; there is no bound on length. Nodes are small on purpose:
  cheap to replicate, to keep in memory and to fetch for a seek. The running offsets make a seek a binary search in
  each node.
- **One canonical shape.** Nodes are filled left to right over the sequence of plain pieces, so a large object's
  id is a function of that sequence alone (each piece's id and length): never of how the pieces were grouped on
  the way, and never of history. The id of a streamed object is therefore a function of its bytes alone. A value of one extent or less from the Writer is never given a manifest: it is the plain object. `assemble` is
  different, since it copies no bytes (C1): see below.
- **Hosts never see a manifest's bytes.** `read` of a large object's id answers the content, not the list.

**The kind must be part of the id (decision 3).** If "is this a manifest" were a mark beside the object, a caller
could write, as ordinary bytes, something that parses as a manifest naming another tenant's objects, and a later read
would follow it. Every plaintext is a valid plain object, so no prefix or second hash over the manifest's bytes
prevents that: a plain object can always be built whose SHA-384 equals it. v20 changes every id anyway, so the
recommended form is: **the v20 id is SHA-384 over one kind byte and the bytes, and one bit of the id states the
kind.** Then a manifest can be made only by the store (`write` always hashes as plain), every holder proves the kind
when it checks the id, and a bare id says what it is with no round trip: register references and hosts' pages stay
bare ids, with no typed reference. The cost: a plain object's id is no longer bit for bit the SHA-384 of its
content. No caller relies on that (Aonbharr and Mimir keep their own digests; `store::object_id()` is the one
function that computes ids).

**The digest of the content.** Not in the manifest. The writer computes, as the bytes pass, the digests the caller
asks for (SHA-256 and SHA-384, Dannan's), checks an expected one at finish, and returns them; the caller keeps what
it wants in its own entry. This settles the draft's "optional SHA-256 of the whole content": the id's algorithm and
a caller's digest are different things, and the store records only the first.

**`Objects::assemble(entries)`.** Builds the manifest tree over ids already written, plain objects or manifests, of
any lengths, in the order given, copying no bytes. It checks that each id is held at the asked level and that each
length is what the caller says (a stat, section 3), writes the nodes under the caller's hold, and answers the root's
id with evidence. The same entries give the same id however often it is asked, on any node. This is everything
multipart needs of the store (Aonbharr's (a) to (d)).
- **A manifest given as an entry is opened, not nested (M8).** `assemble` reads its nodes (never its content) and
  builds the canonical tree over all the plain pieces, so an APPEND as `assemble([old root, new piece])` deepens
  nothing: depth follows size alone. The full nodes of the old tree are the same objects in the new one and are
  already held, so an append writes only the last node of each level.
- Empty entries are dropped (C2). None left: the plain empty object. One left: that piece's own id. More than one:
  a manifest, whatever their sizes (C1), so two 10-byte parts give a manifest and not a 20-byte plain object. The
  same bytes can therefore have two ids, by layout; a caller that needs one id for one content writes through the
  Writer. There is no least piece size.

**How the pieces stay alive (decision 1).** Two candidates.
- **(a) Recommended: the root's claims reach every piece.** A retain of a manifest's id walks the tree and claims
  every node and extent for the same space and dot, each claim recording the root it came by. A register commit's
  own claims do the same. The audit asks the space about roots only, so its cost is by object, not by extent; a
  release of the root's claim releases the pieces'. One kind of claim, one kind of audit, the one stage 2 already
  builds, and a member that is away changes nothing. The cost is a claim an extent a holder each time the object is
  named: a retain carries up to a million ids a message, so a 5 TiB object is 327,680 ids in a few messages a node,
  and about 100 MiB of claims ledger across a cluster holding 15 TiB of its copies. COPY of a key or a collection is
  one retain of many ids, never a call an object (Mimir's ask).
  - **The walk is not in the space's commit lane (C4).** The caller's retain of the root (claim, then name) walks
    and claims before the commit that names it, and a register commit that names a root does its walk before it
    takes the lane; the commit itself carries one id. Required, with a test: other commits in the space finish
    while a 327,680-piece root is being claimed. The deadline such a retain needs is owed by measurement on the
    Pis before stage 6 is called done; it is not guessed here.
- **(b) The manifest claims its own pieces.** One claim a naming. But a piece's holder must then learn that the
  manifest is gone from the manifest's holders, a second kind of audit, and one that must hear from every member
  known: a member away may hold the manifest's only live claim. That is the shape P0 was opened to remove.

## 3. Reads: a stat, a range, a reader

- `Objects::stat(id, ...)` answers found, kind, length and per-node evidence, reading no bytes. A manifest's length
  is in its root. STRLEN, HEAD and a suffix range need nothing else.
- `Objects::read(id, offset, length, ...)` answers any range of a plain object or a large one, from any node, a
  holder or not. A non-holder asks a holder for the range alone (a new message), so the wire and the memory are the
  size of the range, not of the extent; concurrent misses on one piece share one fetch, as whole reads already do.
- `Objects::reader(id, offset, length)` (A1) gives a `Reader` over that range, the whole object by default:
  `next(most, deadline, executor, done)` hands out one piece at a time with
  a bounded read-ahead, so a slow consumer holds one piece and a 206 for 1 GiB of a 3 GiB file holds no more. Each `next` has its own deadline and evidence; what a
  started reply does when one fails (close the connection) is the host's.
- `read(id)` with no range stays the whole-object read; for a large object past one extent it is refused with a why
  that names the reader, so nothing ever assembles a whole large object in memory by accident.
- **A reader whose object loses its name meanwhile (A2).** It needs no hold. A node frees a copy only after it
  has seen it unreferenced and unclaimed for `NodeOptions::garbage_grace` (30 days by default, and never set
  shorter than the longest time a node may be away: docs/guide/objects.md). A released root releases its pieces'
  claims at that moment and not before, so every piece of a replaced or deleted object stays readable for the
  grace from the release: a download under way finishes, as it does from a file held open. Past the grace a `next`
  answers absent with evidence and the host closes the connection. Only a copy that exists by holds alone is freed
  sooner, and no reader can have its id: it was never named.
- **Nowhere is not the same as unreachable** (Mimir). Read and stat evidence says, for each node asked, has, absent,
  queued or silent; `nowhere` is true only when every member of the id's set that is still an agreed member has
  answered absent. Read options take the nodes to ask besides the set (the reference's author, for an `ephemeral`
  write that may still be only queued there), and stat, `has` and retain take the same option (M1, M2).
  - A node named besides the set follows the set's rule: one that is no longer an agreed member counts as absent,
    not silent.
  - **Dagda takes no bound: absence is never inferred from silence.** The answer comes inside the read's own
    deadline: found, `nowhere`, or unresolved with every node's state and, for a silent one, whether it is still
    an agreed member, so the host's error can name the node.
  - **The consequence, to be seen plainly:** an object whose only copy was on a node that is dead, and neither
    back nor retired, answers an error on read (never a wrong value) until one of those happens. Retiring the node
    is the operator's way out. Writing or deleting the name that refers to it always passes.

**Segment seals (decision 2).** Today an object is one AES-256-GCM seal, so a one-byte range reads and opens the
whole extent, 16 MiB, and hashes it. Two candidates.
- **(a) Recommended: seal in segments, as part of the v20 form.** An object's plaintext is sealed in segments (64
  KiB proposed; Mimir is content with anything from 64 KiB to 1 MiB; to be fixed by measurement on a Pi), each with
  its own tag, under a key derived for that object, with the segment's index and a last-segment mark bound in, so
  segments cannot be reordered, dropped or moved between objects. A range opens only the segments it covers. v20
  already reads, opens and re-seals every object once, so this costs **no second migration**; done later it would
  cost a rewrite of the whole store of its own. An object of one segment costs 4 bytes more than today (a 16-byte
  salt where the 12-byte nonce was). A second gain: a key an object removes today's ceiling on how many seals one
  domain key may make with random nonces (about four thousand million, counted across every node and every re-seal).
  The primitive is asked of Dannan (stack rule 3: crypto lives there), built from its AES-GCM and HKDF-SHA384, and
  it wants a review of its own before it is trusted.
  - What changes in the proof: a whole read still checks that the plaintext hashes to the id. A ranged read cannot;
    it trusts the segment's tag, which proves that a holder of the domain key sealed those bytes as that segment of
    that id, and every path that seals checks the hash first (to be confirmed path by path in stage one). The scrub
    checks whole objects as now.
- **(b) A window of opened extents.** Keep the one seal; hold a bounded, evictable set of opened extents in memory
  and copy ranges out. No format change. But every cold range still reads, opens and hashes 16 MiB; 256 readers on
  different extents (Aonbharr's figure) want 4 GiB or wait in a queue; and Mimir's GETRANGE on a 512 MiB string
  pays an extent for a byte.

## 4. The streamed writer

`Objects::writer(options)` gives a `Writer`:
- `feed(bytes, executor, done)`: `done` is posted when the writer can take more. Fixed cuts at `extent_size`; a
  bounded window of extents in flight (two by default, under the data arbiter's budget), each an ordinary write at
  the asked level under the writer's hold. The whole object is never held.
- `finish(executor, done)`: writes the manifest nodes, checks the expected digest and length if given, and answers
  the id, the length, the digests, the summed evidence and the evidence of every piece that did not meet the level.
  A refusal comes only here, after the last byte, drops the hold and claims nothing (Ilmarinen).
- At `ephemeral`, `feed` waits while the queue is full (M6): backpressure to the client and bounded memory, never
  a refusal because the object is larger than the queue (64 MiB today, `ephemeral_queue_bytes`).
- `abandon()`: drops the hold.
- A total of one extent or less yields the plain object, so the cheap path is the common path for every caller.
- The default level is durable, and the writer refuses below replicated unless the caller says `ephemeral` or
  `persisted` outright (Aonbharr's floor, Mimir's `ephemeral`).

## 5. `ephemeral`, readable at once

Today an `ephemeral` write is copied into a queue and acknowledged "queued", and nothing can read it until its job
has run. The mend: the queue is indexed by id, and a local read, `has`, stat, **and a peer's fetch** (Mimir: a
merge batch may reach a peer before the object does) are answered from the queued bytes. The retain that follows
such a write queues behind it in order, and three things hold on the accepting node (M2):
- the queue keeps the bytes until the retain has finished on the holders, and a holder's "not present" makes the
  job put again;
- the queued claim counts at once on the accepting node, so neither the writer's drop nor the hold's lapse frees
  the queued copy;
- the "which of you hold it" probe is part of the queued job, never in the path of the answer.

A retain may be sent to a node that has the id only queued, and queues behind the write there: a COPY on node B of
a key whose object has not yet left node A's queue names A as a node to ask, and writes nothing again.

**No holder can take the bytes (M6).** A node cut off from every member of the set writes the object to its own
disk (the shape of `put_deferred_here`), keeps it readable from there and owes the copies. It refuses only when
that disk is full, with a why that names it.

**Waiting for a level.** A write's ticket already completes on the caller's executor with evidence, by a deadline
(`Tickets::wait`, `wait_complete`: the queued job settles the same ticket the write returned). Added: a wait that
completes when the evidence reaches a level the caller names (one other holder, replicated, durable), so Mimir can
keep a large value's reference out of its merge run until a peer could fetch it, without polling `copies()`. The object's state is the ticket's evidence and `copies()`: queued here, on
k holders. If the accepting node dies with the object only queued, the write is lost with the node, which
`ephemeral` allows; section 3's `nowhere` lets Mimir drop the key and not retry for ever. Mimir's rule (an object
not yet on a majority is collected by no node but the one holding its reference) holds with no special case: only
that node has a copy, and a holder that gets one later frees it only on the space's word that it has seen the
claim's dot.

**Open, and Mimir's to design (M7): when a dot is settled.** The sentence above and the safety of a declined
round both stand on a space's reader port answering whether a dot has committed, been declined for good, or cannot
yet be said. For Dagda's own registers stage 2 builds that answer. For Mimir's keyspace it is not designed:
Mimir's sketch is that the dot rides in the effects that name the id, the author settles its own dots and
publishes a floor an origin, and a dead origin's dots wait on Dannan's per-slot stamp floor. **Until it is
designed Mimir's reader answers "cannot say" and nothing of its space is freed by audit**: correct, and garbage
only. The audit's worst lag, which bounds what a hostile client can pile up through declined rounds, is owed with
it.

## 6. Numbered, resumable parts (decision 4)

Three callers need the same thing: Aonbharr (S3 multipart), Epona (8 MiB parts from telephones) and Hearth (media).
Each needs a list of parts by number that any node can answer, parts that outlive the connection and the node,
complete, abandon, expiry, and counts an operator can read. The store needs none of this (section 2's `assemble` is
enough), but stack rule 3 says a piece more than one project needs lives once, in the lowest that can hold it.
Aonbharr had designed its own; Epona was told to write none.

**Recommended: `dagda::upload::Uploads`, a component in Dagda over its own registers, holds and `assemble`,
constructed by the host's composition root over a register space the host names.** It is Aonbharr's own shape,
shared:
- The uploads space is opened with `majority` (B2), and one space serves many tenants: every key begins with a
  prefix the host gives at each call (B5), so the space count does not grow with tenants.
- `begin(keep, rule, host_bytes)` gives an upload id (256 random bits) and records the rule and the keep time.
  `host_bytes` are opaque to Dagda and readable on any node (B1): bounded by one register value
  (`RegisterMap::value_max_bytes`) less the entry's own fields, and kept in an entry of their own written once at
  begin, so no part rewrites them. `keep` may be none (no expiry, as S3's default).
- `put_part(upload, number, bytes or a Writer, level, host_bytes)`: the part is an ordinary object (or a manifest,
  past one extent), written under a hold, then named by one register entry `<upload>/<number>` holding its length,
  its id and up to 256 host bytes (a checked digest, B1), with the id as its one reference. When the call answers,
  the bytes are at the asked level **and** the entry is committed at a majority, and the evidence says both (B2):
  an acknowledged part survives its node. Any node takes any part.
- `parts(upload)` answers the list from the space, on any node.
- `complete(upload, [(number, id)])` checks the named parts against the record, assembles, and answers the
  manifest's id and the host bytes. It tombstones nothing (A3): asked again with the same parts, on any node, it
  answers the same id, so a crash before the host's own commit loses nothing.
- `named(upload)` is the host's word that its own commit, the one that names the object, has finished: only then
  are the upload's entries tombstoned.
- `abandon(upload)` and expiry tombstone the entries; the collector frees what nothing names.
- **Expiry compares no host clock with another's (B4).** Each node counts `keep` on its own steady clock from when
  it first saw the upload's latest entry (the begin, or its last part), and only a node whose own count has run
  out may expire it. A restart begins the count again: longer, never shorter. A node whose wall clock is a day
  ahead ends nobody's upload.
- **A part with no upload (B3).** A part may land after the abandon, the expiry or `named`, through a node that
  had not yet seen it, or before its begin has arrived. The sweep removes an entry whose upload is tombstoned, and
  one whose upload it has never seen only after the same count from first sight, so a begin still on its way is
  not raced. Nothing stays named for ever.
- The first bytes of part 1 are readable before complete (a ranged read of the part's id: Epona's type check).
- Figures: open uploads and their bytes, by space.
- **A part sent again.** Aonbharr wants a later part of the same number to replace (S3); Epona wants different
  bytes refused. `rule` chooses at begin. Refusal is exact on one node and by last-writer-wins between two nodes
  racing with different bytes, until registers have a cluster-decided expectation (G3); complete is exact always,
  because it is given the ids.
- No least part size: an upload of one empty part gives the plain empty object (C2). No bound on the object's
  size or on open uploads but the caller's own.

**The alternatives:** hosts keep their own part lists over `assemble` (three copies of one mechanism); or the
component follows in a later minor, in which case Aonbharr, Epona and Hearth wait for it.

**A consequence to know:** an uploads space is one more register space a host opens, and a node can exchange
about 29 spaces today (the advert cap). One space serves every tenant by key prefix (B5), so `Uploads` adds one
space a host, not one a tenant.

## 7. Collections past 1 MiB (decision 5; Mimir's recommendation, not settled)

Mimir's file: `../mimir/build/designs/collections-past-1mib.md`. The ruling's words are "a larger value lives in
Dagda by reference". For a string that is sections 1 to 5. For a collection Mimir reads it as: **the collection's
large elements live in Dagda by reference; its structure is split over several registers in the key's own slot**
(a small root, parts of 64 to 256 KiB), none past the limit and no message past a round. Its reason: Dagda's objects
are immutable and found by content, and a collection changes a member at a time, so either other reading (the
whole collection as an object, or each part as an object) makes one HSET cost an object write. Its file has the
table.

What that asks of Dagda, and where this design answers it:
- nothing new in the store for the structure;
- a large element is by reference exactly as a string is; one key may name thousands, and a COPY retains them in
  one call (section 2, (a));
- no hold lasts a command (section 1);
- DurableStore: the ranged load of names (`load_page`, already 0.10.0 work on the repin branch) and a fold rule in
  proportion to the value's size (figures owed to the coordinator; a change of default for every owner, so the
  maintainer's to place).

This session finds no fault in Mimir's reading and sees none of Dagda's rules against it; it is put as Mimir's
because the ruling's words are the maintainer's to read.

## 8. Not in Dagda

Mimir's extent list in the key (APPEND, SETRANGE), its small-tail inlining and its per-client caps. Who may write,
complete or abandon (the host decides before it calls). Manifest entries that name a slice of an object (left out
until a caller needs them; the format has a version). Content-defined cuts. Macha's extents through Ath (to settle
with Ath at Macha's port).

## 9. Formats and versions, all on the v20 cut

- The id: one kind byte in what is hashed, one bit of the id for the kind (decision 3).
- The object record: segment seals (decision 2).
- The claims ledger: hold records; a claim's root.
- Messages, by name as Dannan 0.16.0 has them: a put under a hold, the "which of you hold it" probe, extend and
  drop, the ranged get, stat, the retain with a root.
- The contract version 0.10.0 takes for v20 carries these calls; every one is an addition but `read` of a large
  id.
- Options, with defaults: manifest node 4,096 entries; segment 64 KiB; writer window 2 extents; `hold_most` one
  day. `extent_size` stays 16 MiB.
- An id is 48 bytes in v20, where it is 32 today (v20's own change, not this design's); it stays an opaque value
  of fixed width.

## 10. The order of work, tests first

Each stage begins with its red tests, from this design and not from the code, and sits behind P0 stage 2 (the
tagged claim and the reader port), which it stands on.

1. The id's kind and the segment seal, with the v20 cut (they are its formats). Red: a plain object whose bytes
   parse as a manifest is never followed; a range opens only its segments; a moved, dropped or reordered segment is
   refused; every sealing path refuses bytes that do not hash to the id.
2. The hold. Red: a held, never named copy is gone when the hold ends and not before; a drop frees at once on every
   holder; a put that carries its claim is claimed in the one step; a provisional claim is freed at once by
   `drop(abandoned)` and kept by `drop(kept)` and by a lapse; a restart gives a fresh period; a retain keeps it; a copy also put with no hold keeps the ordinary rule; a holder restarted still frees;
   a retain after an early lapse says not present.
3. Stat and the ranged read, local and from a non-holder; the reader. Red: one byte from an extent moves one
   segment's worth on the wire; 256 readers stay inside the budget; nowhere and unreachable are told apart; a
   reader over a range of an object whose root is released meanwhile reads to its end inside the grace.
4. The manifest and `assemble`. Red: the same entries give the same id on two nodes; a length that is not the
   part's is refused; a read across entry and node boundaries.
5. The writer. Red: memory stays inside the window for an object of many extents; refusal after the last byte
   leaves no claim and no copy after the drop; a redone upload sends no extent already held.
6. Claims over manifests: the retain's walk, the audit by root, remove, repair and `ensure_local`. Red: a named
   large object loses no piece through a collector pass with a holder away; a released root frees every piece;
   other commits in a space finish while a root of very many pieces is claimed.
7. The `ephemeral` queue's index. Red: a read on the accepting node and a peer's fetch are answered while the job
   is queued; a write larger than the queue is fed under backpressure and not refused; a node cut off from its
   holders keeps the object readable from its own disk; a retain reaches an id that is only queued; the wait for
   a level completes on the executor.
8. `Uploads`. Red: Aonbharr's and Epona's eleven needs, one test each; complete asked twice on two nodes before
   `named`; an acknowledged part read after its node is lost; a part landing after abandon is swept and one before
   its begin is not; a node with its wall clock a day ahead expires nothing.
9. The guides, the examples and the contract's fake, with each stage (the docs gate). The objects guide also gains
   the `ephemeral` level it leaves out today.

## Decisions for the maintainer

1. **How a large object's pieces stay alive.** (a) the root's claims reach every piece, recommended; (b) the
   manifest claims its own pieces.
2. **How a range is opened.** (a) segment seals, as part of the v20 form and at no second migration, recommended,
   with the primitive asked of Dannan; (b) a window of opened extents and no format change.
3. **What says an object is a manifest.** The kind in the v20 id, recommended; or a mark on each holder's record,
   which a caller's bytes can imitate.
4. **Numbered parts.** `Uploads` in Dagda for its three callers, in 0.10.0 as the last stage, recommended; or in a
   later minor; or each host its own over `assemble`.
5. **Collections past 1 MiB.** Mimir's reading (elements by reference, structure over registers), Mimir's
   recommendation.

6. **This design replaces the lease shape ruled on 2026-12-15.** Of that day's four rulings, 2 (the lifecycle
   lives in Dagda) and 4 (APPEND and SETRANGE by extents in the first version) stand, and 3 (a fresh period after
   a long stop) is kept by the rule that a restart begins every count again. **Ruling 1, "one chosen node deletes,
   with failover", goes with the lease:** here every holder frees its own copy of what only a hold kept, and no
   node is chosen. It is safe because such a copy was never named. Asked: that the maintainer confirms the
   replacement. Mimir agrees with it.
7. **To be seen, not chosen:** a value whose only copy was on a dead node that is neither back nor retired reads
   as an error until one of those happens (section 3); and nothing of Mimir's space is freed by audit until Mimir
   has designed when a dot is settled (section 5).

Not asked again here: the hold (it is G7's staged hold, as already promised to Aonbharr), and the fold rule, which
goes to the maintainer through the coordinator with its figures.
