# Founding a durable agreement space on nodes that already exist

Draft 1, 2026-12-25. Asked for by the coordinator for 0.9.0, from Manannan's finding. By reading (Dagda feature/stack-090, Dannan develop d8f7b324); nothing built or run. No code before the coordinator accepts it.

## 1. The trap

A `DurableStore` that finds no files votes only if the host says `fresh`. The one safe moment to say it is `ProgramSpec::custody_created`, which runs at `--init-custody` and never again. A node upgraded in place has its custody already, so its first start makes the store's directory with `fresh` false. `Agreement::recover()` then needs enough *ready* replicas. In a space that is new everywhere there are none, so it never ends and the space never votes.

Neither project has an answer today. Dannan's `Founding` (0.16.0) founds the cluster's slot table, not a space's acceptor stores; its `found(space)` needs acceptors that vote.

**Who does not meet it:** a space that already works on `MemoryStore`, moved to `DurableStore` one node at a time. The upgraded node recovers from the others, which are ready, provided each is let finish before the next is stopped. It is the space that is new to the cluster, or one whose nodes all stopped at once, that is stuck.

## 2. What can be known, and by whom

| State of a node's store | What its own disk says | Who can tell |
|---|---|---|
| Created, never voted | whole files, no keep ever (sequence 0) | the store |
| Voted | a keep in the log, or the note or the marker says there was one | the store |
| Voted, then wiped or its disk replaced | the same as created | only the other nodes |
| Voted, then restored from a backup made before its first vote | the same as created | only the other nodes |

The first two need no new mark. Every promise and every accepted value is kept and synced before it is answered, so a store that never kept anything never voted. `DurableStore` numbers its keeps from 1, and its marker, log and note carry the number; a directory that lost all but its note still says it voted. Only the question is missing from the interface.

The last two cannot be told from the first on the node itself. So no node decides alone.

## 3. The rule

**A space may be founded on existing nodes only when every member of the cluster answers, and none has ever kept anything in it.** If any member has, the space exists, and a node without its state recovers from the others as today.

**It is an operator's act, run once, on any node.** It is not automatic, and there is no setting for it. When every member says "nothing kept", either the space is new or every member lost it. The two look the same, and in the second an automatic founding would start an empty space without a word where a backup should have been restored. A setting left on would be the same thing as automatic.

## 4. The act

`dagda::agree::SpaceFounding`, one beside each store, given its store, the node's calls, the roster, the clock and an executor. `found(deadline, executor, done)` does:

1. **Ask** every member in the agreed roster (`Context::nodes().members()`), itself included. Each answers: nothing kept; bound to these acts; opened by this act; has kept something; or does not serve this space. With it comes a random number drawn when its store was opened.
2. **Bind.** If every answer allows it, each member is asked to bind to this act's id, quoting the number it gave. The member writes the id to a small sealed file, `founding`, in the store's directory, syncs it and answers. A member that has kept something, was opened, or was opened again since (another number) refuses.
3. **Wait** `recovery_wait`, so that a promise given by a node before a wipe is past counting.
4. **Open.** Only when all have bound: each member is told to open. It does so if it is bound to that id and has kept nothing. "Opened by this act" is synced before the store votes.
5. `Agreement::found(space)`, so the command ends with a space that works.

The answer names what happened at every member, never a bare yes: opened; already founded; or held, with the members that did not answer, or that hold something.

**The whole roster is asked, not only the genesis set,** because slots move. A space may have left its first nodes, and those say "nothing kept" once their disks are replaced.

- A member of the slot table's genesis set must answer that it serves the space. Any other member may say it does not serve it; the answer lists it.
- A member that does not answer holds the act, and is named. A member not yet upgraded does not know the message, so it holds the act too: found after the last node is upgraded.
- A genesis node retired from the roster is passed over and named. If it comes back its store has nothing and recovers like any other.

**Interrupted.** Any node may run it again.

- Nobody opened yet: the new act binds all of them again.
- Some opened by act X: X's binding was complete, so the rest are sound to open if they are bound to X. A member not bound to X has lost its disk since: it is refused and recovers.
- A member that stopped before it was opened starts bound, not voting. It first tries `recover()`; if too few are ready, running the act again finishes it.
- Two acts at once: a member may be bound to several. Either may complete; both are sound. It keeps the newest eight; dropping one can only refuse.

## 5. Why it is safe

A value was committed only if a majority kept it. The act opens a store that kept nothing, and only when at one time every member was bound, having kept nothing. No store in the roster then votes with forgotten state while another remembers.

- **Wiped during the act:** the opened number differs, or the id is not in its file, so a repeated or late message cannot open it.
- **Wiped after:** the others say opened or kept, and it recovers.
- **An old backup of a node that voted:** the same.

What it does not catch:

- **Every member lost the space.** The act founds an empty one. Nothing that remains holds the old values, but a backup might; the command's text says so and asks. A one-node cluster is always this case: it has no one to contradict it.
- **A backup taken in the seconds between bind and open,** restored later, while some other member is still not open. The restore guide already says to remove these directories, and that stands.
- **A retired genesis node that voted in an earlier life of the space,** brought back after the space was founded again: it votes with the old values. Clear its directory first. Any node that opened under another act's id is named in the status.

## 6. What a host does

- Make the store as now, `fresh` from `custody_created` only. A new cluster needs no act.
- Start `recover()` as now, and go on trying.
- Give the operator a command that reaches the running node (its admin interface; the store's directory is locked by the running program), and calls `found()`.
- Show the status. A store that is not ready says which: recovering; or "no member that answered has ever voted in this space: found it, or restore a backup".

A node made by `--init-custody` that joins before the act has a store that is ready with nothing kept. That counts as nothing kept: binding takes its vote away until it is opened. It gave no promise, so nothing is forgotten.

## 7. What changes

- `DurableStore`: what it has kept (nothing, or something), bind and open, and the file `founding`. The other files do not change. `ready()` can go from true to false only by binding, only with nothing kept.
- One question and one answer in Dagda's message numbers, with a kind byte; numbers to be taken when it is written, checked against the registration case.
- Contract, docs/guide/agreement.md, upgrade.md, restore.md, an example, CHANGELOG. Hosts change nothing unless they want the act.

## 8. Tests, red first

Three simulated nodes, stepped time, every store on a simulated disk.

1. **Created, never voted:** three nodes started with `fresh` false; `recover()` cannot finish (this is the red today). The act opens all three, and a change commits.
2. **Voted:** one member has kept a value, or only a promise. Refused, naming it, nothing bound afterwards votes.
3. **An old backup:** the space works; one node's directory is put back as it was at creation. The act refuses, the store does not vote, and `recover()` brings it back with the committed value.
4. The same with the directory wiped.
5. A member down, and a member that does not know the message: held and named; it goes through when the member is back.
6. The act stopped after each step in turn, and run again from another node.
7. A member wiped between bind and open, with the bind delivered a second time: not opened.
8. Slots moved off the genesis nodes, whose disks are then replaced: refused by the nodes that hold them.
9. Two acts at once.
10. A node with `fresh` true beside two upgraded ones.

## 9. Open

- **For the coordinator:** operator's act and not automatic (recommended, section 3); 0.9.0 as asked.
- **For Dannan:** a space first served after a majority of the genesis set has been retired has no majority to vote at all, act or none, because every unrecorded slot is served by the genesis set. That makes the founding nodes special for ever, for each new space. By reading; is there an answer in 0.16.0?
