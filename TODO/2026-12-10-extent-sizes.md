# Nodes of different extent sizes

Branch `feature/extent-sizes`, off develop. Agreed by the coordinator 2026-12-10 ("Taking any object the wire carries is the cause fixed").
Not in 0.8.4. Ath is told when it is settled; its volume refuses a different size at start until then.

**State (2026-12-10 21:55Z):** three tests written. Their red run, at 1cba1021 (no product code), is building on a Pi; none has been seen
failing yet. The repair push's code is written after it, syntax checked only. Still to write, worked out from the code:

1. `admit_data` charges at most the class's whole budget: an accessor on `DataResourceArbiter` for what a class may hold, which
   `acquire` and `try_acquire` use too.
2. `handle_put`: the 413 goes. `StoreRepair.TheServerRefusesInMachasCodes` pins it (extent + 1 bytes is `too_large`): that part is rewritten
   to say the object is taken, and the rewrite is reported. The comment above it, and `storage_server.h`'s list of codes if it names this one, too.
3. Read charges: the larger of the extent and `payload_size(id)`, at `get` (with `read_memory` given the bytes), `ensure_local`, `valid_on`,
   the prompt replicator and repair's push here; `have_object`, `have_valid_objects`, `get_object` and `get_objects` at the server.
   `payload_size` costs a file size lookup for a loose object, nothing for a packed one. Presence and delete keep the extent.
4. The cache: `CacheOptions::max_bytes` (0: no bound in bytes), which the node sets to `max_blocks` times its extent at open and at reload.
   Each entry's size is kept in the index of use, read once at open; `bytes()` and the size of an entry are answered from it. One helper
   picks the oldest for both eviction loops. An object larger than the whole bound is not cached and evicts nothing. `cache.used_bytes` and
   the advert's `cache_used` report the bytes held. A cached read is charged by the entry's size.
5. Pulls and room, as below.

## The fault

`StorageServer::handle_put` (`store/storage_server.cpp:482`) refuses, 413, an object larger than its own `extent_size`. The extent is the size
a node's own writes are cut to; used as a bound on what peers may send, it makes a setting every node may choose into one all must share, and
an object from a 4 MiB node is never replicated to a 1 MiB one. The bound that is right is the wire's, `message::max_object_bytes` (128 MiB),
which the decoder already holds.

## What else assumes the local extent is the largest object

Read in the code, none of it shown by a test yet.

1. **Repair's credit can never cover a large push, and the push then blocks the queue.** A push needs the object's size times the owners that
   lack it (`distributed_store.cpp:4242`); the bank is capped at the larger of one extent and five seconds of the link (`repair.cpp:109`).
   Past the cap the step stops at that object, every time, and nothing behind it is pushed. **This does not need mixed sizes:** by the
   arithmetic, replication 3, 16 MiB extents, two owners lacking one and a link under 6.4 MiB/s is enough. The owners' own pulls may hide it.
   So it is a fault of the releases that exist. To prove first, on its own.
2. **Pulls are counted as a local extent each** (`:4426`), in the credit and in the window that bounds repair's memory. Objects of 4 MiB at a
   1 MiB node put four times the window's bound in memory; of 128 MiB, 128 times. The size is not known before the reply.
3. **The arbiter refuses at once what is larger than a class's whole budget** (`data_work.cpp:155`, `:209`): 128 MiB, less a 32 MiB reserve
   for loader and background work. An object between the two is refused by every peer for ever, at equal extents too.
4. **Reads charge the local extent** (`distributed_store.cpp:2623`, `:2644`, `:2666`; `storage_server.cpp:201`, `:268`, `:283`, `:319`), so a
   larger object is read under too small a charge, and `right_size` (`:2612`) only ever makes the lease smaller.
5. **The cache's limit is a count of blocks**, reported as that count times the local extent (`node.cpp:1507`, `storage_server.cpp:117`). With
   larger blocks it holds more than it says, on disk.
6. **Room at a peer is judged by a local extent** (`:4143`), and by the peer by its own (`storage_server.cpp:239`): a nearly full peer is sent
   a larger object it must refuse, every pass.
7. `get_objects`' reply is sized as an extent "a put refuses more" (`storage_server.cpp:322`). The first object may already exceed it, so only
   the charge and the first buffer are short.

## The design

- **Put:** the 413 goes. The wire's decoder is the one bound.
- **Reads, here and at the server:** charge the larger of the extent and the object's size. The size is known before the read:
  `StoragePool::payload_size` answers from the index, as `get_objects` already uses it. One read, no second attempt.
- **Arbiter:** its rule stays: what is larger than a class may hold is refused at once, which Macha's test moved here pins
  (`StoreDataWork.TheForegroundReserveHoldsAndALoaderIsServedBeforeSpeculation`). The store's one way in, `store::admit_data`, charges
  such an object the class's whole budget, so it is admitted alone rather than never.
- **Repair's push:** with the bank full and nothing planned, one object starts whatever it costs, and the bank goes into debt for it
  (`RepairResult::overdrawn`, `Repair::spend`). Only what was overdrawn is owed. Pulls in flight can still cost more than the credit there is
  when they land, and that stays forgiven as it is today: to charge it would slow a rejoin, which wants its own measurement.
- **Repair's pull:** each node advertises the largest object it may answer with: the larger of its extent and the largest it holds. A fetch
  is counted as the larger of the local extent and the advert of whoever may answer it. An absent advert (an older node) counts as the local
  extent, which is right, as an older node takes nothing larger than its own. To settle: what the largest held costs to know at open, and
  that it never has to fall.
- **Room:** the sender judges a peer's room by the object's own size.
- **Cache:** a bound in bytes beside the one in blocks: blocks times the extent, which is what it reports. Used bytes are counted, not derived.

## Older nodes

An older node still answers 413 to anything past its own extent: the writer launches the next owner, and repair tries again each pass. A
cluster may use mixed sizes only when every node has this release. The guide and the changelog have to say so.

## What this does not cover

A node whose memory budget cannot hold the object at all still cannot read it (`distributed_store.cpp:2680`). That is a real limit of the
node, to be stated in the guide, not worked round.

## Tests, to be seen failing first

- `store_repair_test.cpp`: a push whose cost is past the bank's cap goes, the queue behind it goes, and the bytes over time stay at the
  link's rate. Equal extents, so it proves point 1 alone. Written.
- `store_distributed_store_test.cpp`: a 1 MiB node takes, keeps and serves a 4 MiB object from a 4 MiB node, and reads it back itself.
- `store_repair_test.cpp`: a 1 MiB node pulls 4 MiB objects with the window's bytes never past its bound.
- `store_data_work_test.cpp`: through `admit_data`, an object past its class's budget is admitted alone, for each class. Written.
- The cache's: larger blocks evict to the byte bound, and the figure reported is the bytes held.
- A nearly full peer is not sent an object it has no room for.
