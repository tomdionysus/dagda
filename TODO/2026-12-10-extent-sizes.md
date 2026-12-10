# Nodes of different extent sizes

Branch `feature/extent-sizes`, off develop. Agreed by the coordinator 2026-12-10 ("Taking any object the wire carries is the cause fixed").
Not in 0.8.4. Ath is told when it is settled; its volume refuses a different size at start until then.

**State (2026-12-10 22:35Z):** all the code, every test, the guide and the changelog are written. The first three tests were seen failing at
1cba1021 (no product code), each for its own reason: repair's push past the bank, an object past its class's budget, two nodes of different
extents. The first build of the code passed
them and the store's tests on a Pi (release, ebfa8dfc, 22:43Z: 183 passed, one skipped as root). The whole suite is not run yet. Two older assertions changed, to be
reported: `StoreRepair.TheServerRefusesInMachasCodes` (the 413 part) and `DistributedStore.TheCacheIsAdvertisedWithItsActivity` (bytes held).
The repair push at equal extents is a fault of the releases and ships first, from `feature/repair-credit`.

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
  extent, which is right, as an older node takes nothing larger than its own.
  **Settled 2026-12-10:** the figure is kept, not counted. Counting it at open is a file lookup for every loose object, too dear on a
  large disk. It is one number in the node's state directory, raised to the next power of two and made durable before an object larger than
  it is kept, so it is written a few times in a node's life. It never falls: too high only pulls with less at once. With no number yet
  (an upgrade) it starts at the node's extent, the most an older release took; a larger object left by an extent lowered since raises it the
  first time it is served.
  **Written 2026-12-10, syntax checked, not built:** `StoragePool::note_object_size` and `largest_object()` (`<state>/largest-object`), the
  eighth field of the store's figures (`StoreFigures::largest_object`; a reader of the first form ignores it, and its absence reads as 0),
  and in `repair_step` `most_from(peer)`, `most_from_any()` and `hold(most)`. A fetch of many holds its peer's figure, a fetch of one the
  greatest of the present peers'. A full bank with nothing spent starts one pull whatever it holds, as it does one push: at a window
  smaller than one object it would else wait for ever. The figure travels with the roster, so an answer can be ahead of it, once.
- **Room:** the sender judges a peer's room by the object's own size. The size is looked up only for a peer that could be too full for the
  largest the wire carries, as it costs a file lookup and the question is asked of every object.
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
- `store_persistent_cache_test.cpp`: `TheBytesBoundTheCacheBesideItsBlocks`. Written.
- `APushIsJudgedByTheObjectsSizeAgainstThePeersRoom`. Written.
- `APullLargerThanTheBankStartsFromAFullOne` and, in `store_storage_pool_test.cpp`, `TheLargestObjectKeptIsNotedAndOutlivesARestart`. Written.
- Assertion changed, to report: `TheCacheIsAdvertisedWithItsActivity` expected the cache's use as its blocks at an extent each; it is now the
  bytes held.

Guide (objects.md) and changelog written 2026-12-10. Left: build, run, the suite.
