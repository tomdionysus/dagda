# Damage in the middle of a journal (0.8.6, accepted)

**State:** accepted by the coordinator for 0.8.6 (2026-12-11, about 11:42Z), second after the restore guard, with (a) for the owed
copies; "The mend" below is in 0.8.5. Made by reading `release/0.8.5`. Refuse only when the damage lies before something that was
synced. The trie's damaged node (`object_trie.cpp`, the replay in the constructor) comes under the same design.

**To settle in it:** an old frame of the same journal opens under the same key. Say why a block from before a truncation or a
checkpoint cannot come back after a power cut (the file system's ordering, or what is relied on), or tell such frames apart. The
reference counts are the row that can delete: their test comes first of all.

## Where each journal syncs (`dagda/ledger/sealed_journal.cpp`)

`append` is one frame and then `sync()`. `append_unsynced` leaves the sync to the caller. A failed sync throws.

| File | Written by | Unsynced frames at a crash |
|---|---|---|
| claims log, `retention/claims.log` | `append`, a frame at a time, under the store's lock (`retention.cpp`, `retain_batch`) | one, the last |
| a trie's `journal.log` | `append`, a frame at a time (`ObjectTrie::write`) | one, the last |
| node pack, `nodes.pack` | `append_unsynced` then `sync()` for each node (`NodePack::put`) | one, the last |
| owed copies, DATA, and CONTROL paid | `append` | one, the last |
| owed copies, CONTROL owed | `owe_control`: a frame for each debt, then one `sync()` | a whole batch |
| a trie's `nodes-*` | many `append_unsynced`, one `sync()`, and only then the root is published (`checkpoint`, `rewrite`) | any number, but nothing names them |
| a compaction's new file | one `sync()` before the rename | never seen under the journal's name |

So in the first four an append starts only after the one before it was synced, or after that one's write or sync failed and was reported. An open cuts a
tail before anything is appended after it. **A failed append cuts nothing**: that is a fault of its own, next.

## A write that failed, and the ones after it (found 2026-12-11, by reading; tests on `feature/journal-full-disk`)

`SealedJournal::append_unsynced` (`sealed_journal.cpp:228-235`) writes to the end of the file. When the disk fills part of the way through a frame the
call throws, the part written stays, and `_bytes` does not count it. Once there is room again the next frame goes behind the part, is synced and is
acknowledged. What that does:

| File | After the failure, still running | At the next open |
|---|---|---|
| claims log | nothing to see: the tries hold the claims | every claim and release since is cut off with a warning, so objects that are claimed can be collected. A checkpoint (8,192 changed claims or 4 MiB of log) ends it |
| owed copies | nothing to see | every debt since is cut off |
| node pack, `nodes.pack` | every node put since reads from a wrong offset: the read fails | refused, or cut |
| a trie's `nodes-*` (a checkpoint that failed) | the next checkpoint publishes a root at a wrong offset and empties the trie's journal, then fails: the claims of that class cannot be read | the trie cannot be opened |
| heads, `history.log` (`heads/replica.cpp:670-704`) | entries since are read from a wrong offset, so a commit out of the cache cannot be read | nothing lost: `load_history` looks for the next frame that opens (`next_frame_from`, 733-772) and goes on from it |

A failed `fsync` followed by a good one is the same fault after a power cut: the kernel may have dropped the pages of the failed one, so a hole stands
before frames that were acknowledged. The code is the same in 0.5.0 and 0.7.0. The extent store is right already (`local_store.cpp:508` cuts back to the last boundary).

**Run, not only read** (build node E, GCC Release, 0.8.5's code 6d13f0a6 with the tests at 26938dca, 2026-12-11): five of the six tests are red as the table says: the
claims log (the later claim is gone after a restart), the owed copies, the node pack (unreadable at once, and refused at the next open), a trie's checkpoint
(the next one throws) and the journal itself (one byte, 10 and 35 left behind). `history.log` is green: nothing is lost there. The disk is a file size limit, so the
error is EFBIG, not ENOSPC; a failed sync is by reading only. The first run of the claims test was void: it looked for the log beside its directory.

**No step by hand ends it.** The claims log is written anew only by volume: 4,096 frames or 64 MiB when the node is idle (`node.cpp:1008`), or 8,192
changed claims or 4 MiB at the next claim or release. Nothing does it at a stop, and a restart is what loses the claims. Keeping the state disk from
filling is the only advice there is until the mend.

**The mend (ruled into 0.8.5, 2026-12-11), as it is written on `feature/journal-full-disk`.**

- `SealedJournal` keeps `_durable` and `_durable_frames`, what its last good sync covered. A write or sync that fails puts `_bytes` and `_frames` back to them, marks the file, and tries the cut at once (`ftruncate`, then `fsync`). While
  the mark stands `append_unsynced` makes the cut first, and throws, naming the disk, if it cannot. No restart is needed: the next append after there is room makes it.
- Every frame since the last good sync goes, so a `sync()` after a failure throws until another append has begun: nobody is told "done" for a frame that was cut. Every owner holds its own lock from its first unsynced append to its sync
  (`NodePack::put`, `OwedCopies::owe_control`, `ObjectTrie::checkpoint` and `rewrite`), so no other caller's frame can stand among them.
- The cut never makes a file longer: one that is shorter than what was synced is refused.
- A `reset()` that fails may have taken effect or not. It is done again before the next append; its caller has always checkpointed what it held.
- The sync is a function handed in beside the read (`JournalSync`, the device by default), for the failed-sync test. Its fake keeps byte ranges: a failed sync loses what was written since the last good one unless it is cut off or written again.
- `OwedCopies::owe_control` counts its frames and sets `_control_frames` only after the sync. The others change memory only after the append (read: retention, owed copies, pack, trie `write` then `install`).
- A trie's checkpoint whose root cannot be published leaves the new nodes named in memory and the journal whole, so nothing is lost and the next one publishes them.
- `history.log`: `Replica::write_history_frame` does the same with `_history_bytes`, which its four callers move only after it returns.
- **Why no nonce is used twice:** `seal_frame` calls `aes_gcm_seal`, which draws a random nonce for every frame, so a frame written after a cut never takes over the one that was cut (check the line in Dannan 0.14.1).
- Seen, not mended here: `NodePack::compact` leaves no journal if its rename or directory sync fails (the next call crashes; nothing is lost), and `OwedCopies::compact` goes on after a failed directory sync. To the coordinator for 0.8.6.

## The rule

Today `replay` cuts at the first frame that fails, whatever the failure. Three kinds of failure, told apart:

1. **The frame opens under its key and cannot be applied.** It is no tear, since its tag covers it whole: refuse. The claims log and the owed
   copies do this now (`Refused`); the trie's journal does not, where a `DecodeError` (another version, an impossible count) is cut as a tear.
2. **What `apply` reads beside the journal fails: a trie's node that does not open or does not match its hash.** The root was published after
   its nodes were synced, so a node a root names is never a tear: refuse, naming the nodes file and its offset.
3. **The frame itself does not open, or its length is impossible.** It is a tear if it is the last thing written. If a whole frame that opens
   under the key stands anywhere after it, something was written later, so the damaged one had been synced: refuse, naming both offsets.

For 3 the later frame is looked for at every byte after the damage, since a damaged length says nothing about where the next frame starts. A
length that fits and a tag that verifies are both needed, so zeros or old blocks left by a power cut are never taken for one. The cost falls
only on an open that would cut, and the claims log and the trie's journal are bounded by their checkpoints. To measure: the worst case, a log at its
bound damaged at its first frame.

**What a failed write left (the next section) is the exception to 3.** There the damage was never acknowledged and the frames after it were. It shows:
a frame cut short is followed by a whole one that begins before the end its own length names; a frame damaged in place is followed by one that begins
exactly there. So where the next whole frame begins inside the torn one, the torn one is left out, the later frames are applied, and the warning says
so. That gives back what today's open would cut from a store that filled its disk under an older version.
`Replica::load_history` already goes on this way, and its `next_frame_from` is the search to share.

**Owed copies need their own answer**, since a batch of CONTROL debts shares one sync: a later frame of the same batch can be on the disk while an
earlier one is not, which is an ordinary crash. Options:
- (a) keep the cut there, and say in the warning that debts may have been dropped. A lost debt loses no claim and no object, only the record that a copy
  is still to be made. **Recommended**, once repair covers what nothing names (the other work of 0.8.6).
- (b) a batch in one frame, under a new operation. One frame a sync everywhere, but 0.8.5 could then not open a store that still owes.

## What it cannot show

Damage in the very last frame looks like a tear, and is cut as one: the warning is all there is. A journal damaged where every later frame is damaged
too is the same.

## Which tries may be made again (by reading, 2026-12-11)

| Trie | What it is | Damage found at open |
|---|---|---|
| `retention/ledger-data`, `ledger-control` (`retention.cpp:322-323`) | the node's claims: authority, held nowhere else | refuse |
| `ledger/data-*`, `ledger/control` (`held_ledger.cpp`, made in `local_store.cpp:149`) | what the disk holds: made again from the disk by `seed` | drop the `seeded` marker and the trie, seed again, warn |
| `ledger/referenced` (`reference_counts.cpp:77-104`, made at `node.cpp:430`) | counts under a tree root; `reset` makes them whole from a walk | take the state for not clean, so the next census resets it, and warn |

**The last row is the one that can delete.** Today a frame cut from the counts' journal while its `state` file says clean leaves counts that are too
low under a root they do not belong to, and what is counted zero is let go. So damage there must never be cut in silence.

A damaged `root` file throws in the constructor for all of them, so today an index that could be made again keeps the node from starting.

## What the exception cannot tell apart

- **A damaged length that claims too much** also puts the next whole frame inside the claimed end. Two checks come first. A length past the journal's
  own limit was never written by an append, so it is damage: refuse. And the frame is tried once more with the length the gap gives it: if it opens,
  only its length was damaged, and it is applied. What is left is a length and something else of one frame damaged together: it is left out with the
  warning, where refusing would be right. Rare, and no worse than today, which cuts everything from there on.
- **Two failed appends one after the other** leave two parts. Together they may be longer than the first one claims, and then the open refuses. It errs
  to the safe side: nothing is cut, and the operator is told.

## Settled in the code

- The replay, `rekey` (294-336) and `read_only` (338-381) each have the loop. They become one walk that only reads and says how it ended: whole, torn
  from here, refused at this offset. Replay cuts only for "torn", `rekey` writes nothing for "refused". The upgrade check needs the same walk.
- `NodePack` (`heads/node_pack.cpp:65-68`) refuses any whole frame that does not open, the last included, so an ordinary crash whose last frame has its
  length and not its data keeps the node from starting. It takes the same rule: last and alone is a tear, but only after a frame that opened. Where
  none opens the key may be the wrong one, and that is refused as now.
- What an operator does about a refusal: keep the directory, restore the node from its backup, as 0.8.5's notes say for the claims log.

## As built (`feature/journal-damage`, not yet run)

Three things are wider than what was accepted:
- **A first frame that does not open, has its whole length and is not the last is refused**, as perhaps another key's. By reading, a claims log with frames and
  no checkpoint, opened under another key, was cut to nothing. Not for the owed copies: there an ordinary crash can leave the first of a batch unwritten.
- **The node pack refuses a frame whose length alone is damaged**, where the others read it: it reads nodes back by offset, and the length on disk still stands.
- **A trie that can be made again does so only where its journal is refused.** A damaged `root` file or saved node still keeps the node from starting. Not
  lost, and to be looked at with the upgrade check.

**What it asks of the file system:** that a file which grew never shows blocks of a deleted or cut one. An old frame under the same key behind a tear would
otherwise open and be taken for a later one. Every cut is synced before anything is appended, and a reset is a new file renamed into place. ext4 in its
default mode, xfs, btrfs and apfs keep this; ext4 with `data=writeback` does not.

## Tests first

Each on the claims log, the trie's journal and the node pack; red where today's code cuts.
- A flipped byte in the first, a middle and the last but one frame's ciphertext, tag, nonce and length: refused, the file the same byte for byte.
- The same in the last frame, a file cut at every byte of the last frame, and the last frame's blocks read as zeros at full length: opens, every
  earlier claim there.
- A batch of CONTROL debts with a middle frame zeroed: opens.
- A node that the trie's root names, damaged: refused, and the journal not cut.
- A trie's journal frame of another version: refused.
- A whole frame after a part of one, as a full disk leaves it: opens, every later claim there, with the warning (red: today's open cuts them).
- A damaged length, too long within the limit and past it: the first is applied, the second refused.
- A held ledger and the reference counts, damaged: the node starts, the first seeded again, the second counted again before anything is let go.
