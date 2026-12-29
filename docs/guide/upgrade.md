# Upgrading a cluster {#upgrade}

Within 0.7.0 to 0.8.6 nodes are upgraded one at a time, and the cluster serves while they are. The
move to 0.9.0 is not made that way: see the next section.

**No test of Dagda's runs two versions together.** What follows is read from the code of both sides.
Rehearse it on a copy of the cluster first, the way back included.
The move to an earlier build of 0.9.0, on Dannan 0.15.0, was rehearsed so with a cluster of three nodes that 0.8.6
wrote, by the steps below: all of it was there after the move and more could be written, and the copies put back with
0.8.6 served again. It has not been rehearsed on Dannan 0.16.0.

## The move to 0.9.0 is one way and stops the whole cluster

0.9.0 wraps domain keys only by wrap/2, the post-quantum wrap, and runs on Dannan 0.16.0, whose custody
is version 2 after `dannan-custody upgrade` and which speaks wire version 4 alone. A node on 0.8.x
cannot read what 0.9.0 wraps, and 0.9.0 refuses wrap/1, so the two do not serve one cluster. Every node
stops, is moved, and starts together. None goes back to 0.8.x except from its copy, and then all
together.

Dannan's part comes from its own guide, `docs/upgrading.md`: "To 0.15.0", which has the commands, and
"To 0.16.0", which is made in the same stop. In order, for a cluster with custody and certificates:

1. **While the cluster still serves:** read each node's clock ceiling with the new `dannan-custody ceiling`,
   from unpacked packages, and make the new CA with `dannan-ca init`, in a new directory. Do not go on while
   a node answers 3: it would refuse to stamp, and so to commit.
2. **Stop every node**, and copy each node's whole state directory and its data directories, with the old
   certificates. The copies are the way back.
3. **Count the copies**, before anything changes. On each node, still stopped, write its manifest with the
   `dagda-migrate` of the release that is installed (`--write-manifest`, `docs/migration.md`), to a place
   outside its state and data directories. Bring the manifests to one machine and count them with the new
   release's tool, from an unpacked package: `dagda-migrate --count-copies FILE`, the option given once for each
   node's file. Go on when it says `RESULT: PASS`. If it says
   an object is lost or has too few copies, the move has not begun: start the old release again and mend
   that first.
4. **Install** the hosted system built on 0.9.0 on every node. Its root derives the storage key from the same
   cluster key file as before, by `dagda::domain::storage_key_label_v1` (`README.md`, "Use"). The file does not
   change: with another, no node can open its data.
5. **On each node, `dannan-custody upgrade`.** It keeps the node's id and its seal root, under which the
   node's own ledgers are sealed, and prints the id and a new public key. A node started without it refuses,
   and says to run it.
6. **Issue each node a certificate** from the new CA for that id and key, and put it and the new `ca.pem` in
   place.
7. **Start every node**, in any order. Check that what the hosted system wrote is there before it writes
   more: until then the copies lose nothing.

What changes and what does not:

- **The cluster id is new.** A host that keyed anything by the old one moves it.
- **Objects, claims and registers are served as they were.** Objects and packs stay in layout v19 and none is
  rewritten.
- **The state directory says layout v20 from its first open on 0.9.0** (`<state>/storage-layout`), and its claims
  can name their space. 0.8.x refuses such a state by its marker. Never put the old marker back by hand: 0.8.x does
  not know those claims, and could free what they hold.
- **Garbage from before the move goes late, and some of it stays.** What a register dropped before the move is
  collected on a node only once the author that claimed it is known there to be a space's own, which for a
  peer's author is once that peer has committed again, or in a space of the host's own that declares its
  references, once that peer has been asked (@ref registers "Registers"). 0.8.x could also
  leave a copy on a node with no claim there, and such a copy is never collected. At its first open on 0.9.0
  each node marks every other member once and makes its own claims on them again, step by step, over restarts
  (@ref registers_claims_owed). That mends the copies that something still claims. Those whose claims were all
  let go before the move stay: they take space and nothing else.
- **A register space keeps the rule it was founded with.** One founded before 0.9.0 goes on as
  `later_write_wins`, whatever the options it is opened with now ask for, until the host calls
  `Context::Registers::reform()` for it, once every member is up (@ref registers "Registers", "Spaces
  founded before 0.9.0, and the reform"). A reform does not go back.

To go back, stop every node, put every copy back with 0.8.x, its hosted system and the old certificates, and
start them together. What was written on 0.9.0 is lost.

## Versions that meet

`Context::require_version` compares a hosted system with the library it is linked with, on one node.
Nodes do not compare contract versions with each other, so a cluster of two versions is not refused.
A call added by the newer contract does its work on the nodes that have it: see "What the old version
did not record" below.

## Before each node: a copy of its state

Stop the node and copy its whole state directory, then upgrade it. The copy is the only way back:

- **A node that has owed a CONTROL copy goes back below 0.8.0 only with care.** An older node refuses to
  open an owed-copies journal (`ledger/owed-copies.bin`) holding such a debt's frame, paid or not; a frame
  longer than 256 bytes it takes for a torn tail, and cuts it off with every DATA debt after it. From 0.8.5
  the frames go once the last debt is paid, so let the node owe nothing first. 0.8.0 to 0.8.4 kept them for
  good: from those, go back only from the copy. Expect such debts during an upgrade, since a node is away
  each time.
- **A node that votes through `dagda::agree::DurableStore` does not go back to a store in memory.** It
  would come up with no votes, having cast some, and could vote against them
  (@ref agreement "Agreement kept on disk").
- **A space moved from a store in memory to `dagda::agree::DurableStore` waits to be founded.** Once every node
  has been upgraded no store may vote, and none can be caught up from another. When the last node is up, look at
  `dagda.agree.<space>.state` on it; if it says `unfounded`, run `SpaceFounding::found()` once, on one node
  (@ref agreement "Founding a space whose stores are all empty"). Until then the space takes no change. What it
  held in memory went with the old programs.
- **A store a later Dagda kept slot floors in does not open here.** Dagda on Dannan 0.16.0 keeps each slot's
  stamp floor and forget floor; this version would drop them, and a lost floor is lost state, so it refuses
  such a file, naming it and the floor, and changes nothing. Go back only from the copy.
- **`dagda-migrate --reverse` does not take every state back to layout v18.** It refuses, by name and before its first
  write, a state that holds a claim naming its space, the time an object was put again, or put numbers: this node's, or
  those a head says are closed. Layout v18 has no place for them. Such a state goes back only as the copy made before it
  moved forward.

A node put back from its copy has forgotten what it did since: follow @ref restore "Restoring a node from a backup"
before it starts.

## Before the next node

"Started" is not "caught up". On every node that is up, wait until the status surface shows:

| Name | Value |
|---|---|
| `dagda.heads.<space>.head_holders_present` | equal to `head_holders` |
| `dagda.heads.<space>.convergence.completed_epoch` | equal to `convergence.requested_epoch` |
| `dagda.heads.<space>.claims_owed_commits` | 0 |
| `dagda.store.owed` and `dagda.store.owed_control` | 0 |
| `dagda.store.control_missing` (from 0.9.0) | 0, with `dagda.store.control_missing_basis` at `complete` |
| `dagda.store.claims_behind` (from 0.9.0) | empty |
| `dagda.store.memory_never_fits` (from 0.9.0) | empty |
| `dagda.repair.push_phase_complete` | true |
| `dagda.repair.unsourceable` | 0 |

The two owed counts are the copies this node still owes to others, DATA and CONTROL; 0 says there is no
such debt on record. A node before the release that added them does not publish them: there, read
`DistributedStore::owed_count()` and, from 0.8.0, `control_owed_count()`.

## While a node is down

If the node being upgraded is the one through which two others reach each other, they are apart until it
returns. A node that has heard nothing from its peers for Dannan's `dead_after` (30 s by default) counts
itself the majority, and two such nodes can each take the same lease (@ref leases "Leases"). Check that
the nodes left up stay connected without it, or keep the outage shorter than that, or pause the work that
takes leases.

## What the old version did not record {#upgrade_reclaim}

Before 0.8.0, a CONTROL object offered or claimed while a node was away never reached that node, and
nothing recorded it. From 0.9.0 each node lists the CONTROL objects its heads name and it lacks, and
brings them from the members that hold them, with their claims: wait until
`dagda.store.control_missing` is 0. Before 0.9.0, upgrading does not bring them back, and in no version
does it bring back an object that no head names. For those, once every node runs 0.8.0 or later, claim
each such object again, on a node that holds it:

```cpp
const auto evidence = context.claims().retain(dagda::contract::RetentionClass::control, ids, dot, writer,
                                              std::chrono::seconds(30), dagda::Context::Claims::Scope::every_node);
```

- **Claim, not only offer.** An offer puts the object on a node and claims nothing there, and repair
  restores only what a node claims.
- **`Scope::every_node`.** The default, `Scope::everywhere`, stops at `metadata_write_copies` nodes.
- **`dot` is that of the commit that first named the object**, so there is one call for each such commit. A
  claim is released only when the collector's clock has observed its dot: a dot no commit had may never be
  observed, and the object is then kept for ever.
- **Read `evidence.unheld`.** It names the objects this node lacks and could not fetch, which are not
  claimed: claim those on a node that holds them.

Each object is sent to every node present and claimed there; a node that is away is owed both. Repeating
the call is safe. To check the result, ask `Context::Claims::retained` on every node: it reads that node
alone. `Context::Control::copies` says who holds the object, which is not the same as who claims it.

## Heads that name what nobody holds {#upgrade_head_check}

Releases 0.5.0 to 0.8.6 could accept a commit that named a CONTROL object no node held. From 0.9.0 such a commit is
refused by name, but a head published before the upgrade may still stand. Once every node is up and
`dagda.store.control_missing` is 0, run the check on one node that has every space open:

```cpp
const auto report = node.check_heads();
if (!report.clean()) {
  for (const auto& one : report.findings) log(one.space, one.id, one.state);
  for (const auto& one : report.not_checked) log(one.space, one.why);
}
```

It reads every standing head of every open space, and the state of an owner that keeps its own, and asks each
member for each object they name. It may run while the node serves: it is background work, and it changes nothing on
any node. It stops when its `std::stop_token` does, or when the node stops.

- **`HeadObjectState::nobody`**: every member answered, twice, and none has a copy that opens. The object is lost
  unless a node outside the membership, or a backup, still has it: put it again from there. Otherwise the value that
  names it must be written again without it.
- **`HeadObjectState::unknown`**: a member was away, silent, or could not read its own copies; `waiting` names them.
  This is not a loss. Run the check again once they answer.
- **`tree_node`**: the object is part of the head's own tree, so what lies under it could not be read and is not in the
  report. `heads_cut_short` counts such heads.
- **`not_checked`**: a space on this node's disk that is not open, or whose heads could not be read, with the reason. A
  space not open is given by its id: open it and run the check again.
- **`spaces` and `heads`**: how many were checked. They count the lease space, which every node opens for itself, beside
  those the host opened.
- **`finished` false**: the run was stopped, and its report is not whole.

`clean()` is true only when the run ended, every space was checked and every object is held. A read of an object that is
reported finds nothing, and says so: it is never answered with something else.
