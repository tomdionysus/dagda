# Every head space feeds the collector: design

Status: accepted by the coordinator for 0.9.0 (2026-12-13), placed after the heal and step 2b. Tests first.

## The hole

The node's own reachability provider reads only register spaces (`node.h:520-522`, `865-869`:
`heads::RegisterReachability` over `heads::RegisterSpaces`). A head space opened through `Context::heads()` with a
value codec of its own (`heads::TreeValues<Value>`, `tree.h:214-238`) reports what each value references to the
space's census, but nothing passes that to the collector. Objects named only there are kept only because nothing
collects them, and they are never reclaimed: growth with no removal, Dagda's fault (the maintainer, 2026-12-10).

## The rule (the coordinator's condition, first)

A space feeds reclaim only once it **declares** that its values report their references. Until it declares it,
everything it claims stays pinned, exactly as today. A space that has not declared must never make its objects look
unreferenced. If it did, turning this on would delete the live forge's packs, whose shard entries report nothing today.

- The declaration is an option of the space, recorded in its head like `RegisterForm`. A node that opens the space
  with a different setting is refused, so no two nodes judge one space differently.
- A register space is declared by construction: its refs are its references.
- For a declared space, the node's own provider unions the space's census (its current heads, all of them while
  more than one stands) into the inventory, with the same protections register spaces have: claims under the
  commit's dot released only by the space's release clock, and tree nodes of a superseded head kept until the grace.
- Ids inside an object's bytes are not seen. A value must name directly every object it keeps alive, so a pack
  entry names the pack index **and** the pack's extents, not just the index whose bytes list them.

## The shape (2026-12-26, Dagda's proposal; no code yet)

Only additions, so a codec that names no CONTROL object compiles and behaves as it does now.

- `TreeReferences` and `TreeRecordShape` each gain, last, `std::vector<ObjectId> control`: the CONTROL objects the value
  names, beside `data`. `TreeRecords` gains `child_control(record)`, returning no id unless overridden, beside
  `child_data(record)`. A spill's records say theirs through `spill_shape`, whose answer is a `TreeRecordShape`.
- Two lists, not one list of ids with kinds: an id named as the wrong kind would otherwise be looked for in the wrong store,
  and the two are counted, claimed and collected apart already.
- The space's own tree nodes are never named by a value; the tree adds them itself.
- **The option is what the build can do; the head alone holds the state** (Ilmarinen, 2026-12-26: a node restarted with the
  option on would otherwise meet a head that says off, and no cluster could be turned on node by node). `values_say_references`
  in the space's options: this build's codec can say them. One commit turns the head on, made by a build that can. From then
  a build that cannot is refused the space by name; one that can opens it on or off. It is never turned off again. No member
  need be present for it: one that was away on an older build is refused when it returns, as any other is.
- **Where the state lies** (read in the code 2026-12-26: a head's bytes and its tree are the owner's codec's, `heads/codec.h`, so
  Dagda can neither write the flag nor walk the values itself). So:
  - `HeadFields` gains, last, `bool values_say_references = false`: the codec reads it from its own state, as it does `policy`. The
    owner's codec writes it so that an older build refuses the head (`UnknownForm`), as the keep-both register head does by its magic.
  - `SpaceSpec` gains `bool values_say_references = false`, the option: this build's codec can say them. No port and no walk from the
    owner: `SpaceSpec::tree` already gives Dagda the shape, whose `node_children` list the DATA, child nodes and named CONTROL of any
    node, and `RegisterReachability` walks by exactly that. The shape gains the answer of `says_all` for a node's records.
  - A head may name objects beside its tree (`Introduced::control`: "CONTROL objects the head names beside its tree's nodes"). In a
    declared space they must be said too: `HeadFields` gains `named_data` and `named_control`. Without that, declaring a space whose
    head names one would free it.
  - Dagda enforces, never the codec. In a mutation: off to on needs the option and no key that cannot say all; on to off is refused.
    In a merge: on if either parent is on; a merge whose result says off is refused as the owner's fault. At open and on accepting a
    peer's head: a head that is on, without the option, is refused by name.
  - How (settled from the code, 2026-12-26, not written yet): the mutation's check stands in `Space::commit_attempts` after `apply`, on
    the next state's fields, and throws `std::runtime_error` (never retried). The keys come from a new `TreeShape::first_unsaid(before,
    after, store, pause)`: with no `before`, every leaf; with one, `diff_nodes`' added leaves, passing over a record whose bytes a removed
    leaf held (it came by a merge, not by this commit). Merge: in `Exchange::reconcile` beside the check of `merge_parents`. A peer's
    head: first in `Space::admit`, before its early return. Open: the constructor, every usable head. Founding a head that is on without
    the option is refused too, at both founding places (`exchange.cpp` 1504, `spaces.cpp` 335).
  - One public helper in `Space` judges a step from one head to the next, used by the mutation, the owner's policy commit
    (`maybe_reconfigure`, which could move the flag as well) and both foundings; a founded tree is checked for values that cannot say all.
    At open nothing is decoded when the option is given, and a head that cannot be decoded is left to the first read, as today; a
    mutation on such a head meets the same refusal.
  - Red tests go in a new `dagda/test/heads_declaration_test.cpp` over `SpaceBed`: the neutral head's note "declared" is the flag, and the
    top bit of `NeutralItem::weight` marks an item that cannot say all.
  - **One provider, not two** (settled from the code, 2026-12-26, in place of "the new provider takes every other declared space"):
    `RegisterReachability` takes declared spaces beside the register spaces. The stamp, the release head, the lowest clock across spaces and
    the kept author proofs are the same for both, and two providers would each have to withhold what the other lists. Only two
    things differ: what a head names (a register map, or the space's tree by its shape) and what proves a peer's author. A space
    counts as declared while every usable head says so and none holds a value that cannot say all; until then its authors stay
    withheld, as every tree space's are today (`listed_elsewhere`).
  - **A peer's author in a declared space.** A register names the node that wrote it, which proves the author is no node's id; a value
    of an owner's own does not, so nothing in its commits proves a peer's author and the peer's garbage would wait for ever. Each member's
    answer (the one asked before a sooner removal) also says which authors of the space are its own, from its author records; that is
    kept with the proofs. Until the answer exists only this node's own claims are released, which is safe and not enough: a
    test of its own, red first, two nodes, the peer's replaced object goes.
  - **The CONTROL epoch (written 2026-12-26, `a21adc470` on feature/space-references; not compiled or run).** Before it
    `RegisterReachability::control_epoch` answered none, so without an owner no CONTROL was ever swept. The sweep removes an object only in a later epoch than the one it was first seen
    unreferenced in, and an epoch that moved only with the heads would keep a quiet space's garbage for ever. So the spaces' epoch moves
    when the stamp moves and also when a retry window has passed, on the node's time source. What a running commit staged is
    kept by its age (a put renews it, and removal asks for the whole grace) until holds arrive, which keep it by name. That
    rests on a put of an object already in a pack renewing its age, and it does: `LocalStore::put_impl` appends a touch record with
    the time (`local_store.cpp` 996-1003), and `AReaffirmedObjectKeepsItsAgeAcrossCompactionAndRestart` and
    `AgesFollowTheWallClockAndATouch` test it. A tree build does not put a node it finds already held (read
    2026-12-26): see the gap under the hold.
    Where an owner has an epoch, the owner's stands, as now. As built: the epoch exists while any register or declared space is
    open and the node gave a time source (the pass's); the window is `CollectorOptions::retry_window`; with no space open there is none.
  - **What the stamp counts, and what an unsaid value does (from the code, 2026-12-26).** The stamp, `registers_behind`, the count of
    open spaces and `by_claims` go by the heads' flag alone (`values_say_references` on every usable head), which costs no walk: they are asked
    before every delete and from any thread. A value that cannot say all is found by the provider, on the collector's
    thread, its answer kept by head; while a usable head holds one, every author that space lists is clocked at zero. That is
    enough: with no owner DATA is removed only where a claim was released here (`data_sweepable`), so what it claims stays.
  - **CONTROL needs the same guard before it gets an epoch.** `control_gc_step` has no `data_sweepable`: with an epoch and no owner it
    would remove, after the grace, any CONTROL no claim here names: an undeclared space's, or a host's own put. So with no
    owner CONTROL too is removed only where a claim on it was released here. Forced test, red first: with a declared space open,
    CONTROL put by a host with no claim, and an undeclared space's, both stay past the grace.
    Written with the epoch: `CollectorOptions::control_sweepable`, asked where the sweep asks for claims and again at the deletion.
    The test fails before the epoch only because nothing is collected, so the guard is proven by a third tree: the epoch
    without the guard, where the host's own object and the undeclared space's must go.
- **A value may say that it cannot name everything.** `TreeRecordShape` gains, last, `bool says_all = true` (2026-12-26, in place of
  `TreeValues::says_all(value)`: Dagda holds only the untyped shape, and the answer must come from the stored bytes). Turning
  the head on is refused, naming the first such key. After it is on, a commit that writes such a value is refused; one that
  arrives by a merge is not (a merge never fails for its data), and while any standing head holds one the space counts as
  undeclared: all it claims stays pinned, its status names the key, and rewriting the value ends that. The answer is kept
  with the census of each tree node, so asking it is not a walk.
- **A hold, for a running reader or writer.** An operation opens one on the space and drops it at its end (its destructor
  does). It holds what the head it was opened on names, and every id put or fetched under it, both kinds. It is this node's
  memory alone: no message to take one, and a restart ends it with the operation it was for. Asked whether it holds a
  reference, a member counts its holds; the same node's own sweeps skip what they hold, DATA and CONTROL.
  - Why a writer needs it and no window does: a writer is told X is already stored; the value that named X is replaced a
    minute later; the window runs out; the writer's commit then names an object that is gone. The put was before the
    replacement, so the age it renewed says nothing.
  - An object put again after its last value was replaced counts as never named: the whole grace.
  - A commit made under a hold keeps it, whatever the caller does with its own handle, until the commit has landed or can no
    longer land: a commit past its caller's deadline may still land (Ilmarinen, 2026-12-26).
  - **The gap in a tree build (read 2026-12-26, nothing run).** Outside replay the commit's node store returns at once for a node this node
    holds (`control_node_store.cpp` 25), so its age is not renewed. The commit's claim does cover such nodes, as it claims
    every node of the changed part (`Space::claim`), but only once the tree is built. Between the two, a node whose last claim was
    released and whose grace has run can be swept. So the commit's node store holds each id before it asks whether it is here.
    **Read 2026-12-26 (nothing run): a claim on an id gone by then does not refuse the commit.** `DistributedStore::retain_control`
    (`distributed_store.cpp` 4292-4301) asks the peers for it, then drops an id nobody supplies and puts it in `not_local`; with every
    id dropped it still answers `held_here = true`. The form the barrier calls (4258) gives back `held_here` alone, so `Space::claim`
    never learns of it and the commit lands naming a node that is gone. Two mends:
    1. the hold, taken before `has`, so that a node cannot go between the two;
    2. the claim says which ids were not local, and a mutation with a node of its own changed tree among them is refused as not
       ready, before it is accepted; the retry builds the tree again and puts the node. An id the host named (`Introduced::control`) may be
       held elsewhere and is not refused by this rule.
    Forced test 11f has both cases: the sweep between the two with the hold, and a node taken away under the claim. To settle in the
    code: a merge, whose other head's nodes may be on another node only; it must not hold up a read, so it would set that head aside.
  - **Replaced before the space was declared** (Ilmarinen's need, 2026-12-26; accepted by LDC; read in 0.7.0's code 2026-12-26, see below): the
    space's own claim for the commit that introduced the object is the record that it was named, when the head's clock covers
    that commit's dot. The declaration ends that claim; if no standing value names the object, its value was replaced, and it
    waits only the window, counted from the declaring commit, with every member's answer as for any other. A claim that is not
    settled (below), or a host's own claim with no commit behind it, proves nothing: the whole grace.
    - *What 0.7.0's code shows (read, nothing run).* The claims stand: CONTROL claims are released only past `control_gate`, which
      needs a reachability provider, and none is registered on the forge. A claim keeps, per object and author, the highest
      sequence only, and names no space.
    - *Which space:* from 0.5.1 a space directory with no author record takes a fresh random author, and that author is one space's own. A
      claim under a node id may be any of that node's spaces: whole grace. Only an author proven the space's own counts.
    - *Which commit, and whether it landed:* not provable from the claim. It is written before the commit lands
      (`space.cpp` 455-461 at 0.7.0), and a commit that failed at N is covered as soon as N+1 lands, a clock being one number per
      author. History, which could tell, is cut. So "covered" proves **settled**: landed and seen here, or never to land.
    - *The rule (LDC accepted it instead of "landed", 2026-12-26):* else 30 days, only where the claim's dot is covered by the clock of every standing head, under an author
      proven the space's own. Settled is what safety needs: no unseen commit of that dot can still name the object. A host that
      stages again claims again under a new dot, or holds; at worst its commit is refused by name, never a dangling reference.
    - *The gap in "settled": merges.* Commits are serial under the mutation lock, so a covered commit is over. A merge is not: see
      forced test 11e. Claims older builds left are safe from it, as every node restarts into this build and no merge outlives its
      process, except one a peer already took, which is then a head and must itself be covered. This build's merges need the hold.
    - *The forge (Ilmarinen's records, not its stores):* its spaces were first made by a build holding the 0.5.1 author change, the
      fourth node's when it joined on 2026-12-19/20. So no claim should be under a node id; the rehearsal on a copy checks every
      space's author record before anything takes the short window.
  - DATA on other nodes is kept by the grace, not by the hold: the shorter wait is for CONTROL only, and only it asks the members.
- `references()` and `shape()` must agree for the same value; a commit whose value says one and whose leaf reads as the
  other is refused, so that a codec's mistake is found at the write and not by the collector.

## Forced tests (red before, green after)

1. An undeclared space holding claimed DATA and CONTROL; the collector runs past `garbage_grace`; every byte survives.
2. A declared space whose value stops naming an object (a withdraw); past the grace the object is freed on every
   node, and kept until then (a reader of the old head within the grace reads it).
3. A declared space opened elsewhere as undeclared is refused, saying what the head records.
4. Two heads standing in a declared space: what either names stays.
5. A declared space's value names a CONTROL object, inline, in a child record and in a spill: it survives the grace; the
   value stops naming it and it goes. With the CONTROL list ignored, the first half fails.
6. A value that cannot name everything: turning the head on is refused, naming its key; arriving by a merge after it is on,
   nothing the space claims is collected until it is rewritten, and then what is unnamed goes.
7. A reader's hold on a replaced head, on another member, past the window: the CONTROL object stays; the hold dropped, it goes.
8. A writer under a hold puts bytes already stored, their value is replaced, the window passes: its commit finds them there.
   Without the hold the case fails. The same bytes put after the replacement, no hold: kept for the whole grace.
   That last for a loose copy, a packed one, and a node that holds a copy and that the put did not reach.
   And the late commit: the caller times out and drops its hold, the objects come due, the commit lands: all it names is there.
9. A cluster turned on node by node: builds that can and cannot, the head off; on; then the one that cannot is refused by name.
10. A codec whose `references()` and `shape()` differ over a CONTROL id: the commit is refused, naming the key.
11. Objects replaced before the declaration, their claim settled: they go after the window from the declaring commit once every
    member answered; a reader still holding the old value is told "gone, read again". And, each its own case (LDC, 2026-12-26):
    a. commit N fails and N+1 lands: N's object goes early only once every standing head's clock covers the claim;
    b. a claim under a node id keeps the 30 days;
    c. a space with a head that has not covered the claim keeps it;
    d. a host staging the object again after the claim gets a new claim or a hold, or its commit is refused by name; never a
       reference to an object that is gone.
    e. a merge still being made counts as in flight: its claim's number is taken without the mutation lock (`exchange.cpp`
       `reconcile`, a read's merge), so a commit at the next number can land and cover it before the merge is published. What the
       merge introduces is held until it is published or given up, whatever the clock covers.

    f. (8 again, in a build) a commit's tree build finds a node already held, its last claim released and its grace run; the sweep runs
       before the commit claims: the node stays and the commit lands.

12. **Collection runs continuously, in bounded pieces** (LDC, 2026-12-26: "an explicit tested property of step 7 ... not only
    in occasional rounds"). What makes something collectable (a head landing, a clock coming to cover, a member's answer or
    retirement, a hold dropped, a window passing) makes a piece of work due at once; no piece waits for a round's turn. A piece
    is bounded in objects looked at and removed, keeps its place, and gives way to user access between pieces, never below the
    share kept for background work. CONTROL's compaction is one of those pieces. On stepped time, each red first:
    a. an object that becomes collectable just after a round ended goes without the round's interval passing;
    b. a backlog many pieces long is worked through piece after piece, each within its bound, with user calls served between;
    c. under user load that never stops, pieces still run and the backlog falls;
    d. one space whose member has not answered keeps its own objects, and the other spaces' pieces go on;
    e. with nothing collectable, no piece runs and nothing polls;
    f. a restart in the middle goes on, and does not begin the whole backlog again.

## Dependants (swept 2026-12-13, read only)

| Dependant | Objects named outside register refs | Today | What it does |
|---|---|---|---|
| Ilmarinen (develop 2a4dd37) | Shard space (`repo/shard.cpp:61-99`, `references()` returns `{}` at :81-85): pack index, midx, reach index (CONTROL); LFS pieces (DATA); pack extents listed only inside the pack index's bytes (`git/pack_index.cpp:69-97`) | Held by each commit's `introduced()` claim (`shard.cpp:426-444`) alone; it makes no `ControlClaims` of its own (Ilmarinen, 2026-12-26; the sweep of 2026-12-13 said it did) | Fills `references()` with the index, midx, reach index, LFS pieces and every pack extent directly; rewrites each present pack's old entry with its extents as child records (an old entry names only the index; `says_all` is false for it); then declares; Its 0.2.0. |
| Macha (feature/stack-config 585622f3) | Its own metadata replica, not a Dagda head space: extents, namespace nodes, tombstone batches, catalogue shards | Its own `ReachabilityProvider` (`src/ledger/macha_reachability.hpp:46-73`), registered per domain | Nothing: the union keeps what either provider names. |
| Tir ML | Chunk ids in `ChunkedRecord` bytes, every one also in refs; every v1 `LatestRecord` put also named its id in refs (0f5d833 to 4b5f4bc, the coordinator) | Register refs | Nothing. |
| Aonbharr | Content and gzip ids, every one in refs | Register refs | Nothing. |
| Mimir (feature/checkpoints) | Checkpoint DATA named in refs | Register refs | Nothing. |
| Manannan, Lugh | No objects | | Nothing. |
| Lir | Does not use Dagda | | Nothing. |

No dependant other than Ilmarinen has a non-register head space. Because the rule protects an undeclared space,
turning this on changes nothing for anyone until Ilmarinen declares.
