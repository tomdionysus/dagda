# Retiring a node from canonical hosting, and the edge it may stay on as: design

Status: discussion with the maintainer, 2026-12-07; answers 1 to 6 recorded below and folded in. Not built. Retirement is a need of every
hosted system (any cluster replaces hardware), so building it does not reshape Dagda for one; the contract surface
still goes to the maintainer before code.

## The roles a node has

Three roles, independent of one another:

1. **Member:** in Dannan's roster, reachable, authenticated.
2. **Canonical host:** a DATA placement candidate and so an owner. Its copies count toward replication and repair
   keeps them there. This is all `hosts_extents` means (`store/storage_server.h:44-46`; the `dagda/extents` advert,
   `store/placement.h:35-37`).
3. **Server:** answers reads from whatever it holds, in its local store or its cache. No obligation, no
   durability promise.

Retirement removes role 2. Whether roles 3 and 1 remain is a separate choice: the node stays on as a cache or local
edge, or it goes entirely. "Not hosting" never means "not serving".

## What exists today

- Withdrawing the advert (`StorageServer::set_hosts_extents(false)`, `storage_server.cpp:102-128`) removes the
  node from placement: `ranked`, `write_placement` and `replication_set` see only advertising nodes
  (`distributed_store.cpp:843-907`). New writes go elsewhere; `put_here` forwards when not hosting (`:1547`).
- Ordinary repair then drains it. The survey finds the new owners lack its copies; the push sends each;
  `finish_push` deletes the local copy once `target` other owners hold it, it read back cleanly, and no data claim
  retains it (`:3879-3886`, counted in `repair.local_drops`). Gate: `StoreRepair.ANodeThatStopsHostingDrains
  ThroughRepair` (`test/store_repair_test.cpp:2098`); with no other host it keeps everything
  (`RepairKeepsACopyItHasNowhereToSend`, `:2068`).
- A fetch's last phase asks active peers without the advert, so copies on a drained or draining node stay
  readable (`distributed_store.cpp:2829-2836`).
- Other nodes' surveys diff only against advertising peers (`store/availability.cpp:142`): a node that stopped
  hosting already counts for nothing in anyone's availability. That is right and stays.

What is missing: any statement that the drain is finished. Used bytes falling to zero is neither necessary nor
sufficient. Things that legitimately remain:

- unreferenced objects, which the survey does not move and GC collects;
- claim-retained copies, which are never dropped even once replicated;
- copies with nowhere to go (no other host, or the hosts are full);
- unreadable copies, never dropped and never pushed.

And an empty disk is not proof: an owed prompt-replication debt may be the only record of a copy still to make, and
a write begun before the withdrawal can land after it.

## The question being answered

"Nothing here is held canonically by this node alone": every object this node held as a canonical host is at full
replication on other canonical hosts. It says nothing about stopping.

What counts toward replication: only canonical copies on hosting nodes. Never the retiring node's own copies, in its
store or its cache; never a cache copy anywhere.

The target is `min(replication, other hosting nodes)`, and the report states the target it judged against, so a
cluster that has shrunk below the replica count is never silently called safe at a lower count.

## The evidence

A report, not a boolean (every call involving more than one node returns evidence):

| Field | Meaning |
|---|---|
| `held` | DATA objects on the local store |
| `confirmed` | held, and `target` other canonical owners confirm holding them |
| `short` | held, referenced, below target elsewhere; with a sample of ids and a reason (no host, no room, failed) |
| `collectable` | held, unreferenced, no claim, past GC's grace: GC's to take, not repair's to move |
| `retained` | held under a claim; split into confirmed elsewhere and not |
| `unreadable` | listed locally, would not read back |
| `owed` | prompt-replication debts still queued |
| `target` | the replica count judged against |
| `as_of` | survey generation and time; inventory generation |

**Unhosted** holds when all of these do:
- `short == 0`, `unreadable == 0`, `owed == 0`;
- every retained copy is confirmed elsewhere;
- the survey began after the advert was withdrawn and after the last local DATA write;
- the inventory is no older than the survey.

`collectable` does not block, and is judged by GC, never by a second rule here (answer 5): an object counts as
collectable only when the collector says it would take it (past grace, no claim). Anything else unreferenced is
moved like referenced data, so a write not yet in the inventory is never lost to its lag. Better still, the
retirement hints the collector to remove those objects first, so they go rather than wait out a cycle: a priority
hint into the existing collector (`ledger/collector.h:175`), not a second collector.

## Two ways to learn it

### The signal: what the node says of itself

- Built from each ordinary survey: the join over the survey's per-peer diffs (`peer_lacks`, `peer_holds`). No
  extra network work.
- Published in Status, and as an advert so an operator, a hosted system's admin tool or another node sees it
  without asking.
- States: `hosting`; `draining` (N canonical-only, M owed); `unhosted` (as of survey g); `unhosted, confirmed at t`
  after an active check passes.
- Advisory: it moves at repair's pace and may rest on a survey minutes old. Never what retirement acts on.
- It falls back: a later survey that finds a copy short again (an owner died) returns it to `draining`. A stale
  confirmation must stop looking green.
- The states exist only while a retirement is under way. Once it ends, a node that stays is an ordinary node with
  `hosts_extents = false`: no "former host" state (answer 3).

### The check: asking the node

`check_retire(deadline)`: asynchronous, the completion posted to the caller's executor, a mandatory deadline.

1. Settle: wait for owed writes to drain and for repair in flight to land, within the deadline.
2. A survey forced fresh, outside repair's budget and duty share: a trie diff against each owner of what it holds
   (cheap for millions of extents).
3. A direct question to the owners for every id still in doubt (unconfirmed or retained), with `copies()`.
4. The same for opaque heads, register spaces, claims and leases (answer 1): one report, a section each.

It checks and never moves data: it starts no drain and pushes nothing. Safe to call at any time, cheap when the
answer is "not yet", no side effects for the asker. Repair, or the operator, fixes what it reports short.

Verdict: `unhosted` (confirmed at t, survey g), `not_unhosted` (counts and a sample), or `incomplete` (the deadline
passed before every owner answered). `incomplete` is never `unhosted`. A second check while one runs joins it.

## After the check

The copies left on the node are surplus. Today `finish_push` deletes them. Instead (answer 2) a surplus copy moves
into the node's cache when it can (a cache configured, and room under its policy), and is deleted when it cannot.
In the cache it is non-canonical, evictable and served, exactly as any cached object. When the drain ends the local
store holds no DATA, so there is nothing stale left that could be mistaken for canonical: the node needs no
"never host again" mark, and turning hosting back on later is an ordinary join as a host that starts empty.

Dagda provides the step (answer 4): check, then end the retirement, then the node either stays as an ordinary
non-hosting node or leaves the roster. Once the advert is gone, placement elsewhere already ignores the node, so
leaving changes nothing for others.

The window between the check and what follows: nothing new can land on the node after t, since it is not an owner,
but an owner elsewhere can fail. Proposed: the retire step refuses if the node has surveyed since and found
anything short. On an edge the window mostly closes by itself: it keeps its copies, and repair can source from it
through the last phase, a free bonus the guarantee never relies on.

## The node that stays

It behaves exactly as any node that joined with `hosts_extents = false` (answer 3). No "former host" status, no
special reads, no special advert: whatever a non-hosting node does for its own clients, for other nodes' fetches
and for caching, a retired node that stays does the same. Anything an edge should do better (a "serves" advert,
locality) is a change for every non-hosting node, decided on its own.

## Heads, registers, claims and leases

Settled from the code, not a question: head spaces (and the register spaces on them) are not placed like DATA.
Repair offers the accepted head to every active node, hosting or not (`heads/exchange.cpp:1469-1483`), so a
non-hosting node already holds every space as any node does.

- **A node that stays** keeps them, as any non-hosting node does (answer 3): that part of the report is empty.
- **A node that leaves:** the report's heads section says whether every space's group can lose it and still
  reach its write quorum, with the other active holders that confirm the current generation; the step reconfigures
  each group without it before it leaves.
- **Claims and leases:** the report lists any lease it holds and any claim it alone records. A leaving node
  releases each lease so the next holder takes it at once, and the step refuses to leave while any claim exists
  only here (answer 6). A node that stays keeps them.

## Open questions

None open. The contract shape (the report's fields as types, the route, the step's API and its version) goes to
the maintainer before any code.

## Answers (the maintainer, 2026-12-07)

1. **Scope: the whole node.** Extents, opaque heads, register spaces, claims and leases, in one report with a
   section each.
2. **Demotion: into the cache if possible, deleted if not.**
3. **No special status.** A node that stays behaves exactly as one that joined with `hosts_extents = false`.
4. **The check is remote, and the step is Dagda's.** `check_retire` is a Dannan route, callable by the admin
   identity only. Dagda sequences the step: check, end the retirement, then stay or leave. The step refuses if a
   survey since the check found anything short.
5. **Garbage: collectable only once GC would take it**, but GC is not rebuilt: the check asks the collector, and
   the retirement hints it to remove those objects first.
6. **Leases: handed over, then leave.** The step releases each lease to the next holder and refuses to leave while
   a claim exists only on this node.
