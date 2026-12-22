# Agreement kept on disk {#agreement}

Dannan's agreement (`dannan::agree::Agreement`) changes one register at a time by a majority of
the nodes that hold it. Dannan stores nothing: each hosted system gives it a store for what its
acceptors promised and accepted. `dagda::agree::DurableStore` is that store on disk, so a node
that restarts still holds everything it answered for, even when every node restarts at once.

Use it when a change must be refused on the minority side of a split, and must survive every node
restarting. State that both sides of a split may write belongs in a register space instead
(@ref registers "Registers"), and a value that never changes is an object (@ref objects "Objects").

## Serving a space

Each node that votes in a space makes one store and serves the space from it, through its Dannan
node's `Context::agreement()`. A store is made with (`DurableStore::Parts`):

- a file system, and a directory of its own. Each space has its own directory; a second store on
  the same directory is refused;
- the node-local key, `domain::StorageKey::require_node_local(identity)`. Every file begins with a
  random salt of its own, and is sealed under a key the suite's KDF draws from the node-local key,
  that salt and what the file is; a directory is of no use on another node;
- the domain and the space's name, which each sealed frame is bound to;
- two executors. Disk work blocks, so `disk` should be a thread that serves nothing which must not
  wait. Every completion is posted to `completions`;
- a logger;
- the node's `dannan::crypto::Suite`, the root's, whose AEAD seals every frame and whose KDF and
  entropy give each file its key. The store makes no cryptographic call of its own.

Opening reads the space's files whole, on the caller's thread. The example writes a register,
stops, opens the same directory again and reads it back:

@include agreement.cpp

## Whether the store may vote

An acceptor that has forgotten a promise can help commit two values for one register. So a store
that cannot show it holds everything it answered for does not vote, and `ready()` says which it
is. It does not vote when its files are missing or damaged, when it had not finished catching up
before it last stopped, or when it finds no files at all.

The last case is also what a new node looks like. `DurableStoreOptions::fresh` tells the two
apart: it is the host's word that this node id has never voted in this space. Set it only where
that is known, such as when founding a cluster, or when the node has just been given a new id. It
is wrong for a node whose disk was replaced, however empty its directory is. Leaving it false is
always safe.

A store that does not vote is caught up from the other replicas by
`Agreement::recover(space, deadline, executor, on_register, done)`, which tells the store when it
has finished; from then on it votes, and after its next restart too. `recover()` reads from a
majority of the replicas, so it ends uncommitted while too few of them can vote.

## What can still be lost

A keep is answered only after it was synced, and a crash drops only writes that were never
answered. A note beside the log says how far the log had been synced, so a log damaged at its end
is noticed rather than taken for a crash. Two cases are not noticed:

- the last synced writes are damaged before their note reached the disk;
- the disk said it had synced what it had not, and lost the note with it.

The store then votes without them, and the space may lose a committed write.

A full disk refuses the write and nothing else. After any other failed write or sync, or a value
that cannot be read back, the store stops voting until it is opened again; `figures().failed` says
so. `figures().seals` counts the frames sealed since it was opened; each is under its own file's
key, so none counts against the node-local key itself (see "Seals under each key" in objects.md).

## Sizes

A value over `max_value_bytes` (16 MiB by default) is refused. Every state, and every value up to
`small_value_bytes` (4 KiB), is held in memory; longer values are read from disk when asked for.
Writes that arrive while a sync is under way share the next one. The space's files are rewritten as
values change, so they stay in proportion to what it holds.

`page()` lists a slot's names in order, with or without their values. It reads only this node's
store, so it is not an agreed read.
