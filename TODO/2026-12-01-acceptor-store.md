# The durable acceptor store: design

Status: proposed, 2026-12-01, for Kvasir before it is built (ACTIVE.md, "After 0.5.0"). The maintainer's constraint
of 2026-12-01 holds here too: very efficient, no busy waits.

## What it is

`dannan::agree::AcceptorStore` (Dannan `dannan/agree/agreement.h`) is the state an acceptor of Dannan's leaderless
agreement keeps per space: per slot, the slot's record and floor, and per name an `AcceptorState` (promised and
accepted ballots, the value or a delta on a base, its summary, `changed_at`, ancestry). Dannan ships `MemoryStore`,
which forgets everything at a restart and so may not vote until `Agreement::recover()` has caught it up. Dagda
provides the durable one, `dagda::agree::DurableStore`, so an acceptor keeps its votes across a restart and a
cluster restart needs no recovery round.

Users: Kvasir (its manifests' space), and any hosted system that serves agreement from a Dagda node.

## The contract it must keep

- `keep(slot, held)` is one durable step, all or nothing, and "kept" survives a crash at any point after `done`.
- Every delta is checked before any is applied; one that cannot be applied answers `need_whole` and keeps nothing.
- `load` answers from what is kept; `value` may answer only what lies past a summary.
- `ready()` is false after a restart that lost state, until `caught_up()`.
- Calls arrive one request at a time per space; `done` is never called inline.

## Shape

One store per agreement space, on the node's state device, sealed under the node-local key with the domain in every
frame's AAD (the v19 rule), as the head replica's own journal is (`heads/sealed_file.h`).

- **A journal of keeps.** Each `keep()` is one sealed frame: the slot, its record and floor, and each name's state as
  given, a delta kept as the delta with its base, not as the value it makes. Appended, then synced, then `done`.
- **Group commit.** Keeps arriving while a sync is in flight wait for the next one together: one sync per batch, not
  per keep. Each `done` is posted when its batch is durable. One writer thread per store, woken by a condition
  variable when a keep is queued; it never wakes otherwise.
- **An index in memory.** Per slot, per name: the ballots, `has_value`, the summary, `changed_at`, the ancestry, and
  where the value lives (an offset into the checkpoint or the journal, or the bytes themselves under a small-value
  bound). `load` without values and every ballot check answer from memory with no read.
- **Values read on demand.** `load` with values and `value` read the bytes from where the index says, applying a
  delta chain from its whole base. Small values (proposed: up to 4 KiB) stay in memory, so most reads touch no file.
- **Checkpoints.** Past a journal bound (proposed: 8 MiB or 4096 frames, the replica's own pattern), the writer
  thread writes a checkpoint of every slot's whole state, values folded, syncs it, renames it into place, and starts
  an empty journal. Only then are the old files removed. A crash at any point leaves either the old pair or the new
  one.
- **Open.** Read the checkpoint, replay the journal frame by frame; a torn or unauthenticated tail is truncated, an
  authenticated frame this version cannot read refuses the open (0.5.1's rule for journals). A store that opened its
  files whole is `ready()` at once. Missing or unreadable files, with the node's marker saying the store existed,
  open it empty and not ready until `caught_up()`.

## Cost

- A keep: one frame encoded and sealed, appended; one sync shared with every keep in its batch.
- A load without values, and every ballot comparison: memory only.
- A value read: memory for small values; otherwise one positioned read per delta-chain link, bounded by the checkpoint
  that folds chains.
- Nothing polls; the writer sleeps until a keep is queued or a checkpoint is due by size.

## Questions for Kvasir

1. **Value sizes.** How large is a manifest value at the upper end, and how large are its deltas? This sets the
   small-value bound and whether delta chains need folding before a checkpoint.
2. **Write rate.** Keeps per second per node at peak, and how many slots a space uses (Dannan's default is 256). This
   sets the batch and the journal bound.
3. **`value(since)`.** Does Kvasir's reduction ask for "past a summary"? If so, the store answers from the delta chain
   after that summary; if not, whole values only, which is simpler.
4. **Where the space lives.** One store per agreement space, under the node's state directory, named by the space.
   Any reason a space would need its own device?

## Tests first

- A keep acknowledged and then a crash (the process killed after `done`): it is there on reopen.
- A crash mid-frame and mid-checkpoint: the store reopens to the last acknowledged keep, never past or before it.
- A delta that cannot be applied: `need_whole`, nothing of the request kept.
- Many concurrent keeps: one sync per batch, counted.
- An authenticated frame this version cannot read refuses the open, naming the file and offset.
- Lost state: not ready until `caught_up()`.
- Dannan's agreement suite, run against `DurableStore` in place of `MemoryStore`, passes unchanged.

## Ath's answers (2026-12-06)

Ath (a POSIX filesystem on Dannan and Dagda, `../ath`) is a second user: every filesystem's metadata is acceptor
state, so it must survive a whole-cluster restart. Values are directory shards holding inodes inline, tens to a few
hundred KiB, split by size well under 1 MiB, changed by deltas; the write rate is every metadata operation, so group
commit is required; `value(since)` is not needed yet; one store per space on the state device. So most of Ath's
values lie past the 4 KiB small-value bound: reads of them touch the file, and delta chains need folding before they
grow long (the checkpoint does it; a per-name chain bound may be needed as well). How Ath's claims and reachability
work (a domain per filesystem with Ath as provider, register-map refs, or providers unioned) waits on the
maintainer's ruling.
