# Background work beside user access {#background_work}

A node spends part of its time on work nobody is waiting for: collecting what nothing refers to,
repairing lost copies, rebalancing, scrubbing, verifying ledgers and compacting. If that work
only ran when a node was quiet, a busy node would fill up and lose its redundancy. So user access
comes first, to a point, and background work always happens
(`docs/principles-and-laws.md`, law 2).

## The shares

| | An idle node | Beside user access | With a backlog |
|---|---|---|---|
| Background work | everything | 10% | up to 50% |
| Bulk writes (the loader) | everything | 10% | up to 25% |

Background work's share goes to its bound at once while any object is down to its last copy.
Otherwise it rises with the larger of two needs: the fraction of objects below their copy count,
and, while the collector has a sweep to finish, how far free space has run into the last tenth of
the node's limit. Bulk writes' share rises with the bytes of them waiting, to its bound at
256 MiB.

`NodeOptions::share` (`dagda::contract::WorkShareOptions`) has every figure. No reserved share may
be zero, and the two bounds together must leave user access something.

## Where they are kept

- **The maintenance thread's time.** While user access or bulk writes are present, the collector,
  repair and the local stages take turns on one budget: the share of the time that passes. The
  group refused longest goes first, so a long sweep does not keep the others out. A run that
  overspends is paid for before the next begins. Share left unspent beside a user is kept, up to
  a few seconds of work; time the node was idle earns nothing against the user who ends it.
- **The link.** Repair and rebalance earn credit in bytes at the share of the node's estimated
  rate, and never less than the share however busy the CPU is.
- **The DATA credit.** A class that waits earns its share of every byte admitted, and goes next
  once that covers what it asks for. The foreground reserve, the ceiling on lower work and the
  device pressure gate still hold.

The two walks over everything referenced are paid from the same budget, whoever's loop runs them:
the build of the inventory, which takes its turn with the groups when it is not part of a
collector's pass, and repair's survey of what the peers hold. While the budget owes, a stale
inventory stays as it is, nothing is deleted by it, and no survey starts. The first of each never
waits. An owner that runs the steps in its own loop is told when to ask again: `InventoryStep::retry_at`
for the inventory, `AvailabilityService::due()` for the survey. A survey also waits twenty times what the last one took, one for this node's own gains too.

Head repair and the ledgers' verify run in every turn and are charged for what they use.

## Reading it

`dagda.maintenance.share_per_mille` is background work's share now, and
`dagda.maintenance.beside_users_us` the time it has taken beside user access and bulk writes. A
share that stays above 100 means a backlog: copies are missing, or the node is short of space.
