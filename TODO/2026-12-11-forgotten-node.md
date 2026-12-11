# A register space may release what a forgotten node claimed for another space

Draft, 2026-12-11, by reading (release/0.8.5). To the coordinator if the fifth form (`ANodeForgotten`) is red, before any code.

## The fault

A space of 0.5.0's wrote under its node's id, so several spaces of one node share one author. The release clock is by author
only (`heads/register_reachability.cpp:222-259`). What keeps another space's claims today: authors listed in another OPEN
space that is not registers (255-256), and every node id known (257). The second is memory alone (`_known_nodes`, 199),
filled from Dannan's roster, which forgets a node unheard for 30 days, or whose identity was reset. After a restart nothing
says that id was a node's. If the other space is not open here, or was never opened here, its claims are released.

Conditions, all needed: a store written before 0.8.1's author rule; a register space beside another space of any kind, or
beside another register space that is not open; no other record of the id; the other space not open when the collector runs.

## Can a head or the store tell whose an author is?

- This node's own: yes, `author.meta` (current and `past`, the node's id excepted).
- A peer's: no. Both are 16 random bytes; a clock lists only them. Evidence the other way, that an id IS a node's: the roster
  and members, a register's `version.node`, an acceptance's `replicas`. Each can be gone.

So the rule "release only an author known to be a space's own" alone would keep every peer's claims, live ones too, and
garbage would grow without end. It needs one more sign.

## The mend proposed: an author is released once it has been seen to write

A node that is gone writes no more, so its author's number in the clock never moves again. A live peer's does.

1. This node's own authors from `author.meta` are released as today, its node id never.
2. Any other author is released only if its number has gone up in a register space's head since this process first saw it
   there, and it is not a known node's id. First sight is the baseline, whatever the number.
3. Known ids (257) and authors in other open spaces (255-256) stay withheld as now. A node still writing under its id is live,
   so it is in the roster.

Nothing is stored and no form changes. What it costs: after a restart a live peer's garbage waits until that peer writes
again; a dead or replaced author's garbage stays, bounded by what it had claimed when it stopped (the figure for it goes into
the status key already planned for 0.8.6). Size: about 60 lines in `register_reachability.{h,cpp}`, plus tests.

## Read, and to settle

- With the host's own provider beside it, each author takes the lower of the two clocks (`ledger/union_reachability.cpp:51-56,
  130`), so an author at zero here stays at zero.
- From 0.8.5 a space that wrote under the node's id leaves it at its first open, so a live 0.5.0-born peer moves to an author
  of its own, and a node's id in a clock stops moving for good. The rule fits stores as they are.
- This node itself away for over 30 days: Dannan may forget the gone peer, and the number then moves from the old head to the
  newer one, which looks like writing. To close it, also withhold every `version.node` the inventory reads: always a node's id,
  never an author made by 0.6.0 or later, so it costs nothing. What is left: a gone peer none of whose registers stands.
- Tests that expect a peer's claims released after ONE commit of that peer would change: to count.

## Weighed and not proposed

(a) withhold `Nodes::members()` too: one line, misses a retired or reset id. (b) the known ids in a file alone: misses ids
forgotten before the upgrade. (c) release nothing while a space with a directory under `heads/` is closed: misses a space
never opened here, and one given up for good stops release for ever.

## Who can meet it

Only a store 0.5.0 first wrote (later versions never write under the node's id), and only with a node gone, replaced or reset.

- **Ilmarinen, the one most exposed, by reading.** `ilmarinend` opens the directory (registers) first
  (`tools/ilmarinend.cpp:196`), then waits for the cluster's shard count and only then opens the repositories, which are tree
  spaces (`:255-263`). At every start the register space is open and the others are not, for as long as that takes. It has no
  provider. 0.5.0 was pinned 2026-11-29; whether the live store dates from then, and whether a node has left: asked.
- Macha: stores since 2026-12-02 on 0.5.0, tree spaces and its own provider, no register space beside them before 0.8.6.
- Manannan: on 0.5.0 at first, register spaces only, opened one after the other, so the same window. First version of the live
  store to confirm. Louhi has not answered; its one space is registers.
