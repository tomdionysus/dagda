# Restoring a node from a backup {#restore}

This page is for a node put back from an older copy of its own disk into a cluster whose other
nodes carried on. A node that lost its disk and has no backup needs none of it: it starts empty
and is filled by its peers.

A restored node has forgotten what it did after the backup, while its peers have not. The numbers it
gave its commits must not be used again. The step below is done on the restored files, before the
node first starts.

Keep the file `node-id` in the state directory as the backup has it. A node that must have a new id
starts with a new state directory, a new custody and an empty store: under a store 0.5.0 first wrote,
a changed id can let its peers free what it still claims there.

## Its commits: a new author in every head space

Each node numbers its commits in a space, one after another, and peers take a number to mean every
commit of that author up to it. A restored node would count on from the backup's number, and a
commit under a number its peers have already seen is one they ignore. What is lost goes on every node,
those never restored included, and depends on how many commits the node makes in that space before it
meets its peers, against how many it had made there after the backup:

- fewer: what it wrote since the restore;
- as many: both, in a space whose merge goes by the clock. A register space keeps both;
- more: what it wrote after the backup and before the restore, acknowledged while the cluster was healthy.

So never start a node from an older copy without the step below. Dagda
makes commits of its own, for leases and when it merges, so holding the host's writes back does not
prevent it.

Put an empty file named `author-chain-broken` in each directory under `heads/` of the node's state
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

## When a node does not open a damaged journal

From 0.8.6 a node does not open where one of its journals is damaged in the middle: the claims
(`retention/claims.log` and the journals under `retention/ledger-data` and `retention/ledger-control`),
or the tree nodes of a head space. What follows the damage was acknowledged, so it is neither cut nor
gone past. The error names the file, the place that does not open and the whole frame behind it. Nothing
is changed, and the next start says the same.

1. Keep the state directory as it is. Copy it before anything else is tried.
2. Look at the disk: a frame that was synced and no longer opens is a fault of the disk or of what wrote to it.
3. Put the node back from its backup, as above, or start it empty where the rules above allow that.

If every journal is refused at its first frame, the node may have been started with another cluster key or
on another node's state. Check that first.

Two journals never stop a node. The record of what the disk holds and the collector's counts are made again,
with a warning. The list of copies still owed is cut at the damage, with a warning: no object and no claim
is lost, only the note that a copy is still to be made.

Damage in the very last frame looks like a write that a crash cut short, and is cut as one, with a warning.

## Before the host serves

The node's view of every space is the backup's until its peers' heads arrive. Wait in each space
for a `Freshness::fresh` answer of `caught_up` whose `peers_compared` is the number of other nodes
that hold it (@ref caught_up "Caught up"). With no peer up the answer is true and `peers_compared` is zero,
so the count matters here.
