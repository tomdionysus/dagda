# Restoring a node from a backup {#restore}

This page is for a node put back from an older copy of its own disk into a cluster whose other
nodes carried on. A node that lost its disk and has no backup needs none of it: it starts empty
and is filled by its peers.

A restored node has forgotten what it did after the backup, while its peers have not. The numbers it
gave its commits must not be used again. The step below is done on the restored files, before the
node first starts.

## Its commits: a new author in every head space

Each node numbers its commits in a space, one after another, and peers take a number to mean every
commit of that author up to it. A restored node would count on from the backup's number, and a
commit under a number its peers have already seen is one they ignore. What it
wrote before the restore, acknowledged while the cluster was healthy, can be lost too, on nodes that
were never restored: a test shows it where the node has made as many commits since the restore as it
had made after the backup. So never start a node from an older copy without the step below. Dagda
makes commits of its own, for leases and when it merges, so holding the host's writes back does not
prevent it.

Put an empty file named `author-chain-broken` in each directory under `heads/` of the node's state
directory. At its first commit in that space the node takes a new author id and starts again from
one, and removes the file. Its earlier commits are still known as its own.

A test on the code of 0.7.0, 0.8.2 and 0.8.5 restores an older copy, shows the loss without the file and
none with it. It has two nodes and one space, and the step was tried where the node had made fewer
commits since the restore than after the backup. The step is not tried on other versions.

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

## Before the host serves

The node's view of every space is the backup's until its peers' heads arrive. Wait in each space
for a `Freshness::fresh` answer of `caught_up` whose `peers_compared` is the number of other nodes
that hold it (@ref caught_up "Caught up"). With no peer up the answer is true and `peers_compared` is zero,
so the count matters here.
