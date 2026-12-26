# Dagda

Dagda is the store a cluster's hosted systems keep their state in. It runs on Dannan, the
network layer: each Dannan node can carry one Dagda node (`dagda::Node`), and a hosted system
holds the store through its contract, `dagda::Context`.

What it keeps:

- **Objects**: immutable, content-addressed bytes, replicated to a durability level the writer
  asks for, repaired when a copy is lost, and collected once nothing refers to them. See
  @ref objects "Objects".
- **Head spaces**: replicated state that changes. Every node holding a space merges concurrent
  changes the same way, so all of them reach the same head without a leader.
- **Registers**: keyed records in a head space, each written last-writer-wins by a hybrid
  logical clock stamp and the writer's node id. See @ref registers "Registers".
- **Leases**: one holder per name, cluster-wide, with an epoch that fences a holder that has
  lost it. See @ref leases "Leases".
- **Agreement's votes**: what a node promised and accepted in Dannan's agreement, kept on disk for
  a hosted system that decides by majority. See @ref agreement "Agreement kept on disk".

**Before deploying: every node's clock must be synchronised, and the store must not start until
it is.** Two nodes more than a few seconds apart stop taking each other's register writes, and a
node that writes with its clock far ahead leaves stamps in the future. See
@ref time "The problem is Time" for why, and for what to install on each platform.

A node repairs, collects and checks its store beside its users, on a share of its time that is
never zero. See @ref background_work "Background work beside user access".

For a hosted system's tests there are two installed fixtures: an in-process cluster of real
nodes on loopback, and a store on each of Dannan's simulated nodes. See
@ref simulation "Testing on simulated nodes".

## The contract

`dagda::Context` is versioned. A hosted system says which version it was built against, and a
node that does not serve that version refuses it rather than serve it differently. Every call
has an asynchronous form, whose completion is posted to the executor the caller gives (never
run inline, even when the answer is already known), and a synchronous form that waits for it.
No call waits without a deadline.

A deadline covers the whole call, its wait for one of the store's workers included: with every
worker busy an asynchronous call is still answered by its deadline. A call answered so never
began, so a write among them landed nowhere (`lost` and `settled`), and one that begins late has
only what is left.

The synchronous form returns by the deadline too. It gives the operation the deadline less a tenth, 500 ms at most,
and keeps the rest for the answer. If none has arrived, evidence that has a `why` says that the deadline passed, and
the work may yet land; an operation whose result has no `why` throws `std::runtime_error`.

The executor must outlive stop(): calls in flight at stop are answered on it. Stopping a node
answers every call still running, each on the executor it was given, so a hosted system stops
the node (or its store) before it destroys any executor it handed to a call, never after.

A call that finds nothing succeeds with an empty value. Failure means the operation could not
happen, and says why. Anything that happened on more than one node is reported as evidence of
what happened, never as a bare yes or no.

## Guides

- @ref time "The problem is Time": why every node's clock must be synchronised, and how to do it. Read it first.
- @ref objects "Objects": where an object lives, the copies a write owes, and the copy count.
- @ref registers "Registers": the register map, its order, and reading at a head.
- @ref leases "Leases": holding a name, epochs, and fencing writes with them.
- @ref agreement "Agreement kept on disk": a durable store for Dannan's agreement, and when it votes.
- @ref simulation "Testing on simulated nodes": the SimStore fixture.
- @ref caught_up "Caught up": whether a node holds what its peers hold, watched or asked.
- @ref restore "Restoring a node from a backup": what to do before a node put back from an old copy starts.
- @ref upgrade "Upgrading a cluster": one node at a time, what to wait for, and what does not go back.
