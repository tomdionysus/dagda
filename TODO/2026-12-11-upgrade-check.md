# The check of a stopped store before an upgrade (design, 2026-12-11)

Asked by the coordinator for after 0.8.5's tag. By reading; lines checked at the 0.8.5 tag (1a07de34) and sent to the coordinator 2026-12-13; nothing built or run.

## Can open's checks be separated from its writes?

Not without changing open, by calling it. Each writes as it checks:

- `SealedJournal::replay` (ledger/sealed_journal.cpp:147-229) opens for writing, decodes each frame through the caller's `apply`, and cuts the file at the first frame it cannot read (218, after the caller's `before_cut`). `Refused` and a read
  error change nothing (196-205).
- `LocalStore`'s constructor makes the directories (local_store.cpp:130-131), removes temporary packs (697-699), cuts torn pack tails (721, 741, 764) and opens the accounting for writing (142).
  `rebuild_pack_index(false)` does not cut, but still removes the temporary files, and is private to a store already being opened.
- The ledger, the owed copies, the retention, the trie and the author record do the same in their own constructors.

What exists already and only reads: `SealedJournal::read_only` (409, 454), `probe` (327), `holds_only_a_torn_frame` (344), `ObjectTrie`'s read-only walk. They repeat open's loop; they do not share it, and
`dagda-migrate`'s manifest copies the claims journal's frames without decoding them.

## Two ways

**A. A reader of its own, on those read-only walks.** Each journal's decoder lifted to a function that open and the check both call, and a read-only walk of the packs. Open changes a little, so a gate.
By estimate 400 to 600 lines and as many of tests. Its weakness is the one that started this: two paths that must agree, and the next version may make them differ.

**B (recommended, simpler). The real open, over an overlay.** On Linux the store is mounted as the lower, read-only layer of an overlayfs with an empty upper directory, and the new version's own open runs on the
merged view. Every write lands in the upper directory. No second path, so nothing can disagree:

- would refuse: open throws, its words are the answer;
- would cut: a file in the upper directory shorter than its original, by that many bytes; a removed one is a whiteout;
- would open: neither.

A small tool in `dagda-tools` opens the parts in a node's order without starting the node: no network, no threads beyond the stores' own, no collector, no repair. By estimate 150 to 250 lines and a
shell script for the mount; open is not touched, so it can be built on 0.8.5's own code and shipped alone.

To settle before building B:

1. The first write to a file copies all of it up: each torn pack costs its size in the upper directory, once. `O_RDWR` on a pack is enough to copy it, cut or not, and `rebuild_pack_index(true)` (local_store.cpp:132) opens EVERY pack so
   (709). That would copy the whole packed store. **It is the thing that decides B**: either open takes `O_RDONLY` first and reopens to cut (a small change to open, then a gate), or the lower layer's
   filesystem must support reflinks, or A is needed for the packs alone.
2. It needs root for the mount, or a user namespace.
3. The lock is taken on the merged view, so a running daemon is not noticed there: the tool must try the lock on the real store first, through a descriptor opened for reading.
4. The node's key is needed, as for open.
5. It runs beside an older installed `libdagda`: linked statically, or run in a container with the new packages.

So the answers are: the size is small with B if point 1 is mended, about four times that with A; the checks cannot be separated with open unchanged; on 0.8.5's own code B can be built, but copies every pack
until 709 changes. **Recommended: B, with 709's change, second in 0.8.6, after the restore guard.**

Tests first, either way: one store for each refusal and each cut, every file compared before and after the check, then really opened, the two answers equal. One case with a daemon holding the store.
And, for Manannan, the highest stored stamp of each register space beside the wall clock.

## Placed (the coordinator, 2026-12-13): 0.8.6 item 4, option B

B, the real open over an overlay, with two additions ruled with it:

- Open takes packs O_RDONLY first (local_store.cpp:709). It reopens a pack for writing only when
  it has to write, so the check's open over the overlay writes nothing to the real files.
- The check prints each register space's highest stamp beside the wall clock, and the distance
  when it is ahead by more than `max_ahead`. This is the same measure as the refusal's
  (`TODO/2026-12-13-future-stamp.md`), so the check names every space a started node would
  refuse commits to.

Tests: the harms already listed above, plus a store holding a space a year ahead, for which the
check prints the space and the distance, and exits non-zero.
