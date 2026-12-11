# A restored node loses acknowledged writes: the guard for 0.8.6

Sent 2026-12-11 07:13Z, **accepted about 11:20Z** (A, B, C, D and the state-directory mark; conditions in `ACTIVE.md`). No product code yet. Red on 0.8.5's code (2fbf7ce7) and on 0.7.0 (87eec176), two nodes and a tree space that merges by the clock: 3 commits lost and 1 since, the
acknowledged write is gone on both nodes; 1 and 1, both sides' writes are; with `author-chain-broken` nothing is lost, on either version. 0.8.2 (499f391f) is the same.
Twelve cases on 0.8.5's code (2e5e71a2): more since than lost, the writes between copy and restore go on both nodes, in register spaces too; as many, a register space keeps all. This goes to the coordinator before anything is built. The order and its conditions: `ACTIVE.md`, "Two findings".

## What goes wrong

A node numbers its commits per space: `author.meta` holds its author id and the last number reserved (heads/replica.cpp:399-441). A state directory put back
from an older copy brings both back, so the node gives new commits numbers it has used before. Two things then go wrong:

1. **Dagda drops a head.** Where history does not join two heads, `accepted_head_is_ancestor_locked` (912-936) decides by the clocks alone. The restored node
   is at 11 again and its peers hold 13 from it: its new head is "behind" and goes. If it has passed them, at 15, their head goes, and with it whatever only
   that head held: commits 11 to 13 of its earlier self. At equal numbers neither goes and the heads
   are merged: a merge that goes by the clock (Macha's, Ath's `merged/merge.cpp:136-149`) then loses both sides, run red; the
   register and lease merges keep what one head lacks; Ilmarinen's shard merge does too, but of one ref written on both sides
   one move goes unshown, its `seen` taking the dot used again for an older write.
2. **A number names two commits.** A host's own merge may take a covered number as proof that a change was seen (Ath removes a file by it).

## What cannot work

- **Writing the node's commits again under a new author once a peer's head shows the fault.** The author's numbers are inside the host's values, its codec is
  opaque to Dagda, and the function that made the mutation is gone after a restart. So the duplicate number has to be prevented, not repaired.
- **A new author at each start.** Safe, but the clock grows by one entry per start under a hard limit of 65,536: the fault we are removing.
- **Refusing commits until a peer is heard.** A node alone must be able to write.

## The guard

**A. The node sees by itself that its files are a copy, before its first commit.**
A small file beside `author.meta` holds its own inode number and birth time, sealed under the node-local key. It is written to a temporary file, named by what
that file's descriptor says, and renamed: neither value changes with the rename. It is never written again while the author stands. No tool sets a birth time,
so a copy by cp, tar or rsync disagrees with what it holds.
At the first reservation after an open, if the file is there and disagrees: a new author, as `author-chain-broken` does now, then the author record, then a new
file, in that order. A crash between costs one author more and nothing else. If it is not there (a store from before 0.8.6): write it, keep the author.

- Covers commits acknowledged before any peer's head is seen, and a number that has passed the old one: no number is used twice.
- Grows the clock by one entry for each copy that is put back and written to, the same as the step by hand.
- A false alarm (a state directory moved to another disk) costs one author and loses nothing.
- **Does not see:** a snapshot of the whole file system or virtual machine put back, since inode and birth time come back with it; a backup taken before the
  file existed; a file system that gives no birth time (the inode alone may be given out again, so there the node says at open that it cannot tell).

**B. For what A does not see: a peer's head shows this node's author above what it ever reserved.** Nobody else writes under that id, so this is proof. The
node takes a new author at once and tells the host. It comes late: commits made before it bear used numbers. If the node has already passed the old number, B
sees nothing. The step by hand stays in `restore.md` for these cases.

**C. Dagda stops dropping heads on a clock alone where history can answer.** The clocks stand in for history that was cut. So they may decide only if the walk
back from the later head met a cut (an entry whose parent is not held) at or above the earlier head's generation. If the walk was whole down to that generation
and did not meet the head, the head is not an ancestor, whatever the clocks say, and the two are merged. This keeps the register spaces' writes also where A
does not see the copy, unless history was cut in between. It does not help a host that judges by number in its own merge.

C is weaker than it looks: a head fetched from a peer brings its history only down to the nearest whole body (`import_history_from_peer`,
heads/exchange.cpp:488-501), so a gap there is ordinary and not a sign of age. Over a gap the clocks still decide. To let history answer more often the
node would fetch the missing links before it drops a head of its own; what that costs on a long history has to be measured before it is proposed.

A is the cure for what a restore does in practice, C limits the rest, B tells the operator. The author design that follows DurableStore covers what is left.

## What the coordinator asked

- **Commits before any peer's head:** A. **The new number past the old one:** A; for a copy A does not see, C keeps both heads where history is whole.
- **Evidence of a majority commit when the peer drops the head:** `accept_commit` returns true for a head it takes as an ancestor (1746-1754, 1797), so the peer
  confirms what it has just dropped. With A there is no such commit; with C only over cut history. To settle: whether a confirming answer should say "covered".
- **The sign to the host:** a durable mark per space, when it was made, the old author and the new, and how it was found (the copy, or a peer's head); read by a
  call and shown in status and in one warning line. It stays until the host or the operator clears it. Meaning when found by A: no commit of this node is in
  doubt. Found by B: commits made since the restore and before the mark bear numbers used before, and a host that judges by number may lose them.
- **Added after Macha's questions (07:19Z; not yet with the coordinator):**
  - *What the host reads* is one of four answers, never a bare "not restored": restored (the mark); the files are this node's own, no peer compared; the same, with peers compared
    (how many); cannot tell (no birth time, or the first open on 0.8.6). Even the third is no proof for a snapshot of the whole disk whose numbers have already passed the old ones.
  - *The mark is on the disk first*, then the author record, then the file that names itself. A crash before the last finds the copy again; after B a new author would hide the proof,
    so there too the mark goes first. Each mark has an id and the host clears by id, so a second restore before the first is cleared is not lost.
  - *A node with no spaces* (Macha: heads off) has no `author.meta` and so no mark per space. It needs the check once for the node's own state directory, with the same answer for the node.
    Proposal: one file at the top of the state directory beside those of the spaces. It speaks for Dagda's directory only: a host that keeps its files elsewhere and restores those alone is not seen.
    Macha (07:23Z, by reading): heads off in 0.98.0 and no step planned that turns them on, so this is the mark it would read. It shares the state directory with Dagda; its journal and
    spool may be elsewhere, which is its own to detect. It needs "no peer compared yet" and "cannot tell" kept apart from "restored", and will handle a mark that comes late (B). It
    builds nothing until the coordinator accepts the design.
- **The earliest moment:** A at the open of the space, before the host can commit; the check belongs there and not at the first reservation, so that the host
  can ask at start. B when the first peer's head arrives. "Have my peers' heads been seen?" is `caught_up` with `peers_compared` above 0; a lone node gets a
  true answer with 0. Dagda refuses no commit meanwhile.
- **The host's values:** Dagda writes no commit again, so they stay byte for byte as they were, wrong inode numbers included. The host's own counters are its
  own to mend, with the sign as its cue.

## To check before it goes out

- **Both further harms are red on 0.8.5's code** (f3815f00, build node B, arm64, Clang Release, 2026-12-11 07:10Z, 2 cases of 2 failed, each at its own assertion):
  `HeadsReconcile.ARestoredNodesMajorityCommitIsHeldByThePeerThatMadeIt` (the commit is answered as held by two, the peer has dropped it, and in the end it is on neither
  node) and `NodeMaintenance.ARestoredPeersClaimOutlivesTheWaitForItsHead` (the peer's collector releases the claim and then removes the DATA object before the head comes).
- **Cases for C, run on 0.8.5's code** (3b15de3c, the same run; 2 red of 4 with the lease's, as expected): `HeadsReplica.AHeadThatWholeHistoryDoesNotJoinIsNoAncestorWhateverItsClockSays`, red, in both orders, and
  `WhereHistoryIsCutAboveTheEarlierHeadTheClocksDecide`, green, which must stay so. Those for A and B need the new calls and are written with the code.
- A cut is an entry with a parent id the index does not hold (replica.cpp:1312-1334 passes over it in silence). A merge parent has no generation of its own in
  the entry, so only an entry at or below the earlier head's generation ends the question.
- **Settled, the walk's cost:** C adds none. The clocks are asked only after `history_is_ancestor_locked` has answered false (913), and it answers false only once it
  has visited everything behind the later head. C has that same walk also say whether it met a cut.
- **Birth time, tried on a Pi (kernel 6.18, 2026-12-11):** ext4, tmpfs, a container's own layer (overlayfs) and a host directory mounted in a container all give one; a
  `cp -p` gets a new inode and a new birth time, a rename keeps both, and a second container on the same volume reads the same values. xfs and btrfs are not tried
  (no mkfs on the Pis); where a file system gives none the node says so at open.
- **Where the call lives:** Dannan's `storage::FileSystem` (file_system.h:165-188) has no such reading, and 0.8.6 stays on Dannan 0.14.x. Only Dagda needs it, so it is
  a function handed to the replica, `(path) -> optional<{inode, birth}>`, wired at the root to `statx`, with a fake in the tests. Offer it to Dannan for its port at 0.9.0.
- **Settled, the other writers of a state directory:** a joiner has no author record until its first commit, which makes both files. A seed recovery leaves
  `author-chain-broken` (replica.cpp:243-244), so the next commit takes a new author and a new file already. `dagda-migrate` reads v18, which has no such file, and writes
  the record anew: the file is missing at the first open, so it is made there. One case each in the tests.
- **Settled, `ExternalIdentity`:** the host's own sequence goes back with the backup too, and its next commit is answered `covered` (space.cpp:417-421) though it is new:
  nothing is written. The origin and the number are the host's, so Dagda cannot tell a repeat from a retry; a new author does not help. The sign is the host's cue to
  take its sequence past what the head's clock holds for its origin, or a new origin. To be said at `ExternalIdentity` (space.h:48-54) and in restore.md. Macha has the same rule in its own catalogue: told 2026-12-11, 07:15Z,
  with the question whether its start can read this node's old head only (its fuse_frontend.cpp:5116 raises the number past the clock of the view read at start). Macha: yes, it can (wait_for_initial_namespace takes the
    first valid local record and asks no peer; one operation alone is retired by the same check too). Its design is its own; first in its release after 0.98.0.
- **Other numbers used twice after a restore, by reading:**
  - *Claims.* A claim bears its commit's number. A peer whose clock already covers (author, 11) and has not yet seen the restored node's new head finds the new object
    claimed at 11 and named by nothing: the collector may release the claim, and after the grace sweep the copy, before the head arrives. A new author (A) ends it, as
    no clock covers it. **C alone does not.** A case: the claim reaches the peer, the collector runs there, then the head arrives.
  - *Leases.* A lease's fence is an epoch and a holder. The restored node reads its old table, and one it once held says "held here" (`keeper.cpp:51, 95`) until a
    peer's head is merged, though another node has taken it since. No author rule mends that: it is an old view, as for any node cut off, but here the node does not know.
    The sign to the host is the mend (a host that fences by lease waits for its peers' heads after it). What the confirming peers answer to such a commit is the point
    above: a covered commit must not count as held.
  - *A free lease whose epoch has been given out since the backup: RED* (3b15de3c, build node B, Clang Release, 07:12Z; `LeaseHeads.ARestoredNodeTakesNoLeaseAtAnEpochGivenOutSince`). Both nodes
    are told they hold it at epoch 3, also where the claim's commit number was never used before, so A, B and C do not mend it, and a node that was only stopped or cut off
    meanwhile can do the same. It needs the peer's heads to be unreadable while its answers to commits arrive. The join means to bring the record up to date first, but
    `Space::converged()` answers the node's own view when it cannot read a peer (space.cpp:169-175) and the join goes on (`head_records.cpp:98-108`).
    **The mend to propose:** a claim is made only on a view compared with a majority of the active nodes, this one included, which is what a claim is confirmed by: any two
    majorities share a node, so a claim confirmed before is seen. Where they cannot be compared, `acquire` fails, says so, and changes nothing; the caller tries again.
    A node alone is its own majority and goes on as now. `caught_up` already does this comparison (heads/caught_up.cpp).
  - *Owed copies.* A debt bears its commit's number and is keyed by it (owed_copies.h:110, 123). One paid since the backup comes back and is paid again: a claim at an
    old number, which the collector there releases as soon as nothing names the object. That costs a message and loses nothing. One taken on since the backup is
    forgotten, as is the commit it belonged to on this node; the peers that hold the commit made their own claims. No number is given out from this file.
- **What a confirming peer answers, by reading.** `accept_commit` returns true whether it took the head or dropped it as an ancestor (replica.cpp:1746-1797), and that yes counts
  towards a majority (`Exchange::confirm`). Where history joins the two heads the yes is true: the peer's head holds the commit's effect. Where only the clocks said so it
  may be false, and a commit of a restored node is then reported as held by a majority that has thrown it away. **So with C:** an ancestor by history answers yes as now; one
  that the clocks alone decided, at a cut, answers no to an offer that asks for a majority. A true one refused so costs the writer a `CommitNotReplicated` for a commit
  that stands, which that error already means. A case: majority space, restored node, peers with cut history; the commit must not be answered as held.
- The older `HeadsReplica.ANodeRestoredFromABackupRepeatsNoNumberOnceItsChainIsMarkedBroken` expects the repeated number without the mark. It changes with A.

## Asked by Ath (2026-12-11), for the design

- B's late mark, raised when a peer's head shows this node's author, also as an event the host subscribes to, posted to its executor (as `Space::watch` is), not only by the call.
- The four answers as a versioned enum, so that a fifth is refused and not misread.
- A commit dropped by its clocks alone never counts towards a majority (already C's rule; Ath's fsync rests on it).
- Ath numbers safely without the sign (its decision 50) and does not use `ExternalIdentity`.

**C, the peer's answer (by reading).** `accept_commit` answers no when the clocks alone put the offered head behind one held; the frame stays a yes or no. The repair round then counts that peer as not holding
the head (`Exchange::repair_round`) and reads the peer's head at its next round, where it finds its own behind that one or merges the two, so the no does not last.

## The shape of A and B (decided 2026-12-11, written on `feature/restore-guard`)

- **One component, `heads/own_files.{h,cpp}`,** used by each space's replica directory and by the node's own state directory. Handed in: `(path) -> optional<{inode, birth}>`, `statx` at the root.
- **`own.meta`,** sealed under the node-local key with its own magic: inode, birth time, and the wall time it was made. Made at the open of every replica, by a temporary file whose identity is read before it is
  written and renamed. Not written again while the author stands.
- **`restored.meta`,** the marks: id, when, found by copy or by peer, the old author, the new one, and the identity held by the file that was found to be a copy. **The new author is chosen in the mark,** so
  a crash after it loses nothing. As built, a stop after the mark and before `own.meta` is written again is found at the next open as a second copy: a second mark and one more author, no commit lost. Cleared by id; bounded at 64, the oldest dropped with a warning.
- **At the open:** no birth time, cannot tell; no file, write it and keep the author (a space just made is this node's own, a store from before 0.8.6 cannot tell for this run); a file that disagrees, the mark, the
  author record, the file, in that order. No author record: only the mark. An author record that cannot be read is left for the first mutation to report.
- **B in `Replica::accept_commit`,** under its lock: a head whose clock shows this node's author above what it ever reserved makes the mark and the new author at once and posts the event.
- **`Space::commit_path`:** a commit keeps its number over its attempts, so one in flight when B finds the copy must not be answered `covered` by a clock that holds another commit at that number. Where its author has been
  left, it is covered only if its own proposal stands in the head's history; otherwise it takes a new number. A commit of this node let go by the clocks alone is tried again, not acknowledged.
- **For the host:** four answers kept apart in a versioned enum, per space and one for the state directory, with the marks, the count of peers compared, a status key, a warning line, and a watch on the caller's executor.

### B worked out (2026-12-11, by reading; nothing written)

- **`accept_commit`:** with the held head materialised and past its two refusals, a held clock that shows the recorded author above `reserved` makes the mark and rotates. No false alarm is possible: `reserved` is persisted before
  each commit. An equal number is not seen, a documented limit.
- **`reserve_mutation_dot`:** a number observed above `reserved` is the same proof. It also covers the merge path, which reserves only to claim under. `HeadsReplica.AnAuthorSequenceNeverRegresses` reserves above its record and meets this:
  first choice, act only where an identity reader is handed in.
- **An own commit has its own entry point** (`accept_own_commit`: accepted, refused, author left). Author left, nothing taken: the dot's author is no longer the current one, or the commit would be let go by the clocks alone.
- **`commit_path` keeps a flag `stands`,** set as soon as the replica took one of this mutation's proposals. A retry whose number the clock covers: `stands` and the same author, covered as today; `stands` and the author left,
  covered unless history still holds the proposal and it is no ancestor of the head; not `stands`, the number is another commit's, which is proof: leave the author, take a new number. Such an attempt is not counted against the retries.
- **`MutationContext::dot`** says "the same on every attempt": no longer so where the node finds itself restored. Ath and Lir are told.
- **The event** queues its marks in order under the watch lock. A host registers first and reads the answer after. The state directory has no author, so it has the call only.
- **The public calls, written (2026-12-11, 543b32f3, not built or run), contract version 9.** `Context::Heads::restored(space)`, `watch_restored`, `unwatch_restored`, `clear_restored`; `Context::state_restored()`, `clear_state_restored`. `RestoreAnswer`:
  `cannot_tell` 0, `restored` 1, `own_unchecked` 2 (no peer compared), `own_checked` 3. Any mark not cleared is `restored`, whatever the files say; marks that cannot be read are `cannot_tell`; a copy whose marks are cleared is its own again
  only if `own.meta` was written anew. The watch is told as soon as the mark is on the disk, before the author turns, so a disk that refuses the new author still tells the host. Peers compared: those whose every head
  `Exchange::settle_heads` took since the open. Status: `dagda.restored.marks`, `dagda.heads.<space>.restored_marks`, `dagda.heads.<space>.restore_peers_compared`.
- **Cases first:** no birth time and a peer's head past `reserved` gives a mark by peer and a new author before the next commit; a commit in flight then is not answered covered by the other's number; two commits at one number both
  survive; an own commit let go by the clocks is made again under the new author; the event reaches its executor; the mark outlives a restart.

## D worked out (2026-12-11, 14:32Z, by reading; written as 2fa4a158 and the two commits after it, not built or run)

- **Where.** `HeadLeaseRecords::commit_join` (lease/head_records.cpp:89-146) calls `space.converged()` first, which answers this node's own head when no peer could be read (space.cpp:163-179), and goes on.
  For a claim (`proposed.holder` set) it asks instead for a view compared with a majority. A release is not held back: its faults have their own mend (the lease design note).
- **The call.** `Space::converged_by_majority()` gives the view and two numbers, the nodes whose heads it covers (this one included) and the active nodes; a new `SpaceServices` function, wired in `spaces.cpp` beside `confirm`,
  to `Exchange::read_by_majority()`. With no exchange, or a node-local space, it is 1 of 1.
- **What counts as compared.** A node whose answer to `get_heads` was a heads reply since the call, and whose every head is, after the fold of `read_group`, the selected head or behind it *by history*
  (`Replica::history_is_ancestor`); never by the clocks alone. A peer that did not answer, that answered that the space is not open (it may have restarted and not opened it yet), whose head was set aside or could not be
  imported, does not count. The majority is of all active nodes, the count `Exchange::confirm` uses, so the two majorities share a node.
- **No second survey.** `read_group` already asks every peer; `discover_accepted_heads` says who answered with heads, and `read_group` hands its survey back through an optional argument. A first read (`generation <= 1`) goes
  through `discover_or_form` before it.
- **Cost.** None in the good case beyond reading past the cached view: one survey for each claim. A peer cut off but still active costs `survey_call` (2.5 s) once, inside the caller's deadline.
- **What the caller sees, for the coordinator before the merge.** `Acquisition::Outcome::failed`, as when a claim misses its majority today, with `why` ending "not written: the lease's record was compared with N of M active
  nodes, and a claim needs K". Nothing is written and the epoch is not used up. It comes from `acquire` and `take_over` only, when fewer than a majority of the active nodes answer with heads this node could take in: the minority
  side of a split until `dead_after`, a peer starting, a peer whose history cannot be had. The caller tries again, as after any `failed`. `held`, `held_elsewhere` and `waiting` are unchanged, and so is the contract.
- **What it does not cover.** A peer in the majority that was itself put back from an older copy answers with its old head and counts: a claim confirmed by that peer alone besides its holder is then not seen. Its own mark (A)
  tells its host; no count can. And two nodes that each see themselves alone after `dead_after` are each a majority of one, as decided 2026-12-10.
- **Cases.** `LeaseHeads.ARestoredNodeTakesNoLeaseAtAnEpochGivenOutSince` (red on 0.8.5's code; its `again` must be `failed`, and taken at the next epoch once the peer answers). New: a peer that answers that the space is
  not open does not count; a node alone still takes; the read reports 2 of 3 with one peer cut off, and 1 of 3 with two.

**Since the coordinator's three points (14:45Z), as the code now is:**

- **A head that moves during the read:** a peer is judged by the head it answered with, which is imported and in the history of the head read; its newer commit is as any made after the read, and is merged. No loop that reads again.
- **It ends at a majority.** The other calls are given up without a warning and without setting a peer aside. The read settles again as each further answer comes while it is short, at most once a peer.
- **A read that falls short names each node left out and why,** after the count: `not <host> (<why>)`. The reasons: `not asked`, `no answer`, `refused: <status> <code>: <message>`, `answered without its heads`, `its heads cannot be read`,
  `its head could not be had here`.
