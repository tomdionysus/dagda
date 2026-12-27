# Large objects: the inputs to the 0.10.0 design

**Ruled (the maintainer, 2026-12-23, through the coordinator): "In Dagda 0.10.0".** The large-object upload
lifecycle ships in 0.10.0, and Mimir 0.3.0 takes large values on it (Mimir's inline limit is about 1 MiB).
Order: after the advert-cap mend, before P0 stage 2's code. One design for Mimir, Aonbharr's G1 and G2 and
Ilmarinen's requirements. It goes to the maintainer through the coordinator before any code.

Nothing is designed yet. This file holds the inputs.

## Sources

- Mimir's proposal: `../mimir/build/designs/large-objects-proposal.md` (2026-12-15; Mimir is bringing it up to 1 MiB).
- Aonbharr: `../aonbharr/TODO/2026-12-06-requests.md`, "Dagda", G1 and G2. Its current needs are below.
- Ilmarinen: a refusal comes only after the last byte; nothing is claimed on refusal or abandonment; the whole object is never buffered.
- Tir ML: whole writes, reads whole or by tensor range, no resumable uploads.

## First thought (told Mimir and Aonbharr; Mimir says it suits most of its needs)

A one-piece value is one replicated object, then one register commit naming it (content-addressed, so a retry
is idempotent), with no lease and no piece list. The manifest, streaming and ranges apply past one piece.
Collection ties the object to the entry naming it, which P0 stage 2 gives.

## Mimir's needs (2026-12-23)

- **A value:** a Redis string from 1 MiB to proto-max-bulk-len (512 MiB by default, the operator may raise it). Strings only. Collections past 1 MiB are a separate question Mimir brings later.
- **The key's record** holds a short list of extents (object reference, offset, length). Mimir's commit is a Dannan round or transaction in Mimir's own space, not a Dagda register commit.
- **Writes (SET and its family, MSET, RESTORE):** bytes streamed as they arrive, never the whole value in one buffer; then one commit of the key. A declined guard or a dropped client claims nothing and the bytes are collectable at once. **The reference must not be collectable between the object's write and the key's commit, on any holder, for a bounded time Mimir states.**
- **Reads (GET, GETRANGE, STRLEN, BITCOUNT, LCS, DUMP, MIGRATE):** ranged reads, and the length without reading the bytes. Served by any node, a holder or not. A read fails cleanly within the reader's wait; one that has started must finish or the connection closes.
- **APPEND, SETRANGE, SETBIT, BITFIELD:** by extents (new bytes as a new object, a new extent in the key; a rewrite into one object past a limit of extents or dead bytes). Small repeated APPENDs stay inline in the key's record: that part is Mimir's.
- **COPY:** a second key naming the same objects, so an object has several owners. Collection must count both.
- **DEL, overwrite, expiry, FLUSHALL, SWAPDB:** the key's commit drops the reference; Dagda collects later, and never on an unknown outcome. No call to Dagda per object: collection finds unreferenced objects itself.
- **EXEC and scripts:** objects are written before the transaction; all become garbage together if it declines.
- **Durability:** at majority, the object is on a majority of its holders before the key commits. At `ephemeral`, the write is answered once in the accepting node's memory. So Mimir needs either an object readable locally at once and replicated after, with its state visible (local only, on k holders), or it keeps the bytes itself until Dagda has them. Which is cheaper is Dagda's to say.
- **Rates:** none measured. The gate is Valkey 8 on the same hardware: at `ephemeral`, a 1 to 16 MiB SET costs about a copy; at majority, slower only by the flush and one round trip. Mimir can measure Valkey if the design wants a number.
- **Abandoned uploads** are redone, not resumed. Content addressing saves rewriting pieces already held.

### Mimir's corrections (2026-12-23, later)

- **Who answers the reader port.** One Mimir node knows only its own store, and a node behind lacks a reference a majority committed. "Which objects does the space name" is safe only as the union over a majority of each slot's replica set, counting every value a node holds, accepted or committed. Short of a majority for a slot, nothing that slot could name is collected. Mimir gives each node's page at a root it names (a hybrid clock stamp; what was committed after it is the grace's to cover) and says which nodes make a slot's set. Whether Dagda's collector or a Mimir node takes the union is Dagda's to choose.
- **`ephemeral`:** a reference may sit on one node until its merge run is sent, and a cut-off node keeps answering, so that can last. The rule Mimir needs: an object not yet on a majority is never collected by a node other than the one holding the reference.
- Agreed: an object readable locally at once, replicated after, with its state visible. Mimir sets the grace before a key's commit.
- **Collections past 1 MiB are in scope, as a section** (the coordinator). Mimir owes the shape; tell Mimir when the design begins.
- **Valkey figures, received 2026-12-25; for sizing, not a gate.** Valkey 8.1.1 on build-host-3 (Pi 5, NVMe, ext4), one connection over
  loopback, no pipelining, 1 GiB over 8 keys a cell, a fresh server a cell, one run. SETs a second (p50 ms / p99 ms):

  | size | no AOF | AOF everysec | AOF always |
  |---|---|---|---|
  | 1 MiB | 1,101 (0.87 / 1.7) | 233 (2.4 / 52) | 88 (10.0 / 36) |
  | 2 MiB | 531 (1.8 / 2.9) | 121 (4.6 / 73) | 36 (26.2 / 63) |
  | 4 MiB | 266 (3.6 / 6.5) | 44 (11.2 / 178) | 17 (60.2 / 81) |
  | 8 MiB | 80 (11.9 / 26) | 18 (38.1 / 248) | 17 (55.4 / 109) |
  | 16 MiB | 37 (26.5 / 35) | 9.1 (80.1 / 407) | 9.4 (101.6 / 130) |

  Limits, Mimir's: Dagda and Ath each held a core there, so disk and memory were shared; "always" moved 69 to 88 MiB/s up to
  4 MiB and 138 to 151 at 8 and 16, unexplained; one node, no replica, no network to peers. Mimir reruns on a quiet machine any
  cell that decides something.

## Aonbharr's needs (2026-12-23)

G1 and G2 as written (spec 5.1 to 5.6), with one change: **it has a multipart upload, so "no resumable uploads" does not fit it.**

- **Sizes:** from 0 bytes with no upper bound of its own. Length is uint64; any limit is a setting. Proofs name files above one extent, above 2 GiB and 3 GiB; S3 later allows 5 TiB in up to 10000 parts. Most content is under one extent, so the cheap one-extent path is its common case too. No measured rates; reads outnumber writes by orders of magnitude. Its cap of 4 uploads a node exists only because a put holds the whole object.
- **Reads:** whole reads most common. Ranges of any (offset, length), down to one byte; suffix ranges need the length first; several ranges a request. One file read as 4 to 16 parallel ranges. Up to 256 at once on a node, many on one object (G6's merged misses). A slow reader holds at most one piece: backpressure per piece. Ranged reads on one-extent objects too. HEAD reads nothing.
- **Writers:** a PUT cut off by a restart fails and is retried; nothing is left behind (no claim, no object after the horizon: G7). **Multipart:** parts arrive over separate requests, outlive the connection and the node (the client may carry on through another node), in parallel, out of order, of sizes that are not extent-aligned (5 MiB to 5 GiB). The object is named only at complete; abort frees everything. Aonbharr recommends Dagda's writer take numbered parts, each durable as it lands, with complete assembling one manifest over them; that needs manifest entries of any length. Designed now even if built after the single-stream writer. The maintainer decides through the design.
- **How an object ends:** never deleted directly. A tenant's register entry (key = path) lists the id in its refs. It ends when no entry names it. Two paths may name one id, so writing content that exists should be cheap.
  - A large object is **one ref**, its manifest's id (a register holds at most 4096 refs).
  - The one-extent object is nameable straight from **Aonbharr's own register commit**, with no second commit of Dagda's.
  - An object written and never named is freed (G7).
  - Each extent and the manifest are at the asked durability, with evidence, before finish answers. Default durable, never below replicated.
- **The streamed writer:** feed under backpressure, a bounded number of extents in memory; an optional expected id checked at finish (it hashes SHA-256 as it streams); refusal after the last byte, claiming nothing.
- **No duplication:** one manifest format and one writer for Macha, Ilmarinen, Mimir and Aonbharr.

### Aonbharr's answers on multipart (2026-12-23, later)

- **The ETag may be the manifest's id.** The same bytes uploaded two ways may have two ids. Needed: the id is a collision-resistant function of the content (bytes plus part layout is fine), the same on every node, never changing, never reused. Aonbharr checks Content-Digest itself, per part for parts. A wish only: content-addressed extents, so the same bytes uploaded two ways share extents.
- **Aonbharr names the upload, one register entry per part** in a per-tenant uploads space: key `<upload>/<part number>`, value {length, digest, part id}, the part id its one ref. A re-sent part number replaces its entry. Not one record listing every part (last writer wins would drop parallel parts, and 4096 refs would cap the parts).
- Complete is Aonbharr's namespace commit naming the manifest, then its tombstones of the part entries. Abort and expiry are its own tombstones. The collector frees what nothing names.
- What it needs of Dagda:
  - (a) the manifest's one ref keeps every extent and part it lists alive;
  - (b) the manifest is assembled at complete from part ids written as separate objects, in any order and of any length, with no bytes copied;
  - (c) a part written and not yet named is freed if the commit never comes (G7, the staged hold; the same window as a PUT);
  - (d) each part write returns durability evidence at the asked level.

### Mimir's page (2026-12-23, later)

- A Mimir node answers its page from its own acceptor store (Dagda's DurableStore) with no round. It gives accepted and committed values alike. It resumes from a name, and from (name, index within the name) if one key can name more references than a page holds; Mimir would have that from the start. The page's bound, by count or bytes of references, is Dagda's to name.
- Three conditions:
  1. A node whose store is not ready says so (503 not_ready); the collector counts it as silent.
  2. The stamp is taken before the first load of the pass. The collector collects nothing created after the stamp of the oldest page it relies on. A page is never a snapshot of the slot.
  3. A record that does not decode makes its slot "unsure"; the page flags the slot and the collector counts that node as silent for it.
- Cost: loading a slot's names is memory in proportion to its names. A ranged load on the store (names after X, at most N) would make a page's cost flat; not needed to start. That is Dannan's AcceptorStore interface and Dagda's DurableStore.

## Open points for the design

- The references live in Mimir's Dannan space, which the collector cannot read: the same hole as the agreement-register one. The reader port of P0 stage 2 (the host answers what its space names) is the intended answer; check it covers the window between write and commit.
- The hold between write and commit: a bounded, unclaimed grace on every holder.
- The local-then-replicated object and its visible state.
- Multipart: parts are ordinary objects named by Aonbharr's own entries; Dagda adds only a manifest assembled from existing object ids with entries of any length. So multipart needs no upload state in Dagda. Still a decision for the maintainer.
- Who takes the union over a slot's majority for Mimir's reader port: the collector, or a Mimir node.
- The rule that an object not yet on a majority is collected only by the node holding its reference.
- Collections past 1 MiB, as a section, once Mimir sends the shape.

## The design's direction (2026-12-23; reasoning only, written before the code was read; "What the code does today" below corrects it)

This is where the thinking stood when the session's context ran out. It is a draft to write the design from, not the design.

**The principle.** Dagda needs no upload state machine. Mimir's lease and piece list are replaced by three small things, each built on P0 stages 2 and 3: a hold, a manifest, and a ranged read. The store alone knows which objects are manifests.

1. **The hold (G7's staged hold).** One hold per upload session, named (writer node, serial), time-bounded on each holder's own clock.
   - `Objects::hold(duration)` gives one; `WriteOptions::hold` puts a write under it; each put carries it, so the holder records copy and hold together. `extend(hold, duration)` and `drop(hold)` are one small message a node, whatever the number of extents.
   - A copy written under a hold and never claimed is freed when its last hold ends or is dropped, with no grace and no vote. This is safe only because, from stage 2, every reference is preceded by a retain on the holders (a register commit's own claims; a host's `Claims::retain` before an agreement change). A retain on a held copy makes an ordinary tagged claim; the hold then just ends.
   - Several objects for one EXEC go under one hold and are dropped together.
   - Holds are persisted in the claims ledger (a new operation, in the v20 format). A hold lost with its ledger leaves the copy to the ordinary unclaimed rule, the safe direction.
   - A write of content that already exists takes the hold on the holders and copies no bytes.
   - No host clock is ever compared with a holder's clock.
2. **The manifest.** An ordinary content-addressed object, flagged as a manifest when written, listing (id, length, kind: bytes or manifest) with the total length, a format version, and an optional SHA-256 of the whole content.
   - A value of one extent or less is a plain object; its id is its SHA-256. Above that the id is the manifest's. So the same bytes written the same way give the same id (a retry rewrites nothing), and no salt is needed, since claims are per space and dot.
   - A tree (an entry may name a manifest), so there is no size bound: one 16 MiB manifest lists about 400,000 extents.
   - `LargeWriter`: feed under backpressure, a bounded window of extents in flight, fixed cuts at `extent_size`, each extent an ordinary write under the session's hold at the asked level; finish writes the manifest, checks the caller's expected whole-content SHA-256 (Ilmarinen), and answers with summed evidence and the evidence of any extent not met. Refusal comes after the last byte and drops the hold.
   - `Objects::assemble(entries)` builds a manifest over ids already written, of any lengths, copying no bytes: this is all multipart needs. Parts are ordinary objects named by Aonbharr's own entries.
   - **How extents stay alive: two candidates, to decide.** (a) Recommended: a retain of a manifest expands it and claims every extent for the same space and dot, with the claim recording the root it came by ("via"); the audit asks the space about the root. One kind of audit, and absent nodes do not matter; the cost is a claim per extent each time the object is named (batched a node: a 5 TiB object is about 327,000 ids in a few messages). (b) Extents claimed by the manifest itself, freed when no member holds a claim or copy of it: one claim per naming, but a second kind of audit that must wait for every member known, since a member away may hold the manifest's only claim and none of its extents.
   - The retain learns an id is a manifest from the holders' answer, so register entries and host pages carry bare ids: no typed references.
3. **Ranged, streamed reads.** `read_range(id, offset, length)` on plain objects and manifests alike; `stat(id)` for the length; pull by `next()`, one piece handed out at a time.
   - The seal is per extent (AES-256-GCM over the whole object), so a one-byte range decrypts its extent. Two candidates, to decide: a shared, bounded, evictable window of decrypted extents on the node's retained-memory budget, pieces copied out, with a ranged remote get so the wire carries only the range; or extents sealed in segments as part of v20, so a range decrypts only what it touches. Check what v20 already rewrites (`2026-12-06-layout-v20.md`) before recommending.
   - G6's merged misses are already built (`SharedFetch`, below): a ranged read of an extent joins the same fetch.
4. **The host's reader (stage 2's port, not redesigned here).** Dagda never infers absence. A claim is released only on the space's word that it has seen the claim's dot and does not name the id. The answer must be true for the space, not the node: how the host knows (Mimir's union over a majority of each slot's set) is the host's, so Dagda learns nothing of slots. A merging write's dot is not covered by a node that has not received its run, which gives Mimir's rule for `ephemeral` with no special case.
   - Open with Mimir: for a voted change, "covered" must mean settled (chosen or dead for good). A value accepted on a minority may be chosen much later by a recovery, so a union over a majority does not by itself cover an in-flight accept. Mimir must say how a node knows a dot is settled (Dannan 0.16.0's per-slot stamp floor may be the hook); until it can, it answers "cannot say" and nothing is freed.
   - The hosts described the port as an enumeration (paged, with a cursor, at a root); stage 2's audit asks about a page of the holder's ids. Reconcile in stage 2: the host's enumeration builds the node's inventory of the space, as a head walk does for a register.
5. **`ephemeral` for Mimir:** check that a read finds a queued `ephemeral` object at once on the accepting node; its state is the ticket's evidence and `copies()`.
6. **Not in Dagda:** Mimir's extent list in the key (APPEND, SETRANGE), its small-tail inlining, per-client caps. Manifest entries that slice an object are left out until a host needs them; the format has a version.
7. **Formats, all riding the v20 cut:** the manifest flag on an object; hold records; the claim's root; new message numbers (put under a hold, extend and drop, ranged get, stat, a retain reply that flags manifests). Contract version 10.

**Decisions to put to the maintainer, each with a recommendation:** multipart by `assemble` in 0.10.0; extents claimed through the root (a) over (b); the read window over segment seals unless v20 makes segments cheap; the large object's id is the manifest's, with the content digest a checked field; the hold as above.

**Then:** the red tests by stage (hold, manifest and writer, assemble, ranged read, the collector over manifests), and the build order.

## A third caller (the coordinator, 2026-12-23)

Epona (a new marketplace system, pinning Dagda 0.10.0) planned its own resumable uploads in 8 MiB parts, for pictures up to 32 MiB and video up to 150 MiB; the coordinator told it to write none and to send its needs here. Hearth will need the same for media. So resumable numbered parts have three callers (Aonbharr, Epona, Hearth): weigh that in the multipart recommendation. Still to settle from Epona's needs when they come: whether "resumable" needs anything `assemble` plus the hold does not give (a part list a client can ask for after a crash is the host's own record under this design).

### Epona's needs (Epona, 2026-12-23, sent directly at the coordinator's asking)

Epona is the marketplace on Dannan and Dagda (`../epona`). People upload photographs and video from telephones. It writes no part storage or assembly of its own and keeps only its HTTP upload routes over Dagda's. Not urgent. The figures are defaults from Epona's docs/limits.md, a draft the maintainer has not yet read. Reply to Epona when the design says which of these it carries and which it does not; none is owed before.

1. Numbered parts, durable when the part's write is acknowledged, with evidence of how many nodes hold it. Why: a telephone on a poor connection sends a 150 MB video in pieces and must not send any piece twice because a node was lost.
2. Any node takes any part, and any node answers "which parts are held". Why: Epona's nodes are alike and a broken upload comes back to a different one.
3. A part sent twice with the same number and bytes is the same part; with different bytes it is refused, not last writer wins.
4. The part size is the caller's: 8 MiB by default (its setting media.part_max), the last part shorter. No least part size above 1 byte, or, if Dagda needs one, stated, so Epona's route can state it.
5. The whole object's size is the caller's bound, not Dagda's: 32 MiB a picture and 157,286,400 bytes a video by default, both settings an operator may raise. A cap of Dagda's below what an operator sets would be a defect (the capability principle). The assembled object must be readable as one seekable thing (by Taliesin) whatever its extents.
6. The first bytes readable before completion: Epona tells the type from the bytes of part 1, never from a name or header, and refuses the upload at once if the type is not allowed.
7. Complete names the parts and yields one immutable object in the domain the caller gave, sealed as any other; atomic, and done once however often it is asked (Epona retries with the same Change-Id).
8. Abandon by the one who began it; and an unfinished upload collected after a time the caller gives at begin (24 hours by default, media.upload_keep_ms), with nothing left claimed.
9. Who may write, complete or abandon is Epona's decision, made before it calls Dagda (the account that began it); Dagda need only hold the upload under the caller's domain and an id that cannot be guessed.
10. A count of open uploads and their bytes, readable, so an operator can see them; no bound on how many are open that Epona cannot set.
11. A fake for tests, and waits and thread safety declared as Dagda's other contracts are.

### Mimir's shape for collections past 1 MiB (received 2026-12-23, a proposal)

Mimir's file: `../mimir/build/designs/collections-past-1mib.md` (about 110 lines; nothing built; it stands on Mimir's
unapproved write-path redesign and on Dannan 0.17.0's one-slot accept). Read it whole before writing the design.

The short of it: a large collection's structure never enters Dagda. Dagda's objects are immutable and found by content, and
a collection changes a member at a time, so an object per write would make HSET cost an object write. Mimir splits a
collection over several registers in the key's own slot (a small root under the key's name, parts of 64 to 256 KiB under
reserved names computed from key, generation and part number); a write is one accept of root and part.

What it asks of Dagda:

1. No new kind of object and nothing new in the upload lifecycle.
2. A single element past Mimir's limit (a hash field's value, a list element, a stream field, a set or sorted-set member) is
   by reference exactly as a string is. One key may so name thousands of references, sitting in its parts, which are
   ordinary names to the page; the (name, index) resume covers it. COPY of a collection adds an owner to every object it
   names in one go: **counting owners must not need a call per object.** Mimir identifies a large member by its own digest
   and does not rely on the object id being equal for equal bytes.
3. The hold between an object's write and the commit naming it stays short however large the command: a RESTORE of many
   large elements writes each staged part (a value in Mimir's space, not yet named by a root) as soon as its objects are
   written, and the page reports every value a node holds, named by a root or not. No hold lasts a whole command.
4. DurableStore: a 10 GiB hash is 40,000 to 160,000 names in one slot, so **the ranged load (names after X, at most N) is
   needed** (Dannan 0.16.0's `load_page`, which DurableStore does not yet override: see the repin item in ACTIVE.md); the
   fold rule suits a part when it is in proportion to the value's size (Mimir set `fold_bytes`; it asks whether a
   proportional rule is better made Dagda's). `max_value_bytes` at the inline limit then holds for every name.

**To put to the maintainer in the design, as an open decision, marked Mimir's recommendation and not settled:** the ruling's
words are "a larger value lives in Dagda by reference". For a collection Mimir reads that as its large elements in Dagda and
its structure split over registers, none past the limit, no message past a round. Mimir's file has a table of the two other
readings and why each costs an object write per member write; the design carries that section.

Still owed by Mimir (the Valkey SET figures came 2026-12-25, above): its 2026-12-15 proposal brought up to the
one-piece shape when Dagda asks.

## What the code does today (read 2026-12-23 on `feature/dannan-0160`; lines are that branch's)

Read by an agent and spot-checked here where a recommendation rests on it (the seal, the ephemeral queue, the unclaimed rule, v20's re-seal, the merged fetch).

- **The host's calls** (`Context::Objects`, dagda/context.h:391-555): write (throws past one extent), read (the whole plaintext), put_here, put_deferred_here, locally_available, cache_local, hydrate, ensure_local, has, copies, remove, unreferenced; `Claims::retain` (:581, :584), retained, retain_data_here. **There is no stat or length call, no ranged read, no manifest, no streamed writer and no hold.** Inside, `StoragePool::payload_size(id)` (storage_pool.h:244) gives the plaintext length without a read.
- **Durability** (distributed_store.h:69-83): ephemeral, persisted, replicated, durable. docs/guide/objects.md lists three and leaves out ephemeral: a docs gap to mend with the design.
- **Sizes:** `extent_size` 16 MiB (distributed_store.h:370); `message::max_object_bytes` 128 MiB (store/messages.h:85); `check_write` refuses past `extent_size` (distributed_store.cpp:1075-1078); the server answers 413 (storage_server.cpp:502).
- **The seal is one AES-256-GCM seal over the whole object** (sealing.cpp:22-47), under "dagda/seal/19", the domain and the id; an open checks the tag, the size and that the plaintext hashes to the id. No part of an object can be opened alone. On the wire an object travels as plaintext in one put_object message, which Dannan fragments.
- **The id** is SHA-256 of the plaintext, unsalted; SHA-384 in v20.
- **v20 re-seals every object** (`2026-12-06-layout-v20.md`, "The migration": per object read, open under the v19 key, seal under the v20 key and associated data, write the new file). It says nothing of segments. So a segmented seal costs no second rewrite if it is part of the v20 form, and a whole rewrite of its own if it comes later: the input for "segment seals or a read window".
- **The unclaimed rule:** `Collector::data_step` (ledger/collector.cpp:215-255), orphan grace max(garbage_grace 30 days, retry_window 300 s); `StoragePool::gc_step` (storage_pool.cpp:1264-1324) frees by `remove_if_older_than`, and a put of an object already held refreshes its age (:1309-1313).
- **Ephemeral:** the write is copied and queued (`submit`, distributed_store.cpp:1515-1551), acknowledged at once with every replica "queued", bounded by `ephemeral_queue_bytes` (64 MiB). The queue is not indexed by id: **no path was found by which a read sees a queued ephemeral object** before its job runs. Mimir's read-after-acknowledgement needs one.
- **Retain** (storage_server.cpp:449-468): class, dot, ids (at most 1,000,000), an optional principal; the reply is an empty "processed" or 409 "not_present". It tells nothing of an id's size or kind. Claims ledger operations are add, release, prune (ledger/retention.h:36-88); a trie record holds at most 682 origins. `RegisterMap::refs_max` 4096, `value_max_bytes` 64 KiB (heads/register_map.h:313-315).
- **G6 is built:** concurrent remote gets of one id share one `SharedFetch` (distributed_store.cpp:511, :2924-2972). The plan's older lines that list it as owed are corrected.
- **Memory:** `DataResourceArbiter` (`data_inflight_bytes` 128 MiB, `foreground_reserve` 32 MiB); a remote get takes a lease of `extent_size`. `PersistentBlockCache` holds sealed loose objects, `max_blocks` 0 (off) by default.
- **The direction's two slips:** "an optional SHA-256 of the whole content" (v20's digest is SHA-384, while Aonbharr and Ilmarinen hash SHA-256 themselves: the manifest must name the digest's algorithm, not assume the id's); "the seal is per extent" is true only because every object is one extent today.
