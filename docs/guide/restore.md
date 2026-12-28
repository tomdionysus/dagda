# Restoring a node from a backup {#restore}

This page is for a node put back from an older copy of its own disk into a cluster whose other
nodes carried on. A node that lost its disk and has no backup needs none of it: it starts empty
and is filled by its peers.

A restored node has forgotten what it did after the backup, while its peers have not. The numbers it
gave its commits must not be used again. From 0.9.0 a node sees to that itself where its files show that
they were copied back. Where they cannot show it, the step by hand below is done on the restored files,
before the node first starts.

Keep the file `node-id` in the state directory as the backup has it. A node that must have a new id
starts with a new state directory, a new custody and an empty store: under a store 0.5.0 first wrote,
a changed id can let its peers free what it still claims there.

## Whether this node was restored

Dagda looks at its own files at every start, and at what its peers' heads say of it. A host asks with
`heads().restored(space)` for a space and `state_restored()` for the state directory, and gets one of
four answers (`dagda::RestoreAnswer`), which are not to be run together:

| Answer | What is known |
|---|---|
| `restored` | The files are an older copy put back. `marks` says when it was found, how, and by which author the node writes since. |
| `cannot_tell` | Nothing. The file system keeps no birth time, this is the files' first run on 0.9.0, or the record of restores cannot be read. |
| `own_unchecked` | The files are the node's own by their birth times. No peer was compared since the open. |
| `own_checked` | The same, and `peers_compared` peers' heads say nothing else. |

The files tell a copy made by `cp`, `tar` or `rsync`, before the node writes or meets a peer. They do not
tell a file system snapshot or a whole machine put back, whose birth times come back with it, nor a backup
from before 0.9.0. Those only a peer can show, and only where it knows a number of this node's past the last
one the restored files had set aside. So `own_unchecked` can turn into `restored` later: register with
`watch_restored` first, then ask.

The node's record of which authors are proved to be which space's own
(@ref registers_trust "Whose word a claim is judged on") goes the same way. In a directory known to be a copy it is
dropped and proved again. After a snapshot or a whole machine put back, on a file system with no birth time, or in a
backup from before 0.9.0, the old record is believed until something read later contradicts it.

A mark stands over restarts until the host clears it by its id, with `clear_restored` or
`clear_state_restored`. Status shows the count as `dagda.restored.marks` and
`dagda.heads.<space>.restored_marks`, and each restore found is a warning in the log.

## Its commits: a new author in every head space

Each node numbers its commits in a space, one after another, and peers take a number to mean every
commit of that author up to it. A restored node would count on from the backup's number, and a
commit under a number its peers have already seen is one they ignore. What is lost goes on every node,
those never restored included, and depends on how many commits the node makes in that space before it
meets its peers, against how many it had made there after the backup:

- fewer: what it wrote since the restore;
- as many: both, in a space whose merge goes by the clock. A register space keeps both;
- more: what it wrote after the backup and before the restore, acknowledged while the cluster was healthy.

From 0.9.0 a node whose files show the copy takes a new author in each space as it opens it, before it
writes anything, and nothing is to be done by hand. Do the step by hand for a snapshot or a whole machine put
back, for a backup from before 0.9.0, for a file system that keeps no birth time, and when not sure: it does
no harm. Without it such a node goes on under its old numbers until a peer's head shows them used, and what
it wrote before that can be lost as above. Dagda makes commits of its own, for leases and when it merges, so
holding the host's writes back does not prevent it.

This is a limit of 0.9.0, stated and not closed: a file system snapshot, a virtual machine snapshot or a disk
image put back is not told from the node's own files, and a commit such a node makes before it hears its
peers can be dropped by them as one they already have, with no warning on either side, though it finished
where it was made. In a `keep_both` register space the peers tell such a commit while they still keep
the history where the number was first used (about 256 commits of that space): a commit outside the
other head's links that raised a number the other head's clock already counts is a fork for certain, the
merge then keeps every register either side holds, for the owner to settle, and the restored node takes a
new author id. Past that history, and in every other space, the step below is the only guard. The next
layout for heads lets a peer tell such a commit from the one it holds under the same number.

Three more limits of that rule, until the next layout:

- A head's clock does not tell an author's own commit from a host write it took on another node's behalf, so a
  host's retry of one write, taken by two nodes while they are apart, is told as a fork too. Both registers are
  kept, carrying the same write: nothing is lost, and the owner settles them as any other.
- A commit older than where the other head's history was cut is passed over, and the walk goes on past it.
- A node that keeps less of that history than the rest may merge the two heads as 0.8.6 did, keeping only the
  later; when its merge then meets one that kept both, the register only the fork kept goes. That register is
  a commit the restored node made before it heard its peers, the same commit the paragraph above says can be
  dropped past the history, or one copy of a host retry, whose other copy stays. No other write is lost.

The step: put an empty file named `author-chain-broken` in each directory under `heads/` of the node's state
directory. At its first commit in that space the node takes a new author id and starts again from
one, and removes the file. Its earlier commits are still known as its own.

Tests with two nodes restore an older copy, and show each of these losses without the file and none with
it: on 0.8.5's code for the three counts, in a register space and in a space of the host's own; on 0.5.0,
0.7.0 and 0.8.2 for the first two counts, with the file for the first only, in a space of the host's own. Other versions
are not tried.

The host's own counters go back with the backup too: a number the host gives out per node, such as an inode
number, may already have been used by the node before it was restored, and a new author does not change that.
A host that keeps such counters gives out none until the node has caught up, as below.

## How old the state may be

Do not start a node on a state as old as the shortest tombstone window of its register spaces
(`heads::TombstonePolicy`, 30 days by default) or older. Count to the moment the node has caught up,
not to its start. By then its peers may have dropped the record of a removal while the old state still
holds the removed key. If the node also has commits its peers never saw, the two are merged and the key
comes back: a removed account or key, say. Such commits are ones made just before it stopped, while it
was cut off, or after its start and before it caught up, Dagda's own among them. Dagda does not check
the age, at the open or at a merge, so whoever restores must. A space that keeps its tombstones for
good (`TombstonePolicy::never`) has no such limit.

The same holds for a node that was switched off that long, and for nodes that kept running but were
cut off from each other that long: there either side can bring back what the other removed.

Such a node can be started empty instead, and its peers fill it, **only if** they are up, current and
between them hold everything it holds. Keep its old state until that is sure, and check first:

- **It is the only node, or every node was off that long.** Do not empty it: that loses the data. Start
  the nodes on the states they have. Nodes that stopped together have dropped no removal the others
  still lack; if one ran on much longer than the rest, that one is the current one.
- **It wrote while it was cut off.** Emptying it loses those writes. Copy them out through the host
  first and write them again afterwards.
- **It holds objects no inventory names.** Repair brings an empty node only DATA and CONTROL that a
  peer's `ReachabilityProvider` names, and the DATA its open register spaces name. Anything else, a host's own
  CONTROL objects among them, the host must put back itself.

## Its votes: the agreement store is not restored

A restored node must not deny a vote it cast after the backup either. Remove each directory a
`dagda::agree::DurableStore` was made on, and leave `DurableStoreOptions::fresh` false. The store then
does not vote until `Agreement::recover()` has caught it up from the other replicas
(@ref agreement "Agreement kept on disk"). A restored copy must not be used: it opens as a sound store,
and votes having forgotten promises. Remove the directory whole: a store that finds its record of founding
without its log counts as having lost state, and no act of founding opens it.

If every node lost its store at once there is nothing to catch up from, and `dagda.agree.<space>.state` says
`unfounded`: the space is founded again, empty (@ref agreement "Founding a space whose stores are all empty").

## Before the host serves

The node's view of every space is the backup's until its peers' heads arrive. Wait in each space
for a `Freshness::fresh` answer of `caught_up` whose `peers_compared` is the number of other nodes
that hold it (@ref caught_up "Caught up"). In a space without a majority the answer can be true with peers
that stopped in an orderly way left out, so the count matters here; `unheard` names them.

## A DATA folder that is not there {#missing-folder}

A configured DATA folder that does not exist, or a disk that leaves a running node, does not stop the
node. It never makes the folder: on a disk that failed to mount, that would put DATA on the filesystem
beneath. While the folder is away:

- the log has the error `storage backend offline <path>: <reason>`, once for each new reason;
- the readiness check `dagda.data` names the folder and the reason: `not_ready` with no disk online,
  `degraded` while another disk is;
- the status shows each configured disk, `<n>` counting from 0 in the order configured:
  `dagda.storage.disk.<n>.path`, `.state` (`online` or `offline`), `.why` and `.since_unix_ms`. The time
  is when this process first saw the disk in that state, so a restart starts it again;
- puts go to the disks that are online. With none, each put to this node is refused as
  `503 storage_unavailable`, and never as a full store (`507 storage_full`).

The node looks again by itself. When the folder appears, with its marker or new and empty, the disk comes
online with what it holds, with no restart.

## Replacing a DATA disk {#replace-disk}

A node records each DATA backend twice: a marker, `.macha.backend`, in the backend's root, and a copy
of it in the node's state, `<state>/backend-identities/<id>.id`, where `<id>` is the hex SHA-256 of
the backend's path exactly as configured, after `lexically_normal` (which drops `.` and `..` but keeps
a trailing `/`). A backend whose copy is in the state but whose marker is gone stays offline, logging
`storage backend offline <path>: known backend marker is absent`. That is deliberate: a disk that
failed to mount leaves an empty directory, and adopting it would put DATA on the root filesystem.

Until the replace command planned for 0.9.0, a new blank disk is adopted by hand:

1. Take the node out of service and stop it.
2. Check that the configured path is the new disk, mounted, empty, and not the root filesystem
   (`findmnt <path>` on Linux).
3. Remove that one file, `<state>/backend-identities/<id>.id`, and nothing else.
4. Start the node. It writes a new marker and copy, with a new token, and the backend comes online.

What the disk held comes back only as repair copies it, and repair makes again only what the
section above lists: the DATA a peer's `ReachabilityProvider` or an open register space names. The
old token's ledger, `<state>/ledger/data-<old token>`, is left behind; it is harmless.
