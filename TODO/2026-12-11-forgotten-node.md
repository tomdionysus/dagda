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

A head carries no stamp. A register does (`stamp`, `written_ns`), but the mend needs neither.

## The mend proposed: an author is released once a commit proves it is no node's id

A register commit's delta, as history keeps it, holds two things (`heads/register_map.cpp:594-625`): the author whose number it
raises, and in every register it writes the id of the NODE that wrote it (`version.node`, never the dot's author). When the two
differ, the author is a space's own. When they are equal, the space wrote under the node's id, as 0.5.0 did.

1. This node's own authors are read from `author.meta`: the current one if its `past` list is not empty, and the past ones but the
   LAST, which is always a node's id, an older one of this node's included (0.5.0's `replica.cpp:383-395`, 0.8.5's `:384-395`).
2. A peer's author is released only once a commit in a register space's history proves it: one parent, one author raised, at
   least one register written, every one by a node other than that author. A merge, a whole payload or an empty commit proves
   nothing.
3. Disproof wins over proof: an id that any register read here, standing or in a delta, names as its writer is never released.
4. Known node ids (257) and authors listed in other open spaces (255-256) stay withheld as now.

**A late arrival does not matter.** The gone node's last commits, whoever brings them and whenever, say author = writer, so they
prove it IS a node's id. No time is read, so a stamp far ahead of the wall does nothing. This node's own absence is the same case.

Nothing is stored and no form changes. History already held is read once a start, then only entries not seen before; what is kept
is one id per author. Cost: a peer's garbage waits after a restart only if no commit of that author is left in the history held
here, and then until it writes again. An author gone for good with no commit left in history keeps what it claimed. About 90
lines in `register_reachability.{h,cpp}` and a reader of the delta beside the register codec, plus tests.

**One corner, by reading:** a node whose id was lost or changed while its custody stayed. The node-local key comes from custody's
seal root, not from the id (`../dannan/dannan/identity/key_custody.cpp:264`), so `author.meta` still opens, the node goes on under its
OLD id as author and writes its NEW id as the writer: a false proof. `leave_node_author` compares with the current id only.
Proposed: it also leaves an author whose `past` list is empty, since every author made at random keeps the id it replaced there
(`heads/replica.cpp:390-391`, `:410`). That closes it for a node on 0.8.5; for a peer still on an older version rule 3 covers it
while one register or delta of its earlier life is read here. Checked in 0.5.0: its record for the node's
id has an empty `past`, and every author made at random has the replaced id in it.

## Read, and to settle

- With the host's own provider beside it, each author takes the lower of the two clocks (`ledger/union_reachability.cpp:51-56,
  130`), so an author at zero here stays at zero.
- From 0.8.5 a space that wrote under the node's id leaves it at its first open, so a live 0.5.0-born peer moves to an author
  of its own, and a node's id in a clock stops moving for good. The rule fits stores as they are.
- Tests, each red without the mend: both variants of the fifth form; a third node bringing the gone node's last commits late;
  this node away over 30 days; a live peer's garbage still released after it writes again (green today, red under the fallback).

## Weighed and not proposed

(a) withhold `Nodes::members()` too: one line, misses a retired or reset id. (b) the known ids in a file alone: misses ids
forgotten before the upgrade. (c) release nothing while a space with a directory under `heads/` is closed: misses a space
never opened here, and one given up for good stops release for ever.

(d) release an author once its number is seen to rise: a late arrival raises it too (the coordinator). (e) the fallback, this
node's own authors only: every peer's garbage stays until 0.8.6.

## Who can meet it

Only a store 0.5.0 first wrote (later versions never write under the node's id), and only with a node gone, replaced or reset.

- **Ilmarinen, the one most exposed, by reading.** `ilmarinend` opens the directory (registers) first
  (`tools/ilmarinend.cpp:196`), then waits for the cluster's shard count and only then opens the repositories, which are tree
  spaces (`:255-263`). At every start the register space is open and the others are not, for as long as that takes. It has no
  provider. 0.5.0 was pinned 2026-11-29; whether the live store dates from then, and whether a node has left: asked.
- Macha: stores since 2026-12-02 on 0.5.0, tree spaces and its own provider, no register space beside them before 0.8.6.
- Manannan: on 0.5.0 at first, register spaces only, opened one after the other, so the same window. First version of the live
  store to confirm. Louhi has not answered; its one space is registers.
