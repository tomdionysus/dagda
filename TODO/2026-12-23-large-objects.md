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
- Valkey figures (SET at 1, 2, 4, 8, 16 MiB, one connection) come when Mimir next holds cores.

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

## Open points for the design

- The references live in Mimir's Dannan space, which the collector cannot read: the same hole as the agreement-register one. The reader port of P0 stage 2 (the host answers what its space names) is the intended answer; check it covers the window between write and commit.
- The hold between write and commit: a bounded, unclaimed grace on every holder.
- The local-then-replicated object and its visible state.
- Multipart: numbered parts durable as they land, a manifest with entries of any length, the upload outliving its node. A decision for the maintainer.
- Who takes the union over a slot's majority for Mimir's reader port: the collector, or a Mimir node.
- The rule that an object not yet on a majority is collected only by the node holding its reference.
- Collections past 1 MiB, as a section, once Mimir sends the shape.
