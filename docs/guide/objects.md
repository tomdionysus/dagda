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
not register a `ReachabilityProvider` to get it: that provider is the node owner's, one per domain,
and it drives the collector.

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
