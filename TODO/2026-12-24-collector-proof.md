# How the collector learns that an author is a space's own

Accepted by LDC 2026-12-24 (A, B and C in 0.9.0; ACTIVE.md, Decisions). Read from develop 73c2c9e16; built on `feature/collector-parent` (all three written, 09769abd2, syntax-checked, not yet built). It follows `2026-12-11-forgotten-node.md`, whose rules stand:
an author not proven is clocked at zero, and disproof wins over proof.

## The fault (0.8.5 and 0.8.6)

`RegisterReachability::prove` (heads/register_reachability.cpp:137-152) proves only the author of the head being read, against that head's
parent, and keeps the proof in memory. So a peer's garbage stays with no bound:

1. after a restart, when another node commits last and the peer stays quiet (`AQuietPeersGarbageGoesAfterARestartHere`);
2. when the head's parent was missed, because a whole body is imported without it (`ALivePeersGarbageGoesWhereTheHeadBeforeItsOwnWasMissed`,
   and the intermittent `ALivePeersGarbageGoesOnceItWritesAgain`);
3. on a newcomer, which never saw the author's commit as a head.

## Proposed for 0.9.0: no change to a space's format or to the wire

**A. Keep what was proven.** One file for each register space, in the space's own directory, sealed under the node-local key: the authors
proven, and the node ids that registers have named (the disproof, `_known_nodes`). Both, because a proof kept without what contradicts it
could release wrongly after a restart. Only ids the space's clock lists are kept, so it grows no further than the clock and goes with the
space. A file that cannot be read counts as empty: garbage waits, nothing is released wrongly. Closes 1.

*How A is built (settled 2026-12-25).* The space's `Replica` owns the file, `author-proofs.meta`: it already has the directory, the node-local
key, the associated-data rule and the injected durable replace, so the root wires nothing new. `RegisterReachability` recalls it when it first
sees a space open, in `inventory()` and in `release_head()` both, and saves after a space's inventory and when a node id becomes known; it
writes only on a change. Proof and disproof share one file so that they are lost together, which is safe; proof lost alone would be too, but
disproof lost alone would not. Two ways a proof could stand without a disproof learnt after it, both closed: a save that fails removes the file it could not replace, is
warned of and is tried again at the next pass (it neither spoils the inventory nor stops a release); and a directory found at the open to be
a copy put back loses its file. Another node's copy does not open under this node's key.
Two more, settled while writing it: a space whose heads cannot be read keeps the proofs it has and gains any disproof of them learnt since; and a
disproof learnt in a release is saved there too. **Accepted corner:** a disproof learnt while the proof's own space is not open, from a register
that is gone by the next start, is lost. That is no worse than 0.8.6, which loses every disproof at a restart.

**B. Ask for the missed parent by its hash.** The head names its parent's hash. Where the parent is not held, the pass asks peers for that
record with `get_history_record`, which exists. The record's hash is checked over its fields (`valid_record`, record.h:160), so a peer can
withhold it but cannot forge it. Closes 2 while any peer still has the parent.

*How B is built (settled 2026-12-25).* `Exchange::fetch_record` asks every active peer at once whether it holds the hash (`has_history_entry`,
small), then the holders in turn for the whole record, each of the two steps within `survey_call` (2.5 s). Asking all for the record at once
would bring a whole head body from every holder. The parent's record alone is enough: `sole_author` reads only the two heads' states, never the
tree. It is asked at every inventory until a peer gives it, then no more while that head stands, and not at all where every author in the clock
is already settled (proven, known for a node's, or this node's own).

**C. In a keep-both space, read the proof from the registers.** Each register there bears the dot of the commit that wrote it and the node
that wrote it (register_map.h:113-122). A standing register whose dot's author differs from its node proves that author; an equal pair
disproves it. No parent, no history, no peer. A register without a dot (adopted, or from before a reform) says nothing. Closes 3 in a
keep-both space for every author with a register standing.

## What stays open after A, B and C

A node that never proved the author, where the author stays quiet, and:
- in a later-write-wins space, the author's commit is not the head, or its parent is gone from every peer (history cuts);
- in a keep-both space, no register of the author's stands.

There the garbage waits until the author commits again and that commit is read as the head: no bound. It is safe, and it is to be said in
registers.md and the changelog.

## The newcomer's options compared

| Option | Bound | A node that lies | A node that is behind |
|---|---|---|---|
| History held here | Only while the author's commit, its parent and its tree are still here; a newcomer has little of it | As today: a false proof needs a false commit | Proves nothing |
| B, a parent asked for by hash | One pass, while any peer holds it | Can withhold, cannot forge | Has no record; the next peer is asked |
| Asking a peer "is this author proven?" | One round | **Can cause a wrong release** | Says no |
| C, a keep-both register's dot and node | One pass | As today: a false proof needs a false commit | Proves nothing |
| The author's kind named in every head (v20) | One pass, every author | As today, by a false commit | Proves nothing |

"As today": any member that can commit can already commit a head that makes a false proof. None of A, B and C widens that.

**Recommendation:** A, B and C in 0.9.0; never the peer's word; and the author named in the head weighed for v20 in 0.10.0, which is what
closes the rest.

**Weighed and refused:** treating a head founded keep-both (`reform` empty) as proof of every author in its clock. A merge of a
later-write-wins head with a founded keep-both one joins the clocks and leaves `reform` empty (register_map.cpp:836-860), so an author
from before the keep-both rule could be in it.

## Tests

The red cases for A, B and C on `feature/collector-parent`; beside them, written with the mends: a newcomer to a keep-both space proves a quiet author by its
register; a node id named as a writer before a restart still overrides a proof after it; a damaged file releases nothing; a peer that
answers with another record proves nothing. The kept file's own cases
(over a reopen, damaged, not replaceable, put back from a copy) are in heads_replica_test.cpp. These guard the mends and have not been seen red.

## 2026-12-25: mend B does not work yet

landgreen (09769abd2) was mend B's first run against the rewritten case, and both of its cases failed: the peer that
holds the head before was never asked for it (0 calls). The cause is not known; what is ruled out and what is to be
told apart is in ACTIVE.md, "Next, in order". Separately, by reading, an ask that fails is not made again while the
space stays quiet, against "asked at every inventory until a peer gives it" above: an inventory is built only when
the generation moves.

## 2026-12-25, 03:55Z: why, and the mend

The mechanism is in ACTIVE.md, item 2: the head here is a merge, and a merge proves nothing by itself. A pair of a plain commit
and the head before it proves its author wherever in the history it stands, since both are checked by hash. So:

1. `prove` takes a merge head apart: each of its parents (primary and merge parents) is looked at as a head is, until plain commits
   are reached or every author in the clock is settled. A parent not held here is asked of the peers, as a plain head's is.
2. What could not be read is tried again at every pass, from `release_head()`, not only when an inventory is built: a quiet space
   builds none. This corrects "asked at every inventory" above, which a quiet space never did.
3. Reds, forced, no timing: (i) the node is down holding only the founding head (its peers' offers and answers of heads refused
   until it stops), so it merges; (ii) the first ask is refused and later ones answered, with no commit between; (iii) the
   existing case waits for the node to list A's last commit before it stops, so it is always the plain-head case.
