# Every head space feeds the collector: design

Status: accepted by the coordinator for 0.9.0 (2026-12-13), placed after the heal and step 2b. Tests first.

## The hole

The node's own reachability provider reads only register spaces (`node.h:520-522`, `865-869`:
`heads::RegisterReachability` over `heads::RegisterSpaces`). A head space opened through `Context::heads()` with a
value codec of its own (`heads::TreeValues<Value>`, `tree.h:214-238`) reports what each value references to the
space's census, but nothing passes that to the collector. Objects named only there are kept only because nothing
collects them, and they are never reclaimed: growth with no removal, Dagda's fault (the maintainer, 2026-12-10).

## The rule (the coordinator's condition, first)

A space feeds reclaim only once it **declares** that its values report their references. Until it declares it,
everything it claims stays pinned, exactly as today. A space that has not declared must never make its objects look
unreferenced. If it did, turning this on would delete the live forge's packs, whose shard entries report nothing today.

- The declaration is an option of the space, recorded in its head like `RegisterForm`. A node that opens the space
  with a different setting is refused, so no two nodes judge one space differently.
- A register space is declared by construction: its refs are its references.
- For a declared space, the node's own provider unions the space's census (its current heads, all of them while
  more than one stands) into the inventory, with the same protections register spaces have: claims under the
  commit's dot released only by the space's release clock, and tree nodes of a superseded head kept until the grace.
- Ids inside an object's bytes are not seen. A value must name directly every object it keeps alive, so a pack
  entry names the pack index **and** the pack's extents, not just the index whose bytes list them.

## Forced tests (red before, green after)

1. An undeclared space holding claimed DATA and CONTROL; the collector runs past `garbage_grace`; every byte survives.
2. A declared space whose value stops naming an object (a withdraw); past the grace the object is freed on every
   node, and kept until then (a reader of the old head within the grace reads it).
3. A declared space opened elsewhere as undeclared is refused, saying what the head records.
4. Two heads standing in a declared space: what either names stays.

## Dependants (swept 2026-12-13, read only)

| Dependant | Objects named outside register refs | Today | What it does |
|---|---|---|---|
| Ilmarinen (develop 2a4dd37) | Shard space (`repo/shard.cpp:61-99`, `references()` returns `{}` at :81-85): pack index, midx, reach index (CONTROL); LFS pieces (DATA); pack extents listed only inside the pack index's bytes (`git/pack_index.cpp:69-97`) | Held by each commit's `introduced()` claim (`shard.cpp:426-444`) and `ControlClaims` (every_node, never released, `repo/control_claims.h`) | Fills `references()` with the index, midx, reach index, LFS pieces and every pack extent directly; then declares; then AddPack's explicit claims go (the old ones are released once every node runs it). Its 0.2.0. |
| Macha (feature/stack-config 585622f3) | Its own metadata replica, not a Dagda head space: extents, namespace nodes, tombstone batches, catalogue shards | Its own `ReachabilityProvider` (`src/ledger/macha_reachability.hpp:46-73`), registered per domain | Nothing: the union keeps what either provider names. |
| Tir ML | Chunk ids in `ChunkedRecord` bytes, every one also in refs; legacy v1 `LatestRecord` holds one id in bytes only, decoded but written only by a test | Register refs | Nothing for current records. A v1 record still on disk is unprotected once its claim is released: worth telling Tir ML. |
| Aonbharr | Content and gzip ids, every one in refs | Register refs | Nothing. |
| Mimir (feature/checkpoints) | Checkpoint DATA named in refs | Register refs | Nothing. |
| Manannan, Lugh | No objects | | Nothing. |
| Lir | Does not use Dagda | | Nothing. |

No dependant other than Ilmarinen has a non-register head space. Because the rule protects an undeclared space,
turning this on changes nothing for anyone until Ilmarinen declares.
