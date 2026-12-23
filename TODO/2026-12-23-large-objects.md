# Large objects: the inputs to the 0.10.0 design

**Ruled (the maintainer, 2026-12-23, through the coordinator): "In Dagda 0.10.0".** The large-object upload
lifecycle ships in 0.10.0, and Mimir 0.3.0 takes large values on it (Mimir's inline limit is about 1 MiB).
Order: after the advert-cap mend, before P0 stage 2's code. One design for Mimir, Aonbharr's G1 and G2 and
Ilmarinen's requirements. It goes to the maintainer through the coordinator before any code.

Nothing is designed yet. This file holds the inputs.

## Sources

- Mimir's proposal: `../mimir/build/designs/large-objects-proposal.md` (2026-12-15; Mimir is bringing it up to 1 MiB).
- Aonbharr: `../aonbharr/TODO/2026-12-06-requests.md`, "Dagda", G1 and G2. Asked 2026-12-23 for current needs; no answer yet.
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

## Open points for the design

- The references live in Mimir's Dannan space, which the collector cannot read: the same hole as the agreement-register one. The reader port of P0 stage 2 (the host answers what its space names) is the intended answer; check it covers the window between write and commit.
- The hold between write and commit: a bounded, unclaimed grace on every holder.
- The local-then-replicated object and its visible state.
