# Divided register spaces

Draft 1, 2026-12-25. For 0.10.0, built together with placed spaces: the maintainer, through the coordinator, "Dagda, in 0.10.0". Lir 0.4.0 is to ship divided, so
that nothing has to be converted. It replaces section 12 of `2026-12-25-placed-register-spaces.md` ("L2" below) and changes nothing in L2's sections 1 to 11.
By reading and reasoning: nothing built, run or measured. No code before the coordinator accepts it.

## 0. Answers to draft 1 (2026-12-25), to go into draft 2 with the figures

**The coordinator:** the seed, lists that name a part not had, moves of whole parts, and `commit_each` sharing one commit within a part are accepted. **A count fixed for ever is not:** once every node holds a
part, more nodes add nothing, against "any number of nodes". Either (a) parts split by the next bit of the key's hash, and merge back, with the map an agreed record and the work in the background share; or
(b) figures from a Pi showing that empty parts are cheap enough for a count that never binds (thousands). It leans to (a), or (a) with a generous start. Measurements 1 and 2 come first either way.

Notes for (a), not worked out: the children start on the parent's holders, so a split moves no data between nodes, and each holder makes the children from the same head. The split must be one agreed change, after which the
parent takes no commit; a commit made on the parent by a node that had not heard must be refused and made again on the child, never lost. Lists, watches, leases and notes of commits have to follow a key from parent to child.

**Lir:** the promise and the unfinished page are enough. To add:
- the value given for a key was its value at some moment during the list, and heads behind a page are fetched for the list, not the last known, so a value a majority took before the list began is in it;
- a list can go on past a missing part, and can later be made over named parts alone; each missing part has a reason (no holder reached, or out of time) and costs no more than the call's deadline;
- `commit_each` names the key that conflicted, and gives each part's answer as that part ends, so a slow part holds up only its own keys;
- to measure: 1000 different new keys through `commit_each` at each number of parts, against one undivided commit. If it is dear, disk writes and messages to one holder are gathered over the parts of one call.

## 1. What it is

A divided space is one key set kept as a fixed number of **parts**. Each part is a placed space of its own, with its own holders, head, tree and history. A key belongs
to one part for ever, by a hash of the key. When nodes come, whole parts move onto them; no key changes part. So capacity grows with the cluster, up to the number of parts.

It is a layer over placed spaces. A part does not know that it is one, and there is no lead part and no node that knows more than another.

A host uses it for a large set of independent keys (client ids, retained topics, records by id). It is wrong for keys that must change together: those go in one undivided space.

## 2. The record

One agreed register for the divided space, made once at its first opening and never changed:

- the version of the record;
- the number of parts, a power of two;
- 16 random bytes, the **seed**.

Each part has its own holder record, as any placed space (L2 section 1). A part's space name is derived from the divided space's name and the part's number under a
prefix that hosts may not use. A node that opens with a different number is refused, naming both. An undivided placed space has the same record with one part.

**Key to part:** the suite's hash of the seed and the key, its first bits. The seed is there because hosts let outsiders choose keys (an MQTT client id): without
it anyone could work out keys that all fall in one part and overfill it.

## 3. The number of parts

It cannot change later, so it needs room to grow, and every part costs something even when empty. Set by the host at first opening, with a documented default.
**The default is not chosen here: it is chosen from the measurements in section 9.** What bounds it from each side:

- *From below:* with P parts, k copies and n nodes a node holds about P*k/n parts. Under about ten a node, the largest and smallest shares differ widely. 256 parts at
  3 copies gives 77 a node on 10 nodes, and 8 on 100.
- *From above:* each part is a head, a history, a holder record, notices, a share of every repair round, and one more thing for every list to ask.

If an empty part turns out to be dear, that cost is mended first; the default is not made small to hide it.

## 4. Writing

- A commit names keys in one part, or is refused before anything is written, naming two keys that differ. `part_of(key)` is public.
- `commit_each(keys)` is many keys, each its own commit with its own answer. Those of one part travel as one commit and share its answer; the parts go side by side. A part that
  cannot be written fails its own keys and no others. The name says that it is not atomic.
- Conditions, stamps, dots, majority: each part's, as in L2.

## 5. Reading and listing

- **One key** reads one part.
- **A list by prefix** asks every part and merges by key. The cursor is the last key given, nothing else. Section 12 had it name every part's head; that would hold old heads back from
  the collector for as long as a client keeps a cursor. The promise is the usual one: a key present for the whole list is given exactly once; one that comes or goes meanwhile may or may not be.
- A page of m keys does not ask each part for m. It asks each for its likely share and a little more, and asks again only the parts whose answer ran out before the page was full.
- Parts are asked **by node**: one question to a holder for all the parts it answers for. A part whose head is known here and shows an empty tree is asked for nothing more than its head.
- **A part that cannot be had** makes the page unfinished. The page carries what was found, names the parts, and says up to which key it is whole. It is never given as complete.

## 6. Watching

One watch at the host, on every part beneath. Interest is registered per holder node, for a set of parts, not once a part. Order holds within a key, not between keys. When a part's
holders change, its watch moves, and the watcher is given that part's changes since the head it last had, or told to list again if that head has gone. That is L2 section 6, for each part.

## 7. Leases, caught-up, counts

- A lease lives in the part of its key.
- `caught_up` is true when it is true of every part, and otherwise names the parts that are not.
- `Status` shows one line for the divided space: parts whole, short of copies, short of a majority, moving; and the largest and smallest part. Not a line for each part, except those with a fault.

## 8. Moving, growing, ending

- Holders are chosen by rendezvous over the space, the part and the agreed roster, weighted by capacity, as placement does today. A part's move is L2 section 3: one member at a time, a filling
  holder never counted, each change agreed by the old majority.
- A new node is wanted by many parts at once. The moves are background work: they take their turns in its share, a bounded number in flight, first the parts short of copies, then the rest. A node leaving
  is the same in the other direction. Absence alone moves nothing.
- Ending a divided space ends every part and then its record (collection liveness, stage 4). Interrupted, it is ended again from any node.
- One node, or fewer nodes than copies: every part on every node. That is no special case.

## 9. To measure before the default is fixed

On a Pi, in the bench (recorded, never asserted), at 1, 64, 256 and 1024 parts, empty and with a million small keys:

1. Memory, files and disk of an open part, and the time to open the space.
2. Notices and repair traffic of a space at rest.
3. A one-key write and read, against an undivided space.
4. Lir's case: many short-prefix lists at once with most parts empty, and the late pages of a long list.
5. A node joining: time and traffic until its share has moved, and what user access loses meanwhile.

1 and 2 need no new code: they are many ordinary spaces on one node, and can be measured now. If the cost at rest is in proportion to parts, the notices are gathered per node (D11) first.

## 10. Order, each red before its code

1. Measurements 1 and 2.
2. In L2's first step: the record with its number of parts and seed, 1 the only number taken.
3. After L2's holders and reads work: parts, `part_of`, one-key calls.
4. `commit_each`; lists; watches; leases and caught-up; status.
5. Moves in the background share; ending.
6. Measurements 3 to 5, the default, the guide and its example. Then more than 1 is accepted.

Tests named by the design: a key keeps its part when nodes come and go; two nodes opening at once agree on one seed; another number is refused; a commit over two parts is refused with nothing written;
one part without a majority fails only its own keys; a list with a part missing is not given as whole; a key present throughout is listed once while its part moves; keys chosen by an outsider
without the seed spread evenly; a joining node takes its share with no part ever under a majority; ending that is interrupted.

## 11. Not proposed

- **Dividing by key ranges.** Lists would be cheap and splits could follow the size. It needs an agreed map that moves, and moves keys. Lists here cost a question to each holder instead.
- **Changing the number of parts.** A host that outgrows it copies into a new space.
- **Keeping chosen keys together** (a hash of only part of the key). Nobody asks for it. It would have to be in the record, whose version leaves room.

## 12. Open

- The coordinator: this draft; `commit_each` sharing one commit among keys of one part (they then succeed or fail together, which the answer shows).
- Lir: whether the promise of section 5 for a list across pages is enough for retained messages, and the unfinished page as described.
