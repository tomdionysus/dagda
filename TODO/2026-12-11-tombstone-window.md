# Removed keys that come back from a state older than the tombstone window

Draft, 2026-12-11, by reading of `release/0.8.5`. No code, no test, no run. For 0.8.6 after the repair of what nothing names; tests first, then this goes to the
coordinator before anything is built. Its four conditions are at the end.

## What goes wrong

`RegisterMerge::merge` (heads/register_map.cpp:487-536) takes a key held on one side only as a write the other side has not seen, and keeps it. That is wrong when the
other side removed the key and has since dropped the tombstone (`RegisterMutation::apply`, 629-650: past the window, at the next write to its leaf). The merge is handed
the two heads' common base and does not look at it (488).

## Why the common base does not answer it

The obvious rule: a key on one side only goes if the base holds it at the very same version, since the side that lacks it then held it and dropped it. It needs no clock. Read, and
not recommended:

- **The base's tree is not kept.** The collector keeps what the usable heads name (`RegisterReachability::inventory`, 97-141; `release`, 173-207) and nothing that only history
  names. A leaf of the base that both sides have since rewritten may be gone, in just the long absence that matters.
- **History is cut on each node by itself**, so one reconciler holds the base and another not, and they make different merges of one pair. The contract allows it only to a merge
  that settles when it folds its own siblings (heads/space.h:108-117); here the sibling that kept the key would bring it back.

## What does: each register names the commit that wrote it

Store in each register the author and number of its writing commit. Then, for a key on one side only:

- the other side's clock covers that number: it was seen there and removed. It goes;
- it does not: the other side never saw the write. It stays.

It is a function of the two heads alone, so every reconciler makes the same merge. It reads no wall clock and no base. No commit of the old node that its peers never saw is
lost, and a sweep is safe whenever it happens. It also needs the clocks to be true, so **the restored node's guard comes first**: a number used twice would read as seen.

It changes the stored form. Registers written before it carry no number and are merged as today. **Recommendation: it goes into the one change of stored form after DurableStore,
with the lease records, the head clock and the author rule, and not into 0.8.6.**

## What 0.8.6 can do: tell, not mend

A pair of heads can be recognised in part without a local clock: each head carries its highest stamp, and a hybrid stamp holds wall time. If the two lie more than the window
apart, the older head may hold keys whose tombstones are swept. Log it once with the space, the two ages and what to do, and show it in the status; merge as now.

- It does not see an old node that writes before it meets a peer: its highest stamp is then new. For that, the same test when a space is opened: the stored head's stamp against
  the clock, said before the host's first write. This one does read the wall clock, and a quiet space would raise it for nothing, so it is a notice and never a refusal.
- An old node with no commits of its own that peers lack makes no merge at all: its head is an ancestor and gives way.

Refusing or setting the head aside is not advised: it keeps back true writes in every quiet space, to prevent a key that the notice lets the operator find.

Tests first, for the cure: a key removed and swept on one side while the other was away does not come back; the same with a write of the old side to another key of the same
leaf; a key the old side wrote and nobody saw stays; two reconcilers, one with history cut, make the same commit; a register of the old form beside one of the new.

## Leases: read, no fault today

`LeaseMerge` looks at no base either and lease tombstones have a sweep, but no product code marks a lease name removed: only the decoder fills `removed_unix_ms`
(lease_table.cpp:30), and a release is an ordinary record at the next epoch. So no name is swept, none comes back, and no epoch begins again at 1. (That names then grow to the
table's limit is the known fault, mended with the lease records after DurableStore.) **A condition on that change:** once a name can be taken out, its next taker must not
start at an epoch given out before, and an old node must not bring the name back.

## The coordinator's conditions, answered

1. *A restored node counting its clock on from an old value:* a stamp is `max(now, highest in the parent + 1)`, so it lags only if the wall clock does; then its write loses to a
   newer one of the same key, today as well. A test to write. The cure does not read stamps for a missing key.
2. *A wrong clock:* decides when a tombstone is swept. A clock a month ahead sweeps at once; with the cure that does no harm, today it opens the window wide.
3. *Nothing of its own commits deleted, the operator told:* the cure deletes none; the notice names the space, the ages and what to do.
4. *All nodes equally old:* one head, or two with near stamps: they start as now.
