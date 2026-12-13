# What Dagda orders by a hybrid stamp: the answer to the cluster's question

By reading only. Line numbers checked at the 0.8.5 tag (1a07de34) and sent to the coordinator 2026-12-13.

1. **What is ordered by a stamp.** Registers only: `register_before` takes tombstone rule, stamp, then node id (heads/register_map.h:98-101), and a tombstone is a register, so
   removals too. Not heads (generation and clocks), not leases (epoch, then the claim's wall time, then holder), not expiry (`expires_ns`) nor the tombstone window
   (`written_ns`), which are wall times. If a stored stamp lies a year ahead, a later write by a node that holds that head still wins: it takes highest + 1
   (`next_stamp`, register_map.cpp:398-401). A write by a node that does not hold it loses to that register once they meet.
2. **Is a peer's stamp checked?** Yes, against the clock before acceptance: `admit_head` (register_map.cpp:405-411) through `HlcClock::admit`, where a head is offered (heads/spaces.cpp:393, a
   typed 409 `not_admitted`) and where one is fetched (heads/exchange.cpp:1008-1027, retried after a cooldown). Only the head's highest stamp, which covers the rest. The record
   itself may be imported into history before; it is not accepted.
3. **Where `now()` is called.** One place, `next_stamp`, in a commit to a register space. `ClockOutOfBounds` goes to the caller as that commit's failure at once; nothing retries
   it and nothing stops: the stamp is taken before the commit's only `try` (the stamp at heads/space.cpp:436, the `try` at 472), so the retry loop never sees it.
4. **Old stamps under a new id.** A copied state directory keeps every register's stamp; they are in the tree. A node that joins empty takes the peers' head, judged as in 2.

## Manannan's addition: it is so

- **The stored head's stamp never reaches the clock.** `admit` is called for peers' heads only. A commit takes `max(now, highest + 1)`, so with a right clock and a stored
  head far ahead it issues a stamp far ahead and refuses nothing.
- **The node goes on acknowledging writes that no peer takes.** Every peer with a right clock refuses each such head until the wall has caught up. A commit is published to this
  node alone (heads/space.cpp:466-489, `accept_locally` 557), so the writer sees success; only a space that asks for a majority fails (`CommitNotReplicated`, heads/space.cpp:364-377). The writes are not dropped: they
  are stuck here until the wall catches up, and lost if this node is. Peers that took the far head while their own clocks were wrong refuse one another in the same way
  afterwards, and a new node cannot join the space.
- The refusing peer logs a warning when it fetches; the writing node logs a refused offer at debug level only (exchange.cpp:775-777).

**What to do, a recommendation for 0.8.6 beside the restore guard, design to the coordinator first:** say it on the writing node. When the opened head's highest stamp is further
ahead than the clock admits: an error in the log with the space and the distance, a status key, and the commit's evidence carrying it. Open question: should such a commit be
refused? For: an acknowledged write nobody can take is the restore fault's harm again. Against: the space is then read-only until the wall catches up or an operator acts, so it
needs a way out first, a tool that writes the space's registers again under right stamps while its nodes are stopped. Test first: a stored head a year ahead, a right clock, one
commit, two peers.

**The upgrade check** can print each register space's highest stamp against the wall clock: it is the field `lamport` of the stored head, read with the head itself.
