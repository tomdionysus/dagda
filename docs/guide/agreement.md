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
always safe. A directory with any trace of having been written is never taken as fresh, and each
time the word is honoured the store logs a warning naming the directory and the space.

A store that does not vote is caught up from the other replicas by
`Agreement::recover(space, deadline, executor, on_register, done)`, which tells the store when it
has finished; from then on it votes, and after its next restart too. `recover()` reads from a
majority of the replicas, so it ends uncommitted while too few of them can vote.

## Founding a space whose stores are all empty

A space whose every store is new, and none of them `fresh`, has no majority to recover from. It can be
founded only by an act that shows no store in it has ever voted. The store gives such an act three calls;
each answers with a `DurableStore::Founding`:

- `founding()` says what the store can prove: whether it has kept anything, which acts it is bound to,
  and the name of this opening of it, drawn afresh each time. A vote is kept before it is given, so a
  store that has kept nothing has never voted.
- `bind(act, opening)` stops the store voting until that act opens it. It is refused once the store has
  kept anything, and if the store has been opened again since it was asked. The binding is on disk before
  it is answered. A store holds its newest eight.
- `open_for(act)` lets a store bound to that act vote. It is refused if anything was kept since the
  binding. Asked again for the same act, it finishes what a crash or a full disk left undone.

`agree::SpaceFounding` is that act, and every Dagda node has one: `Node::space_founding()`. The host serves
each space there with the same store it gave the Agreement, on every node:

@snippet founding.cpp serve

An operator then has one node run `found()`, once:

@snippet founding.cpp found

The `FoundingReport` says `founded`, `already` (the space had voted, and nothing was changed) or `held`,
with every member named and what its store could show. `look()` asks the same and changes nothing.

- **A new cluster needs none of this.** Its stores are made `fresh`. Nor does a cluster whose stores vote
  already, one node or many: upgraded in place, they go on voting.
- **Every member of the agreed roster must answer**, whether it serves the space or not. One that is down, or
  runs a Dagda without this call, holds the act by name: a majority is not enough, since the one missing may
  hold a vote. Bring it back, upgrade it, or retire it (`dannan::Nodes::retire`) if it has left for good.
- **The members' rosters are compared.** A member that one of them counts and this node does not holds the act
  too: run it where that member is known, or retire it on every node.
- **It may be run again, on any node.** That finishes an act a crash or a deadline left part done. The node need
  not serve the space: it then asks a member whose store votes to agree the space's table, and the next one if
  that member does not answer.
- **Restore a backup first, if there is one.** Where every node lost the space, the act makes an empty one.
- It waits `SpaceFoundingOptions::settle` between binding and opening, 11 seconds by default, so give it a
  deadline well past that; 30 seconds is enough for a cluster that answers.

Until then the space takes no change, and the node says so: `dagda.agree.<space>.state` is `unfounded`, with
what to do in `dagda.agree.<space>.why` and a warning in the log. `recovering` means a member that answered
has voted, so `recover()` is what is needed; `unknown`, that too few members have answered to say which.
`SpaceFounding::state()` gives the same to the host. The members are asked again every
`SpaceFoundingOptions::look_every`, 30 seconds by default, while the store here does not vote.

An act binds every member and opens none until all of them are bound; opening a store on anything less may
lose a committed write. A store that lost its log and still has its record of founding counts as having
kept something, and `fresh` is not honoured for it. `recover()` still works on a bound store: once caught
up from a majority, it votes.

## What can still be lost

A keep is answered only after it was synced, and a crash drops only writes that were never
answered. A note beside the log says how far the log had been synced, so a log damaged at its end
is noticed rather than taken for a crash. Two cases are not noticed:

- the last synced writes are damaged before their note reached the disk;
- the disk said it had synced what it had not, and lost the note with it.

The store then votes without them, and the space may lose a committed write. So may a node given
`fresh` whose directory was wiped or whose disk was replaced: nothing is left on it to show it ever
voted, and the warning at open is the only sign. That is a known limit, and why `fresh` is the
host's word, never the store's guess.

At open each value read back is checked against the record that names it: its length, its place
and its sums. One that disagrees is lost state, and the store does not vote. A record in the log's
tail longer than any keep could have written is taken as the end of the log, cut, and never opened.

A full disk refuses the write and nothing else. After any other failed write or sync, or a value
that cannot be read back, the store stops voting until it is opened again; `figures().failed` says
so. `figures().seals` counts the frames sealed since it was opened; each is under its own file's
key, so none counts against the node-local key itself (see "Seals under each key" in objects.md).

## Sizes

A value over `max_value_bytes` (16 MiB by default) is refused. Every state, and every value up to
`small_value_bytes` (4 KiB), is held in memory; longer values are read from disk when asked for.
Writes that arrive while a sync is under way share the next one. Those waiting hold at most
`max_queued_bytes` of values (0, the default, means twice `max_value_bytes`); a keep past it is
refused, the store goes on, and the agreement asks again. A keep alone is never refused for this,
whatever its size under `max_value_bytes`. A keep whose record would pass the frame bound, derived
from `max_value_bytes`, is refused too. The space's files are rewritten as
values change, so they stay in proportion to what it holds.

`page()` lists a slot's names in order, with or without their values. It reads only this node's
store, so it is not an agreed read.
