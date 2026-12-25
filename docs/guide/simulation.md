# Testing on simulated nodes {#simulation}

A hosted system's tests need a store to run against. Dagda installs two fixtures for that, in the
`dagda_test_fixtures` library, under `dagda/test/fixtures/`:

- `dagda::test::Cluster` (`cluster.h`): real nodes in one process. Each is a Dannan node on
  loopback with a Dagda node on it, and all of them run on one io context with four threads of
  their own. Time is real, so the synchronous calls of the contract work as they would in
  production. Use it for a test that exercises the store as deployed: real sockets, real
  restarts, a node stopped and started.
- `dagda::test::SimStore` (`sim_nodes.h`): a Dagda store on each of Dannan's simulated nodes
  (`dannan::test::sim::SimNodes`). The simulated world owns the nodes' network, clocks and faults
  (delayed, dropped and duplicated messages, blocked links, clock skew and drift, restarts that
  keep or lose state), and it moves only when the test steps it. Use it for a test about what happens under those faults.

The rest of this page is about `SimStore`.

## How SimStore hooks SimNodes

Make the `SimNodes` unstarted (its `started` argument false), make the `SimStore` over it, then
start the nodes. The fixture chains itself onto the hooks `SimNodes` calls for each node, keeping
whatever hooks the test had already set:

- **configure**: key custody under the node's state path, and a certificate from the fixture's own
  authority. A store seals its ledgers under the node-local key, so it needs custody.
- **prepare**: the `dagda::Node`, built in two parts, so that its message types are registered
  before the Dannan node starts.
- **host**: the store opened once the Dannan node runs.
- **stopping**: the store closed before its Dannan node stops.

`SimStoreOptions` says what each store is opened with: no DATA backend by default (the smallest
node, keeping only heads and registers), or one of `limit` bytes with `keeps_backend`, maintenance
on its own thread only with `maintenance`, and `configure` for anything else in the store's
`NodeOptions`. `stores.api(i)` is the `dagda::Context` a hosted system would hold on node `i`.

## Pacing the world to real time

The world drives Dannan's loops, but Dagda also has threads of its own (the head spaces' thread,
maintenance, the worker pools), and those run in real time. Dagda's deadlines are measured on the
node's clock, which is the world's. If the world stepped freely, its clock could run minutes ahead
in a moment of real time and pass a deadline before the work it bounds had had a chance to run.

`dagda::test::run_paced(world, done, bound)` steps the world on the test's thread until `done`
holds, without letting the world's time get ahead of the real time since the call began. Handlers
that are ready on the world's io run at once; only the move to the next timed event waits for
real time to catch up. It returns whether `done` held within `bound` of real time (60 s by
default).

One thread makes the fixture, steps the world and destroys the fixture. If another thread steps the
world, `run_paced` throws `std::logic_error` saying so as soon as a node posts anything to the
world. To make a blocking call, put the call on a thread of its own and keep stepping on the test's.

## Asynchronous calls only

The world moves only when the test steps it, on the test's thread. A synchronous call through the
contract blocks that thread until its answer comes, and an answer that needs the network then
never comes, because nothing steps the world. Under the world, always use the asynchronous form
of a call: pass an executor of the world's io (`world.io.get_executor()`), and step the world with
`run_paced` until the completion has run. The example's `call` helper does exactly that.

## Reading another node's write

A register read answers the reading node's *current* view, which may not yet hold a commit another
node has just made. Before reading another node's write, make a converged read of the space
(`heads().read(space, HeadRead::converged, ...)`): it asks the peers holding the space for their
heads, as a node catching up does. Then read, and if the value is not there yet, let the world run
a little and try again.

## Restarts that lose the store

`SimNodes::restart(i, Wipe::store)` restarts node `i` as if its disk had been lost: the fixture
removes the store's state (and its DATA backend, if it keeps one) before opening it again, empty,
under the same path, as the same node. The node then catches up from its peers like any new
holder: open the spaces again and make converged reads. `Wipe::identity` brings the node back as a
new node, with a new identity in a new directory, and its store starts there empty.

## Exact replay is later work

Dagda's own threads and its disk run in real time, outside the world's schedule, so the same seed
does not replay a run exactly. A failure found under the world shows the bug, but rerunning the
seed may not reproduce it step for step. Moving Dagda's threads onto the world's schedule, and its
disk onto Dannan's simulated disk, is later work.

## Example

Three simulated nodes; a register written on one is read on another:

@include simulated.cpp
