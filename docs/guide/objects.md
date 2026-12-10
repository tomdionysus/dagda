# Objects {#objects}

An object is immutable bytes named by their SHA-256, in the node's domain. A hosted system writes
one through `dagda::Context::Objects::write` at the durability level it needs, reads it from any
node through `read`, and lets the collector free it once nothing refers to it.

## Where an object lives

Each object has a *replication set*: its first `replication` owners (3 by default) by capacity
placement over every node the roster knows that hosts extents, dead ones included. A write goes to
the members present, this node first, and its evidence names every member and what became of its
copy. The level decides when the write answers:

- `persisted`: once one copy is on a disk, this node's first;
- `replicated`: once a majority of the set has it on disk, dead members counted;
- `durable`: once every member present has it, the dead ones following when they return.

A write that answers before every member holds a copy leaves the rest to the store, not to the
caller.

## What a read that brings nothing means

`ReadResult::end` says why. `not_found` is every node online that might hold the object saying it
does not, so asking again will not help; `unavailable` is that nothing which answered could settle
it now: a peer failed or was busy, or every peer is down.

A cluster of one has no peer to ask. A host that configures a node with no peers to join sets
`DistributedStoreOptions::founder`, and while that node has never met another, what it does not
hold is `not_found`. Without `founder` the read is `unavailable`, since a node that has yet to meet
its peers looks the same. Once a peer has joined, its silence is never read as an absence, across
restarts too, until an operator retires it and its record is gone.

## Copies owed and counted

A write that ends with a member of its set holding no copy, because the member was down, cut off,
or failed its put, while a copy landed somewhere, records the object in this node's *owed copies*
before it answers. The record is on disk under the node-local key, so it survives a restart. A
thread of its own pays the debt: when a node joins or comes back, and every `owed_retry` (30 s)
otherwise, but not at the write itself, whose own copies may still be on their way, it copies the object to each present member of its set that lacks it, and forgets it
once every member holds it, or once it is gone everywhere (deleted). The set is worked out when
the debt is paid, so a set that changed in the meantime is the one served.

So an object written on a node alone, at any level, reaches its peers when they return, and can be
read after its writer goes down. A hosted system needs no inventory of its own for this, and must
not register a `ReachabilityProvider` to get it: that provider is the node owner's, one per domain.
Dagda always runs the collector, over the owner's provider unioned with its own, which answers
what the register spaces open on the node name (see registers.md); no hosted system runs one.

`Context::Objects::copies` says how far an object has got. It asks every hosting node present at
once, within the caller's deadline, and answers:

- `holders` and `held`: who holds it, this node included;
- `wanted`: the copies the store keeps, the size of its replication set;
- `unanswered`: nodes present that did not answer in time;
- `absent`: members of its set that are not present, so were not asked;
- `owed`: whether this node still owes copies of it.

```cpp
const auto count = context.objects().copies(id, std::chrono::seconds(5));
if (count.held < count.wanted && !count.absent.empty()) {
  // Short because members are down: this node pays the debt when they return.
}
```

### CONTROL objects (contract version 8)

CONTROL objects are owed the same way. `Context::Control::offer` that reaches fewer than every node
known, and `Context::Claims::retain(control, ...)` of scope `everywhere` or `every_node` that claims
on fewer nodes than it seeks, record the rest in the same journal before they return. The same
thread pays it as nodes come back: the object offered to every node known, and the claim made under
the same dot and writer until as many nodes hold it as the scope sought. A debt whose object this
node no longer holds and cannot fetch is forgotten. A claim of scope `here` owes nothing.

`Context::Control::copies` counts a CONTROL object as `Objects::copies` counts a DATA one, with
`wanted` every node known, since an offer reaches each:

```cpp
const auto count = context.control().copies(id, std::chrono::seconds(5));
if (count.owed) {
  // Some node known lacks it or its claim: paid when that node returns.
}
```

A node older than 0.8.0 refuses an owed-copies journal that has held a CONTROL debt, paid or not, so a
node does not go back below 0.8.0 without its backup (@ref upgrade "Upgrading a cluster").
