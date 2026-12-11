# Removed keys that come back from a state older than the tombstone window

Draft, 2026-12-11, by reading of `release/0.8.5`. No code, no test, no run. For 0.8.6 after the repair of what nothing names; tests first, then this goes to the
coordinator before anything is built. Its four conditions are at the end.

## What goes wrong

`RegisterMerge::merge` (heads/register_map.cpp:487-536) takes a key held on one side only as a write the other side has not seen, and keeps it. That is wrong when the
other side removed the key and has since dropped the tombstone (`RegisterMutation::apply`, 629-650: past the window, at the next write to its leaf). The merge is handed
the two heads' common base and does not look at it (488).

## The rule that answers it without a clock

**A key on one side only goes, if the base holds it at the very same version.** The side that lacks it descends from the base, so it held that version and dropped it: by a
tombstone since swept, or by expiry. A key the base does not hold at that version is a write the other side never saw, and stays. So:

- nothing the old node wrote and its peers never saw is deleted, however old;
- no wall clock is read, so a wrong one changes nothing here (it still decides when a tombstone is swept: a clock a month ahead sweeps at once, and the rule covers that too);
- nodes that are all equally old have the same head or a base at hand, and start as now;
- a quiet space where two nodes write at once after two months raises no alarm, as a rule by age would.

## Where it does not answer

The base comes from `history_common_ancestor` and is used only if it can be made into a state (heads/exchange.cpp:1101-1112). It is missing when history was cut behind it, or
its tree's nodes are gone. To settle by reading and a case each:

1. Whether the collector keeps the nodes of a tree that only history names. If not, the base is there in name and cannot be read, in just the case that matters.
2. Two nodes of which one has the base and one has not make two different merges of one pair. They meet again as two heads, and which parent is then the base decides. No write
   is lost; a removed key can still come back.
3. Without a base: refuse or go on as now? Set aside rather than refuse: the space goes on with its peers' head, the old head is kept whole, and the operator is told the space,
   its age and what to do. But a pair without a base is common after ordinary truncation, so it needs a sign that a tombstone can have been swept since the fork: the other
   side's writes since then span more than the window. To be worked out, with what it costs.

**The whole cure** is the author and number of the writing commit in each register: a key missing on a side whose clock covers that number was seen there and removed. It needs
no base and no window, every node answers alike, and it changes the stored form, so it belongs with the one change of stored form after DurableStore. To weigh there.

## Leases: read, no fault today

`LeaseMerge` looks at no base either and lease tombstones have a sweep, but no product code marks a lease name removed: only the decoder fills `removed_unix_ms`
(lease_table.cpp:30), and a release is an ordinary record at the next epoch. So no name is swept, none comes back, and no epoch begins again at 1. (That names then grow to the
table's limit is the known fault, mended with the lease records after DurableStore.) **A condition on that change:** once a name can be taken out, its next taker must not
start at an epoch given out before, and an old node must not bring the name back.

## The coordinator's conditions

1. A node restored under its old id may count its clock on from an old value: show whether it can happen, also in today's merge, with a test. By reading, the stamp is
   `max(now, highest in the parent + 1)`, so it can only lag if the wall clock does. 2. What a node with a wrong clock does. 3. Nothing of its own commits is deleted and the
   operator is told which space, how old and what to do. 4. Nodes all equally old start normally.
