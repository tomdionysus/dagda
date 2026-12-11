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

## Not covered, to settle

- This node away for over 30 days: it returns, Dannan forgets the gone peer, and the number then moves from the old head to
  the newer one, which looks like writing. Candidates: also withhold every `version.node` that inventory() reads, and keep the
  known ids in a sealed file. Does the roster, loaded at start, reach `_known_nodes` before the first forgetting? Read it.
- Tests that expect a peer's claims to be released after ONE commit of that peer: count them, they would change.
- A host's own provider beside this one: how its release clock and this one are joined (`node.cpp:552`, the union). Read it.
- Macha without a register space is not touched: the provider has no open space and answers nothing.

## Weighed and not proposed

(a) withhold `Nodes::members()` too: one line, misses a retired or reset id. (b) the known ids in a file alone: misses ids
forgotten before the upgrade. (c) release nothing while a space with a directory under `heads/` is closed: misses a space
never opened here, and one given up for good stops release for ever.

## Who can meet it

Stores written before 0.8.1: Macha's (since 2026-12-02; tree spaces, heads off, its own provider; no register space beside
them before 0.8.6, as agreed) and Ilmarinen's (0.7.0, register spaces only, all opened at start: to confirm). Manannan's on
0.8.2 was asked; when its store was first written is to confirm. Louhi has not answered.
