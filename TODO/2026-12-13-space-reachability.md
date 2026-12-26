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

## The shape (2026-12-26, Dagda's proposal; no code yet)

Only additions, so a codec that names no CONTROL object compiles and behaves as it does now.

- `TreeReferences` and `TreeRecordShape` each gain, last, `std::vector<ObjectId> control`: the CONTROL objects the value
  names, beside `data`. `TreeRecords` gains `child_control(record)`, returning no id unless overridden, beside
  `child_data(record)`. A spill's records say theirs through `spill_shape`, whose answer is a `TreeRecordShape`.
- Two lists, not one list of ids with kinds: an id named as the wrong kind would otherwise be looked for in the wrong store,
  and the two are counted, claimed and collected apart already.
- The space's own tree nodes are never named by a value; the tree adds them itself.
- The space's options gain one flag, `values_say_references`, false unless given, recorded in the head. Opened with another
  setting, the space is refused by name. An existing space is turned on by one decided or merged commit that changes the
  record, once every member runs a build that knows it; it is never turned off again, since a value written while it was
  off may name what it did not say. **Before it is turned on, every value already in the space must be one whose codec says
  its references**: the check reads the values as they decode now, not what was reported when they were written.
- `references()` and `shape()` must agree for the same value; a commit whose value says one and whose leaf reads as the
  other is refused, so that a codec's mistake is found at the write and not by the collector.

## Forced tests (red before, green after)

1. An undeclared space holding claimed DATA and CONTROL; the collector runs past `garbage_grace`; every byte survives.
2. A declared space whose value stops naming an object (a withdraw); past the grace the object is freed on every
   node, and kept until then (a reader of the old head within the grace reads it).
3. A declared space opened elsewhere as undeclared is refused, saying what the head records.
4. Two heads standing in a declared space: what either names stays.
5. A declared space's value names a CONTROL object, inline, in a child record and in a spill: it survives the grace; the
   value stops naming it and it goes. With the CONTROL list ignored, the first half fails.
6. A codec whose `references()` and `shape()` differ over a CONTROL id: the commit is refused, naming the key.

## Dependants (swept 2026-12-13, read only)

| Dependant | Objects named outside register refs | Today | What it does |
|---|---|---|---|
| Ilmarinen (develop 2a4dd37) | Shard space (`repo/shard.cpp:61-99`, `references()` returns `{}` at :81-85): pack index, midx, reach index (CONTROL); LFS pieces (DATA); pack extents listed only inside the pack index's bytes (`git/pack_index.cpp:69-97`) | Held by each commit's `introduced()` claim (`shard.cpp:426-444`) and `ControlClaims` (every_node, never released, `repo/control_claims.h`) | Fills `references()` with the index, midx, reach index, LFS pieces and every pack extent directly; then declares; then AddPack's explicit claims go (the old ones are released once every node runs it). Its 0.2.0. |
| Macha (feature/stack-config 585622f3) | Its own metadata replica, not a Dagda head space: extents, namespace nodes, tombstone batches, catalogue shards | Its own `ReachabilityProvider` (`src/ledger/macha_reachability.hpp:46-73`), registered per domain | Nothing: the union keeps what either provider names. |
| Tir ML | Chunk ids in `ChunkedRecord` bytes, every one also in refs; every v1 `LatestRecord` put also named its id in refs (0f5d833 to 4b5f4bc, the coordinator) | Register refs | Nothing. |
| Aonbharr | Content and gzip ids, every one in refs | Register refs | Nothing. |
| Mimir (feature/checkpoints) | Checkpoint DATA named in refs | Register refs | Nothing. |
| Manannan, Lugh | No objects | | Nothing. |
| Lir | Does not use Dagda | | Nothing. |

No dependant other than Ilmarinen has a non-register head space. Because the rule protects an undeclared space,
turning this on changes nothing for anyone until Ilmarinen declares.
