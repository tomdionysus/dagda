# Restoring a node from a backup {#restore}

This page is for a node put back from an older copy of its own disk into a cluster whose other
nodes carried on. A node that lost its disk and has no backup needs none of it: it starts empty
and is filled by its peers.

A restored node has forgotten what it did after the backup, while its peers have not. Two things
must not be repeated or denied: the numbers it gave its commits, and the votes it cast. Both steps
are done on the restored files, before the node first starts.

## Its commits: a new author in every head space

Each node numbers its commits in a space, one after another, and peers take a number to mean every
commit of that author up to it. A restored node would count on from the backup's number, and a
commit under a number its peers have already seen is one they ignore. Dagda makes commits of its
own, for leases and when it merges, so holding the host's writes back does not prevent it.

Put an empty file named `author-chain-broken` in each directory under `heads/` of the node's state
directory. At its first commit in that space the node takes a new author id and starts again from
one, and removes the file. Its earlier commits are still known as its own.

## Its votes: the agreement store is not restored

Remove each directory a `dagda::agree::DurableStore` was made on, and leave
`DurableStoreOptions::fresh` false. The store then does not vote until
`Agreement::recover()` has caught it up from the other replicas (@ref agreement "Agreement kept on disk").
A restored copy must not be used: it opens as a sound store, and votes having forgotten promises.

## Before the host serves

The node's view of every space is the backup's until its peers' heads arrive. Wait in each space
for a `Freshness::fresh` answer of `caught_up` whose `peers_compared` is the number of other nodes
that hold it (@ref caught_up "Caught up"). With no peer up the answer is true and `peers_compared` is zero,
so the count matters here.
