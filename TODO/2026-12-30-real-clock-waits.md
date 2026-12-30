# Waits on the real clock: the survey (LDC's ask (b), 29 December)

Surveyed 30 December on feature/cluster-base `8b4922e1` (the 0.9.0 line), reading only. It feeds item 6 of
`ACTIVE.md`, parts (1) and (2) of "Dagda's threads off the real clock".

The product code calls no `steady_clock::now()` or `system_clock::now()`: every time it reads is the injected
`contract::TimeSource`. It still depends on the real clock in one way: every `wait_for` or `wait_until` on a
`std::condition_variable` or a `std::future` counts real time, whatever the deadline was computed from. A world
that steps its time source does not wake these waits. A stepped advance is seen only when something notifies the
wait, or when its real-time slice runs out. The sites fall into four kinds.

## A. A deadline on the injected time, re-read after a bounded real slice

Each of these computes its deadline from `_time.now()` and loops, waiting at most a real slice between readings.
A stepped clock is seen within one slice. A clock that stands still keeps the caller waiting, as intended. Part (2)
wakes them on an advance (`DistributedStore::time_advanced` is the pattern) and drops the slice.

| Site | What waits | Real slice |
|---|---|---|
| context.cpp:90-94 | `await`: the blocking form of every async call | 1 ms to 1 s |
| distributed_store.cpp:1401 | a write's copies (`run->changed`) | to `wake`, capped at `look_at_the_clock` |
| distributed_store.cpp:1808 | a barrier sync over many tickets | 1 ms to 1 s |
| distributed_store.cpp:2315 | the owed loop's next pass | 1 ms to 1 s |
| distributed_store.cpp:3037 | prompt replication's retry queue | 1 ms to 1 s |
| distributed_store.cpp:3317 | a fetch's patience with its active calls | to the deadline, capped at `look_at_the_clock` |
| distributed_store.cpp:4932 | the repair window draining | 1 ms to 1 s |
| node.cpp:1280 | the convergence loop | up to the maintenance `interval` |
| node.cpp:1566 | the maintenance loop (GC, repair) | up to the maintenance `interval` |
| ordered_waits.h:118 | the ordered class waits | capped by `_time->wake_within(...)`, so already source-aware |

`ordered_waits.h` is the one site that asks the time source how soon it may move. The others assume the real clock
moves at least as fast as the injected one.

## B. A wait in real time whose bound is not on the injected time

| Site | What waits | Bound |
|---|---|---|
| durability_domain.cpp:207 | the group-commit batch window | `deadline - now` in real time. The predicate reads `_time.now()`, but only when woken: a stepped advance past the deadline ends the window only if something also notifies `_wake` |
| contract/in_flight.h:87, called from peer_call.h:27 | **every synchronous peer call** (`await_outcome`) | the call's deadline + 5 s, real |
| store/control_objects.cpp:168 | a CONTROL object fetch from every active peer | `bound`, real (its comment: the completion may be posted to the delivery thread this one blocks) |
| store/local_store.cpp:2011 | the presence-index walk retry, at open | backoff 1 s doubling to 5 min, real |
| store/storage_server.cpp:144 | the extents advert refresh loop | `refresh_interval`, real |
| heads/exchange.cpp:1951 | `Exchange::wait_replicated` | `timeout`, real. Only tests call it |
| heads/space.cpp:668 | `std::this_thread::sleep_for(1ms)` between mutation retries | 1 ms, real. LDC's ruling: an IoC finding, its pacing through the injected timer, red first |

`peer_call.h:27` is the root of part (3): a store worker that calls a peer blocks in real time for the call's whole
deadline. Under a simulated world the reply is a world event that must run on another thread, so the world cannot
step while the worker waits.

## C. Threads outside any injected runner, joined by futures

These have no real-time bound of their own: each joins its futures with `.get()`. The calls inside are bounded by a
`remaining()` on the injected time, through B's `peer_call.h:27`. They are part (1)'s work, because each
`std::launch::async` is a raw thread.

| Site | What runs |
|---|---|
| node.cpp:402 | the data store's recovery at start, beside the control store's |
| distributed_store.cpp:2515 | the claims owed: one thread a peer |
| distributed_store.cpp:3970 | a write's claims: one thread a selected node |
| distributed_store.cpp:4353 | claims in waves: one thread a peer in the wave |

## D. Not a wait

distributed_store.cpp:1708-1715 and distributed_store.h:1069 are `DistributedStore::wait`, `wait_complete` and
`wait_until`. They arm a ticket and `submit` its barriers with `until` on the injected time. The blocking happens
in `run_barriers` and in the A sites above.

## Outside the library

tools/dagda_bench.cpp and tools/harness (harness.h, harness_dagda.cpp) sleep and read `steady_clock` directly.
They are tools run against a real cluster, so they stay as they are. The tests' own real-time waits (fixtures/store.h,
fixtures/cluster.h, `run_paced` in fixtures/sim_nodes.h:46-72) go once parts (1) to (3) let a world step freely.

## What this means for the red

A SimStore case whose simulated hour passes in a stated number of wall seconds fails today on kinds A and B:
- B waits run out in real time.
- A waits see each step only after a real slice of up to 1 s, or up to `interval` in Node's loops.

Part (2) moves A and the B sites other than `peer_call.h` and `control_objects.cpp` onto the time source.
`peer_call.h` and `control_objects.cpp` are part (3), the blocking peer calls.
