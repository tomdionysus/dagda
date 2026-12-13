# A register space may release what a forgotten node claimed for another space

Draft, 2026-12-11, by reading (release/0.8.5). **The fifth form (`ANodeForgotten`) is red on 0.8.5's code and on 0.8.4's, in both variants**, so the mend goes into 0.8.5.

## The design as sent (05:43Z; accepted about 11:20Z, in 0.8.5). It replaces the rules below where they differ

The head is the only proof; no history is read. In the collector's inventory pass (`RegisterReachability::inventory`):

1. **Own authors** are read from `author.meta` by a new read that creates nothing (`author_ids` makes a record when there is none): the current one if `past` is not empty, and the past ones but the last.
   The same read answers the node id among them (the last, or the current one when `past` is empty), and it goes into `_known_nodes`: after a changed id this node's own last commit is a false proof by rule 2.
2. **Proof:** a usable head with no second parent, its parent held and read, exactly one clock entry raised, its `lamport` above the parent's, and every register in its tree with that stamp (at least one) written by a node other
   than the author. The author goes into a set in memory that only grows.
3. **Disproof wins:** every writer any register read names goes into `_known_nodes`, which line 257 withholds.
4. In `release()` any clock author neither own nor proven is at zero; 255-257 stay. The digest of `release_head()` and the `Release` take the proven set, so new proof brings a new release.
   Zero means kept, as does an author the clock lacks (`ledger/retention.cpp:178-191`).
5. `leave_node_author` also leaves an author whose record has no earlier id.

Better than the extra walk first sent: `RegisterMap::named_objects` (heads/register_map.cpp:903-913) already visits every register, so it takes a visitor for each register's version, and the writers come from the same walk. Nothing more is read. Why no history: most register commits are stored whole, without
their registers. Cost: after a restart a peer's garbage waits until a pass sees that peer's own plain commit as a head. A delta no longer disproves, so the changed id is caught only while a register written under the old id
stands. Tests: those below, and the changed id, this node's own and a peer's.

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

## Corrected by reading (2026-12-11, 04:49Z)

**What 0.5.0 wrote.** There a register's `version.node` was the commit's AUTHOR, never the node (0.5.0's
`heads/register_map.cpp:604`); the node's id from 0.5.1 (CHANGELOG, 0.5.1). So a commit by 0.5.0 always has author = writer, its
random authors too: never a proof, always a disproof.

**Question 1 of the coordinator: can a plain commit carry another node's version? No.** One place sets it, from the committing
node's own id (`:609`, 0.7.0 alike); an operation handed in by a host has no field for a version; a merge has a second parent; a
repair or an import copies a commit whole, its author with it. So only a changed id makes a false proof.

**Question 2: a changed id.** Only commits by 0.5.1 to 0.8.4 can lie, and they stay in a peer's history after that node moves to
0.8.5. Rule 3 catches the old id while any register or delta 0.5.0 wrote under it is still read. Nothing durable records the
change: Dannan drops the old id. Accepted for 0.8.5 on three conditions (below).

**History alone proves too little.** A delta is stored only when it is smaller than the whole head (`heads/space.cpp:463`), and a
register head is small (about 70 bytes and 24 an author), so a commit is mostly stored whole, without its registers. History is also
re-rooted past 256 records or 64 MiB (`heads/replica.h:223-225`). So a second source of proof:

- A usable head that is a plain commit (no second parent), raising one author over its parent, its stamp high water ABOVE its
  parent's: every register in its own tree bearing exactly that stamp was written by it (`next_stamp`, `:398-401`, is above all the
  parent carried). If each names a node other than the author, the author is proven. An empty commit leaves the high water alone
  and proves nothing. The collector walks that tree already.
- Never matched against a later tree: two nodes may take one stamp, and the surviving register may be the other's.

Cost, put right: after a restart a peer's garbage waits until a pass sees a head that is that peer's own plain commit, or a stored
delta of its. In a quiet space only the last writer is proven. What is proven is kept in memory for the process's life.

**Conditions (the coordinator, 2026-12-11):** the notes name the remainder exactly, and what an operator must not do (change a node's
id and keep its custody, on a store 0.5.0 first wrote); the sixth test shows what is covered; Ilmarinen, Manannan and Louhi answer
that no id was ever changed in their live stores, or 0.8.5 takes the fallback. History unreadable, cut or unknown proves nothing. The
reading is the collector's and never delays an open. Measure its cost once at a start on a space with a long history.
**Louhi answered:** no live store on Dagda, and none to be written below 0.8.6: not exposed. **Manannan answered:** its stores were first written by 0.6.1, each a cluster of one, no reset known: not exposed. A register space
whose setting is off is never opened in that process (zones without `dns.listen`): its authors are in no clock here, so its claims
must be kept; the never-opened form of the fifth test covers the rule.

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

- **Ilmarinen: not exposed** (first called the most exposed, put right 2026-12-11). Its records, read by the coordinator: the live store was first written
  on 2026-12-02 by a build against fc97bdc (0.5.1 and 19 commits), and by 0.7.0 from 2026-12-06. fc97bdc takes a random author wherever there is no author
  record, the node id kept among the past ones (read in its `heads/replica.cpp`), so no space of that store wrote under a node id and a changed id cannot
  matter there. Its start would otherwise be the open door: it opens the register space first and the tree spaces only after the shard count.
- Macha: stores since 2026-12-02 on 0.5.0, tree spaces and its own provider, no register space beside them before 0.8.6.
- Manannan: on 0.5.0 at first, register spaces only, opened one after the other, so the same window. First version of the live
  store to confirm. Louhi has not answered; its one space is registers.

## Text for the release notes (draft; goes into `release/0.8.5` with the code, if the proof is taken)

In the entry "A register space no longer releases what another space claimed under the same author", after "nor under an author that
another open space lists as well":

> Nor is anything released under an author not known to be a space's own. A node knows its own authors. It learns a peer's when the
> collector sees, as a head, a commit of that peer whose registers name another node than the commit's author. So a node gone or away
> for more than thirty days, which Dannan then forgets, keeps its claims.

In the same entry, after "takes an author of its own, once, and logs a warning that names it":

> So does a space moved from Macha that has not written since: its author record looks the same as a node id's, and a new
> author is right in either case.

In "Known faults":

> - **After a restart, what a peer let go of is kept longer.** The collector frees it once it has seen a commit of that peer's own as a
>   register space's head, so in a space nobody writes to it waits, and what a peer gone for good had claimed stays. 0.8.6 narrows this.
> - **Do not change a node's id and keep its store, where 0.5.0 first wrote that store.** The id is the file `node-id` in the state
>   directory: do not delete or replace it under a store in use. A node so changed on 0.5.1 to 0.8.4 went on writing under its old id,
>   and its peers can take that id for a space's own author once no register it wrote under the old id is left. They may then free what
>   its other spaces claimed under it there. A node that must have a new id starts with a new state directory, a new custody and an
>   empty store.

Checked (2026-12-11): the id is made once, at the first start, from `<state>/node-id` (Dannan, `identity/node_identity.h:36-39`); neither Dannan's nor Ilmarinen's docs give a procedure
that changes it under a store.
