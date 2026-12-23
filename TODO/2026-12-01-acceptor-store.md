# The durable acceptor store: design

Status: agreed for 0.11.0 (the coordinator, 2026-12-07); Kvasir's answers folded in 2026-12-07 (below), the shape revised to them;
tests first. Users: Kvasir, Ath, Lugh (P8.6). The maintainer's constraint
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
- **Segments, not whole checkpoints** (revised for Kvasir's figures: about 100 ranges a node, values to 4 MiB, so a
  checkpoint of every value each 8 MiB of journal would rewrite hundreds of MiB per few MiB of change). The journal is
  a run of sealed segment files (proposed 64 MiB each). The writer thread, when the oldest segment's live fraction
  falls under a half, copies only its still-live records to the head and removes it, after the copy is synced. The
  index's own state (ballots, summaries, locations) is written as a small index snapshot with each removal, so open
  reads the snapshot and replays the segments after it. Work is in proportion to change, never to the whole state.
- **Delta chains are folded by the store** at 64 links or 1 MiB of deltas for a name: the writer applies the chain and
  appends the whole value as a record, superseding the links. Kvasir's own fold sends a whole value and empties the
  chain anyway; no reader ever walks more than the bound.
- **Frames carry whole values to 16 MiB** (Kvasir's refusal bound) plus their record; a larger value is refused at
  `keep` with nothing kept.
- **Open.** Read the checkpoint, replay the journal frame by frame; a torn or unauthenticated tail is truncated, an
  authenticated frame this version cannot read refuses the open (0.5.1's rule for journals). A store that opened its
  files whole is `ready()` at once. Missing or unreadable files, with the node's marker saying the store existed,
  open it empty and not ready until `caught_up()`.

## Cost

- A keep: one frame encoded and sealed, appended; one sync shared with every keep in its batch.
- A load without values, and every ballot comparison: memory only.
- A value read: memory for small values; otherwise one positioned read per delta-chain link, bounded by the checkpoint
  that folds chains.
- Nothing polls; the writer sleeps until a keep is queued or a segment is due for compaction by size.
- Kvasir's peak (about 5,000 keeps a second a node, batched by its 10 to 20 ms group commit): one sync per batch,
  so the sync rate is the batch rate, not the keep rate. The index is per name and compact (ballots, summary,
  location; no value bytes past the small bound) for tens of thousands of names a space.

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

## Kvasir's answers (2026-12-07)

Kvasir keeps each range as one name in its rows space: the fold position (the manifest itself is in its head space
under `manifest/<range>`), the unfolded tail of decided batches since the last fold, and the dedup window of applied
commit ids. Each change is one proposer batch as a delta. Figures are its design bounds, enforced on its side:

1. **Sizes.** A value normally under 4 MiB, never over 16 MiB (Kvasir refuses writes until its fold lands); typical a
   few KiB to a few hundred KiB. Deltas 1 to 64 KiB, capped at 1 MiB; a larger write set goes into Dagda objects at
   persisted first and the delta names them. Kvasir's fold sends a whole value; chains are at most a few hundred
   links, usually tens. Fold at a bound (64 links or 1 MiB) on the store's side; Kvasir does not depend on chains.
2. **Rate.** At most 50 to 100 batches a second a busy range, plus promises on a takeover; up to about 100 active
   ranges a node: about 5,000 keeps a second a node, nearly all batched. Group commit required. 256 slots is fine;
   hundreds to tens of thousands of names a space a node.
3. **`value(since)`:** no; whole values only.
4. **Placement:** one store per space under the state directory, named by the space; no space needs its own device.
   One space for rows, perhaps a second for the range map.

Kvasir also needs `ready()`/`caught_up()` before a replica votes, and the sync before `done` (its replicated level).
Both are in the contract above. So: no `value(since)`; segments with compaction replace whole checkpoints; the store
folds chains at 64 links or 1 MiB; frames to 16 MiB plus the record. Kvasir, Ath and Lugh need it, so it qualifies.

## Large values (2026-12-10; as built)

A value that does not fit its keep's frame (4 MiB) is a run of sealed chunk frames, then the keep's frame naming them.
The keep counts only once that frame is synced; chunks no keep names are dead and compaction takes them. Chosen over one
huge frame (one huge seal and read) and over Dagda objects named by the frame (a vote would depend on the object store).
`max_value_bytes` is an option, 16 MiB by default; past it a keep is refused whole.

What the network carries is less, and not the store's: see Dannan's answers below. Mimir asked for 256 MiB, then chose to
ship 0.3.0 with a lower, measured limit; its figure says whether the default here is enough.

## Settled 2026-12-10 (Mimir's answers, and a reading of Dannan 0.14.1)

- **`fresh`, default false.** No files and no marker: ready only if the host says the space is new, else not ready
  until `caught_up()`. A node upgrading from `MemoryStore` has voted and has no files; opening ready would forget its
  promises. Test it.
- **Enumeration.** An asynchronous page of a slot's names in order, resuming after a name, bounded by names and by
  value bytes (a value past the bound comes alone); names without values from the index. In place of
  `MemoryStore::each_held`.
- **The small-value bound is an option** (4 KiB by default).
- **A failed append or sync** answers every keep waiting on it not kept, refuses every later keep, and makes `ready()`
  false until the store is reopened: the file's contents are unknown after it.
- **Damage is not a tear.** `SealedJournal::replay` truncates at the first frame that will not open, which would drop
  acknowledged votes in silence. Each frame here carries its sequence number and the highest sequence known synced
  when it was written; a later frame that authenticates and vouches for a missing one proves loss: not ready until
  `caught_up()`. A hole nothing vouches for is an unacknowledged tail and is cut. Damage to the
  last synced batch, with nothing written after it, is what the note below is for.
- **On Dannan's `storage::FileSystem`** (in 0.14.1), not raw descriptors, so crashes are tested on its simulated disk;
  frames by `heads::seal_frame`, whose associated data is any length (`SealedJournal`'s is 8 bytes): domain, space and
  segment.
- **Group commit cannot batch today.** Dannan serves one request at a time per space and takes the next only after
  `keep`'s `done` (`dannan/agree/agreement.cpp:150`, `:513`), so each keep costs a sync and a large keep holds up the
  small ones. Enough for Mimir (under 100 a second, not measured); not for Kvasir's 5,000 or for Ath. Dannan is asked
  whether different slots may run at once for a store that allows it. The store batches whatever arrives together, so
  it is right either way. Tell Kvasir and Ath once Dannan answers.

## The format and the code's shape (2026-12-10, before the first commit)

Where this differs from "Shape" above, this holds.

- **Files**, under the directory the host gives: `lock`, `state` (the marker) and `<16 hex>.seg` segments. The marker is
  sealed under segment number 0 and replaced by write, sync, rename, directory sync. It holds: version, whether the
  store is whole, the oldest segment needed and its first sequence, the newest segment, the last synced sequence, the
  floor. A store opened not ready writes "not whole" before it takes a keep, and `caught_up()` writes "whole", so a
  restart half way through a recovery is still not ready. A new segment is made durable, then named in the marker, then
  written to; so a missing one is proved lost.
- **Frames**, by `heads::seal_frame`; associated data "dagda/agree/1", domain, space id, segment number (u64). Each
  starts with a version, a kind, its sequence (one on from the last), and the last sequence then known synced. Kinds: a
  keep (slot, record, floor, names) and a chunk (value bytes).
- **A name in a keep** is erased, or its state and its value's pieces: base pieces, then deltas. A piece is bytes here,
  or a place (segment, frame offset and length, position, length), so a keep that leaves a value alone names where it
  lies and replay never depends on an earlier frame. Bytes go in the keep's own frame while it stays under 4 MiB, else
  in chunk frames before it.
- **The note** (settled with Dannan, 2026-12-10). The file `note`: two sealed copies, 4096 bytes apart, written in turn,
  each saying how far the log has been synced; its associated data is segment 0's plus "note". Written without a sync
  when the store falls idle, and at the end of an open. At open the larger of the note and the marker vouches for the
  log, so a log that ends before it is lost state, not a tear. A torn note counts as no note; a note with no log is lost
  state even where the host says fresh. Still exposed: the last batch damaged before its note reached the disk, and a
  disk that lied about the sync and lost the note too. Reasons for this over the alternatives: the plan's Decisions.
- **A batch never spans segments.** At open the sequences must run on without a gap from the marker's first. A gap above
  every last-synced sequence read anywhere, the note included, is a torn tail: cut there, synced. Any other, or a missing segment, or a
  live value in a frame that is gone, is loss: what can be read is kept (a name whose value is gone is dropped), copied
  into new segments, and the store is not ready. What is read at open is synced before anything is answered from it. A sync alone is
  not enough: after one that failed, Linux may mark the pages clean and keep them, so the frames after the last sequence vouched for are written again first; if that sync fails the store does
  not open. The directory is synced too, since a process may have died between the marker's rename and its sync. A
  read that fails refuses the open and cuts nothing. No frame opening and the marker not either is the wrong key: refused.
- **Compaction is oldest first only**, when the files exceed twice the live bytes plus one segment: names, values and
  slot records with anything in the oldest segment are written whole to the newest in steps of about 4 MiB, between
  keeps; synced; the marker moves on; the file goes. Oldest first makes an erasure in it safe to drop. This replaces
  "under half live", the index snapshot and the mark frame: open replays at most twice the live bytes. Reconsider the
  snapshot for Kvasir.
- **A full disk refuses the keep, and nothing else**: what was written of the batch is cut off, and the store still votes.
  Any other failed write or sync stops it.
- **Folding happens in the keep**: a delta is applied there anyway (its summary is over the whole value), so past 64
  links, 1 MiB, or half the value's size, the whole value is written instead. Each delta keep therefore reads its
  value; no cache until a measurement asks for one.
- **No thread and no factory**: the constructor opens (and may wait on the disk and throw); disk work runs in order on a
  strand over an executor the host gives; completions are posted to the other executor. The codec is `MemoryStore::Codec`
  and is called on the disk executor.
- **The floor only rises**: the maximum of what is held and what `keep` is given, never assigned (`MemoryStore` assigns).
  Dannan: `keep` is handed the floor its own `load` saw, and recovery keeps outside the queue.
- **A value that cannot be read back** (an I/O error, a frame that will not open) stops the store voting; `load` answers
  the state as holding a value it does not carry, never as empty, and `value` answers nothing.
- **Not built: a small keep overtaking a large one.** Dannan takes the next request only after `done`, so nothing could
  use it. Its test goes with it.

## Dannan's answers (2026-12-10, from reading its develop; nothing run)

- At the defaults one accept over 120 MiB is refused by the sender's outbound queue (128 MiB less 8 MiB), and the caller
  sees only a missed deadline. `session_limits` raises it, receivers first. Dannan advises values to about 8 MiB. Mimir
  is told; its 256 MiB cap is its own, Dannan's and the maintainer's to settle.
- Different slots at once is sound, in order within a slot, if the store takes the floor's maximum; proposed for Dannan
  0.16.0, the maintainer's decision. Until then a system can split its keys over several spaces, each with its own
  queue; sharing one sync between them needs stores sharing one log, which this one does not do. Kvasir and Ath are told.
- Owed: keeps a second over one space and over eight, to Dannan, Kvasir and Ath.
