# P0: a holder with no word on what is referenced frees nothing

Status: **open, P0, held for the maintainer (2026-12-21).** Reading only. No fix is chosen and nothing is
built until the maintainer has seen the two readings below and chosen. The maintainer's words: "That's a
fundamental part of functionality", "You've built me a boat with no bottom."

## The hole

A node frees an object only when something tells it what is still referenced: an owner's reachability
provider (Macha's catalogue) or the register spaces open on that node. A node that holds DATA with neither
has no word, and the safety rule ("nothing destructive without an owner's or a register space's word",
`node.cpp:883`) makes it keep everything, for ever:

- The collector skips every pass: `Node::gc_pass_locked` returns when `reachability_present_locked()` is false
  (`node.cpp:882-890`; reachability is an owner or an open register space, `:912`), drops the collector and
  logs "no reachability provider registered ... the collector removes nothing". No sightings, no sweep, no grace.
- An explicit remove keeps every copy: `remove_here` takes the published inventory and with none every
  object is `kept_referenced` (`store/remove.cpp:77`, `:91`).
- Repair moves nothing there either: `repair_step` returns with no inventory (`distributed_store.cpp:4640`).

Nothing is wrongly deleted. Nothing is deleted at all: disk grows without limit, and a deleted object (a
deleted mail message) is never deleted on that node. It breaks "Dagda runs the GC always" (Decisions).

Found 2026-12-21 through the coordinator's split case (a minority node with no inventory keeps its copy:
`SimStore.NodesCutOffTogetherCopyNothingDeletedToTheMajority`, feature/return-pushback 726556647, node 4).

## Who it reaches

- **Macha: not affected.** Every node registers its owner at start, before maintenance
  (`../macha/src/service/node_services.cpp:274`).
- **Mimir: affected.** It opens its checkpoint space on first use (`mimir/cluster/dagda_checkpoint_store.cpp:64-81`)
  and configures a DATA pool (`tools/mimir_node.cpp:336`): a node frees nothing until that first call, never if it
  makes none.
- **Anghammarad, Ilmarinen: to be confirmed by their sessions.** Each has a DATA pool and opens register spaces
  (`anghammarad/node/dagda_mail_store.cpp:50-61`, `ilmarinen/directory/directory.cpp:94`); whether every node
  with a pool opens them at start was not established.
- **Every non-Macha node after a restart:** frees nothing until its hosted systems reopen their spaces
  (`docs/guide/registers.md` says a node starts with none open). A delay, unless they open none.
- **A storage-only node:** never frees.
- Not established: whether any live deployment runs such a node. No live node was looked at.

## How it got this far (the maintainer asked)

1. **Only safety was tested, never liveness.** Every collection test asks whether anything referenced is
   freed. None asks whether a deleted object leaves every holder, on every kind of node. One test pins the
   failure as correct: `NodeMaintenance.WithNoProviderTheCollectorRemovesNothingAndSaysSo` (capability C3,
   `2026-11-10-dagda-capabilities.md:292`).
2. **An inherited assumption, never stated.** In Macha every node has an owner. Generalising moved the word
   to "whatever register spaces are open here" (0.8.1) and nobody asked what a node with none does.
3. **The fixtures hid it:** nearly every multi-node test opens the space on every node.
4. **Two warnings were filed as separate patches:** head spaces that feed the collector nothing
   (`2026-12-13-space-reachability.md`) and CONTROL never swept with no owner (Decisions, 2026-12-16). They
   are this gap from two sides.

## What the design promised

- `docs/principles-and-laws.md:22-24`: "... copies are repaired, heads merge alike on every node, and the
  collector frees what nothing names."
- `docs/principles-and-laws.md:126-127`: "A delete is answered as foreground work, and what it leaves the
  collector frees later."
- Decisions, "Dagda runs the GC always; no client of Dagda ever runs its own collector" (the maintainer,
  2026-12-07).
- `docs/guide/registers.md:35-41`: covers spaces open with no owner; says nothing of no space and no owner.
- `../dannan/TODO/2026-11-02-dannan-plan.md:134-136`: claims are (origin, sequence) dots per object; "GC keeps
  Macha's two sweeps ... and the rule that a physical copy with any local claim is untouchable. Deletion is
  reachability-safe and lazily durable." `:294`: "Reachability of data follows placement."

## Rejected

- **A per-domain catalogue of register spaces that every DATA node opens** (my proposal, sent to the coordinator
  before the maintainer saw it). Rejected by the maintainer, 2026-12-21: "You want every node in the cluster to
  hold a reference to every object everywhere?" It makes every node replicate every space's heads: it grows
  with the whole cluster and throws placement away. **Do not propose it again, in any form that gives a node a
  domain-wide view.**
- **A timeout sweep** (free what has gone unclaimed past the grace): frees on a guess, not on the spaces' word.

## The constraint for any fix

Freeing follows placement. Only an object's holders need to know whether it is still referenced, and each
holder carries only what refers to its own objects. No node needs a view of the domain.

## Hypothesis, not confirmed

Claims already work this way: a commit that names an object claims it on the object's holders, a dot stored
there, and a copy with any claim is untouchable. So a holder could free a copy once every claim on it is
released and the grace has passed, with no inventory and no space open. What is not known is the release
side: releases seem to be decided by the collector on nodes with the space open (`release_observed` against
the space's release clock) and may never reach a holder without it, which would be why such a holder cannot
tell "every claim released" from "a claim not yet arrived".

## Resume here (evaluation in progress, 2026-12-21, reading only)

The maintainer asked for an evaluation and the deep fix ("good, not fast or cheap"). Step 1's trace is
part done; the facts so far, all at feature/upgrade-check 0656f303c:

- **Two ways to know what is referenced, only one finished.** The collector frees by a local trace: an
  inventory of everything the owner or the open spaces name (`ledger/collector.cpp:113-143`, `:207-277`),
  which only a node holding the roots can build. Claims are the other way, a reference list kept on the
  object's holders: per object and origin, the highest add and the highest remove context
  (`ledger/retention.h:52-59`, `retention.cpp:152-199`), an observed-remove set that joins by maximum.
  The list has adds that travel and no release that does.
- **Adds travel, to some holders only.** A commit claims DATA on up to `write_copies` present holders
  (`store/distributed_store.cpp:3175-3289`, `floor` at `:3184`); a holder that is away is not claimed on,
  "its own head and the deletion grace protect its copy" (`:3182-3183`): Macha's assumption in a comment.
  So a holder can hold a referenced copy under no claim at all. CONTROL claims short of their scope are
  owed and paid on return (`:3424-3456`, `ControlDebt::Kind::claim`); DATA claims are not.
- **Releases do not travel, except by the instant delete.** `release_unreferenced` runs only in the
  collector against the node's own release horizon (`collector.cpp:229-233`, `retention.cpp:402-435`),
  so only where the space is open. The instant delete sends the caller's observed clock to every node
  present (`distributed_store.cpp:3489-3591`, `remove_objects`); a node away then is never told
  (`:3577-3588`, "nothing is known").
- **A holder with no word already takes the release and then stops.** `remove_here` releases the claims
  first (`store/remove.cpp:72`) and only then keeps the copy for want of an inventory (`:84`). The
  no-owner sweep rule exists: free only what was claimed here and is fully released
  (`node.cpp:774-780`, `collector.h:58-61`). But the collector is not run at all with no owner and no
  space (`node.cpp:834-843`), so the released copy stays.
- **Owner-less mode never frees a never-claimed copy** (`data_sweepable` needs a remove context): an
  orphan put, a copy past `write_copies`, a copy on a holder that was away when the commit claimed.
- A claim does not say which space made it (`docs/guide/registers.md:39-41`), which is why release
  clocks are withheld across spaces (`heads/register_reachability.h:41-51`) and why a holder cannot ask
  anyone whether a claim still stands.

- **The peers' share of a claim is best effort.** A commit's claims for the other holders sit in an
  in-memory queue, bounded by bytes with the oldest dropped (`heads/space.cpp:840-849`), tried once and
  logged at debug when a peer fails (`heads/exchange.cpp:1667-1677`), lost on a restart. Only CONTROL
  claims short of their scope are owed durably (`distributed_store.cpp:3439-3456`).
- **The claim walk goes one way.** It restores a missing object for a claim held here
  (`ledger/claim_walk.cpp:14-41`); nothing gives a claim to a copy that has none. A copy made by repair
  or by `replicate_all` carries no claim as far as read (`distributed_store.cpp:3684-3695`; the repair
  push still to confirm).
- CONTROL objects are offered to every node known and owed until all hold them
  (`distributed_store.cpp:3355-3386`), so a node with no space open holds them too; with no owner there is
  no control epoch and CONTROL is never swept. To confirm in the audit as a fourth gap.

## The evaluation (2026-12-21, put to the maintainer, who chose: see "Chosen")

**The fault is the model, not the gate.** A claim was built as a write barrier for a local trace: it
protects an object from the put until the node's own head names it, and it is lowered by that same
node's trace (`release_unreferenced` joins the node's claims with the node's inventory). That is whole
on Macha, where every node holds the one space. In Dagda where an object is held and where its space is
open are independent, so on a holder without the space the barrier is raised by the committer and never
lowered by anyone. Three gaps follow, one cause:

1. **No owner and no space open: the collector does not run** (the P0 as filed).
2. **Releases reach only nodes with the space open**, or nodes present at an instant delete. Lifting the
   gate alone frees only what an instant delete released on a holder that was present.
3. **A copy with no claim is never freed on any node without an owner** (dead puts, copies made after the
   commit, holders away at the claim), by the rule that makes the no-owner sweep safe.

**The deep fix: holders keep the references, spaces say when they end.** Whether an object is referenced
is a fact about the object, kept with the object on its holders as a complete reference set; a space is
the only thing that can say a reference ended, and a holder the only thing that frees. In parts:

- **A claim names its space.** (space, author, sequence); a release is (space, clock) and touches only
  that space's claims. The abstentions across spaces and the "authors proven a space's own" rule go.
- **Every holder sweeps on its own reference set, always.** No provider gate. Claimed, every claim
  released, grace passed: freed. A node that also has an inventory keeps it as a second check.
- **The holder asks (the audit).** For its claims in space S it asks a node advertising S, in pages of
  its own ids; that node answers from its inventory at its sole accepted head, with that head's clock,
  under the rules the local release keeps today (complete, not built this pass, several heads abstain).
  The holder applies the answer as an observed remove. This is `release_unreferenced` with its two
  halves on two nodes. No space node open: keep and ask again. The space node keeps no state for it.
- **The instant delete stays the prompt path**, deciding by the reference set where there is no
  inventory.
- **Reference sets travel with the object.** A copy made by repair or replication carries the source's
  set; members of an object's replication set reconcile sets when they reconcile presence; both join by
  maximum, adds and remove contexts alike. A holder away at a delete learns of it on return from its
  set, or from the audit if the set has forgotten. This answers "tombstones to absent members".
- **A copy with no reference at all** is freed only on evidence: past the orphan grace, and every node of
  the roster has answered that it holds no reference to it (a node gone for good is retired, which
  changes who must answer).
- **A space that ends says so**, and the nodes that held it answer the audit with "ended": its claims
  are released. How a space ends today is not yet read.

Not proposed: space nodes pushing releases with a durable debt per absent holder (state on the wrong
side, growing with absence, and it needs a tree diff to find candidates); any view of a space on a
holder; any free on elapsed time for an object a space has named.

**Stages, each red before green:** 0, the liveness audit and the matrix of failing tests (owner; spaces
open; neither; restarted before the hosts reopen; storage-only; away at the event; outside the set).
1, the holder sweep with no gate (no format change). 2, the space in the claim and the audit (layout and
contract change; one migration if it rides layout v20). 3, sets travel and reconcile, the unclaimed rule.
4, CONTROL and the space's end.

**Not verified:** the repair push carrying no claim; CONTROL never swept without an owner; how a space
ends; whether the hosted systems can name the space at every claim site; audit traffic at scale (a
"nothing ended since generation G" short answer is the obvious saving, to be measured).

## Chosen (the maintainer, 2026-12-21, by question and answer)

1. **Direction: holders keep the references, spaces say when they end**, the whole design above, all five
   stages. Not stage 1 alone, not a push with debts.
2. **A copy no claim ever named** is freed past the orphan grace once **every node present** has answered
   that it holds no reference to it (not every node of the roster, as recommended). A node that is away
   and holds the only claim keeps its own copy; the others copy from it again on its return.
3. **The space in the claim rides layout v20 in 0.9.0**: one migration. 0.9.0 waits for stages 1 and 2 at
   least.
4. **The coordinator is told the rejection, the gaps and the chosen design**, so Mimir, Anghammarad and
   Ilmarinen stop designing round it. Sent 2026-12-21.

The reading-only hold is over. Tests first, red before green, a stage at a time.

## The liveness audit (step 2, 2026-12-21; by a reading agent, five findings checked by hand and all held)

Configurations: (a) owner registered; (b) no owner, the space open on the node; (c) neither; (d) restarted
before the hosts reopen their spaces; (e) storage-only; (f) away at the event, returned later. Tests are
in `dagda/test/`.

| Promise | Proven in | No test in | Pinned as correct, and wrong |
|---|---|---|---|
| Unreferenced DATA freed on every holder | a, b | c, d, e, f | `node_maintenance_test.cpp:107` (kept, gc skipped), `:1549`; `store_remove_test.cpp:251` |
| An orphan DATA object freed | a | b, c, d, e, f | `node_maintenance_test.cpp:444` (`:492`, `:498`, kept 60 days) |
| Unreferenced CONTROL swept | a (unit) | b to f | `ledger_collector_test.cpp:394` (no epoch removes none) |
| A release reaches every holder, record pruned | a; b release only | c, e prune; d; f | |
| Tombstones dropped | a (unit) | b to f | |
| Repair restores the copy count | a; c for a claimed copy; f | b, d, e | |
| Owed copies and CONTROL debts paid | c, f | forgetting, anywhere | |
| A lease released or taken | b, f | takeover after a restart | |
| Set-aside heads dropped | unit only | every Node-level case | |
| Sightings pruned | a | b to f | |

Facts the audit settled, read in code:

- **CONTROL is never removed without an owner.** `control_gc_step` returns without an epoch
  (`ledger/collector.cpp:306-307`); only an owner gives one (`ledger/union_reachability.cpp:135`); register
  spaces answer none (`heads/register_reachability.cpp:294`). The fourth gap is confirmed.
- **No claim travels with a copy.** `put_on` encodes no claim (`store/distributed_store.cpp:1582-1584`);
  `replicate_all`, the repair push (`:4338-4340`), owed copies (`:2155`) and catch-up (`:2098`) all use it;
  the only write of a peer's claim is the `retain_objects` handler (`store/storage_server.cpp:430-445`).
- **A register space cannot be ended.** `RegisterSpaces` has `try_add`, `find`, `snapshot`
  (`heads/register_spaces.h:39-43`); nothing closes or drops one, and the map is memory only (`:47`).
- **Claim records and sightings are pruned only by the collector** (`collector.cpp:200`, `:273`, `:357`), so
  where it does not run they are never pruned.
- Repair returns with no inventory for an unclaimed object (`distributed_store.cpp:4067-4071`).
- Inferred, not read: a debt owed to a member that never returns is never forgotten (`:2134-2137`).

Not determined: repair under register-space inventories in the SimStore cases; lease tombstone sweeps;
any test of owed-debt forgetting; the callers of `erase_all`; the disabled DeleteStress cases.

## Who holds DATA without a space (the coordinator, 2026-12-21, from each project's own reading)

- **Anghammarad:** every node has a DATA pool and opens spaces only if web is configured, after the store
  opens. A web-less node is allowed by its settings and deployed nowhere. Also the start window, and a
  failed open that leaves the store up until stop.
- **Ilmarinen:** the directory space opens at every start, within 60 s or the process exits; shard spaces
  after. No node holds DATA without a space except in the start window.
- **Mimir:** a lazy checkpoint open, so a node holds DATA with no space until one is first used.
- Each was asked to answer directly on whether it ends spaces. All three answered (2026-12-21, each from
  its own reading of its code, nothing run): **none ends a space today.**
  - **Anghammarad:** a fixed set of five spaces, one open site; no call ends one. References ride only on
    register puts into one named space, so each already has a space to name. Objects are written first
    and referenced by a later commit. Planned, not built: its one-node agreement space would be retired
    when the store runs across nodes (it holds no object references); lowering the mail-space count would
    be a migration that could leave a space to end (those hold references; nothing plans it).
  - **Mimir:** on an unmerged branch only, so no released Mimir is affected. One space, opened on the
    first checkpoint write or a restore; a restarted node that has caught up and sees no changed shard
    holds its old DATA with the space unopened, with no upper bound. One claim site, a register put with
    references, where the space id is to hand. It never removes a key.
  - **Ilmarinen:** two open sites (the directory space, one heads space per shard); the shard count is
    fixed at init. A stopping node only stops the store, which must not be read as a space ending. One
    explicit claim site outside the tests (a CONTROL claim, every node). After a start only the directory
    space is open for a while: "a space is open" must never be read as "all references are known".
- What this settles: a space's end (stage 4) is needed by nobody today, and stays in the design as the
  only way a space's claims are ever released wholesale. Every claim site named can already name its
  space, so stage 2's contract change costs the hosted systems one argument each. In all three an object
  is written before the commit that references it, so the unclaimed-copy rule (stage 3) is the ordinary
  path of a failed commit, not a corner.

So configuration (d), the start window, reaches all three; (c) reaches Mimir and an Anghammarad node with
no web; (e) is nobody's deployment today and still a promise of the store.

## Stage 0, next: the failing tests

Each written for what the design requires, run red, before any code of its stage. Branch
`feature/holder-sweep` off `develop` (70a6b2cb8), worktree `build/wt-holder`. Tests 1 and 2 are written (`dagda/test/node_maintenance_test.cpp`:
`NodeMaintenance.ADeletedObjectLeavesAHolderWithNoOwnerAndNoSpaceOpen` and
`...ADeletedObjectLeavesAHolderRestartedBeforeAnySpaceIsReopened`, two nodes, two copies, one object
deleted and one still claimed); committed as f45695cec, since split, as said below. They must be seen red before any stage 1 code.

1. An ordinary delete, a holder with no owner and no space open: its copy goes (configurations c, e).
2. The same holder restarted, before any host reopens a space (d).
3. A holder away at the delete, returned (f): it learns of the release and frees.
4. A claimed copy on a holder without the space, the reference ended by a commit, no instant delete: the
   holder asks and frees (stage 2).
5. A copy made by repair after the commit carries the claim; freed with the others (stage 3).
6. A dead put on a node with no owner: freed once every node present answers none (stage 3).
7. CONTROL swept with no owner (stage 4).
8. Node 4 drops its copy in `SimStore.NodesCutOffTogetherCopyNothingDeletedToTheMajority`.
9. The safety duals: a re-reference racing the release, several heads, one object in two spaces, one
   author in two spaces, a claim arriving after its release.

The three tests that pin the failure (`node_maintenance_test.cpp:107`, `:444`, `store_remove_test.cpp:251`,
and `ledger_collector_test.cpp:394` at stage 4) are rewritten to the requirement at the stage that changes
them, never deleted.

## Stage 2, the contract and the formats (exact form, 2026-12-21, from reading the code; nothing built; sent to the coordinator, Mimir, Anghammarad and Ilmarinen for objections)

**Settled by the maintainer, 2026-12-21: the recommended form below, in 0.9.0; and 0.9.0 waits for stage 3.** The conflict as it was put: Choice 3 says the claim's space rides layout v20 in 0.9.0. The
v20 plan has only the *prepare* in 0.9.0; the *cut*, where formats change, is forced into a later release. So a claim
format that waits for v20 is not in 0.9.0, and the P0 would ship unfixed past stage 1. The question as asked missed it.
- **Recommended:** the space enters the claims in 0.9.0 as an addition to v19: a new journal operation and trie record in
  the claims ledger (node-local, rewritten by an ordinary checkpoint), a new message number, an old reader refusing them
  by name as it does today (`SealedJournal::Refused`). No object is rewritten and no `dagda-migrate` run is added; the cut
  carries the tagged claims through its map. Still one migration. Cost: no downgrade below 0.9.0 once a tagged claim is
  written.
- The alternative: stage 2 waits for the cut's release, and 0.9.0 has stage 1 alone.

**The claim.** Keyed by (space, author) with a sequence; the clock of a release is one space's. Two spaces of one author
number independently, which is why the abstentions exist today (`register_reachability.cpp:268-307`); with the key they go.

**The calls (contract 9, all additions; exact form, 2026-12-21).** `contract::SpaceName` is a struct holding the name the host
opened the space with, so no overload is ambiguous; inside, a claim carries `space_id(domain, name)`.
- `Claims::retain(type, ids, SpaceName space, dot, writer, deadline, executor, done, scope)` and its blocking form.
- `Claims::retain_data_here(ids, SpaceName space, dot)`.
- `Objects::remove(ids, SpaceName space, observed, writer, deadline, executor, done)` and its blocking form: `observed` is
  that space's clock, and only that space's claims are released.
- An empty name throws std::invalid_argument. `retain` for a space not open on this node claims nothing and its `why` says
  so: a name nobody opens would hold for ever.
- `RemovedObject` gains `spaces`, one id beside each entry of `claims`, all zero for an untagged claim.
- A register put with references, and every commit's own claims, are tagged by Dagda: a host changes nothing for those.
- `contract::owner_space()` is the register owner's (Macha's) one space, released by its provider.
- The old forms stay, deprecated, and make or release **untagged** claims only.

**On disk (an addition to v19, claims ledger only).** Journal operations 4 (add: class, space 32, then as operation 1) and 5
(release: the same, then as 2); a prune is unchanged. A trie record with a tagged claim starts u16 0xFFFF, u8 1, u8 whether any
claim stands, the untagged state in today's encoding, then u16 n and n times (space 32, state). A record with none keeps today's
bytes. 0.8.6 refuses the operation and the record by name, and its `claimed()` reads 0xFFFF as claimed, so it can free nothing.
The owed CONTROL debt's dot carries the space too.

**On the wire.** From 800, 784 to 798 being the heads': 800 retain_in_space, 801 remove_in_space, 802 its reply, 803
audit_space, 804 its reply, 805 vouch_claims. Types 544 and 769 stay and mean untagged. A peer that does not know 800 is sent
544, so a cluster upgraded node by node goes on committing; that claim is untagged there until its author vouches. A peer that
does not know 801 is not sent 769 in its place (it would release another space's claims): the evidence names it as not asked.

**The audit.** A holder asks one node advertising the space: space, class, up to a page of its own ids. The answer is either
the clock of the sole accepted head with which of those ids it names, or why it cannot say (space not open, several
heads, inventory incomplete or behind). The holder applies it with `release_observed` for that space only: a claim the
clock has not seen survives. No answer changes nothing. "Not open" is never "ended".

**Claims already on disk (untagged).** The holder cannot know their space, and asking every space would be the rejected
domain-wide view. The claim's *author* vouches: it re-claims, tagged, what its spaces refer to, then sends each holder
vouch_claims, and the holder drops that author's untagged claims.
- Only when every space directory the author holds is open. A space opened late (Mimir) or never holds the vouch back, safely.
- A process that has called an old form never vouches; one that has vouched refuses an old form, with `why`. Otherwise a claim
  made by an old form ahead of its commit could be dropped.
- The drop leaves no tombstone, so an untagged claim that arrives late is held, not refused: the safe direction.
- Until then today's rule stands for them. **Open:** an author that never returns; how a node knows it has opened every
  space it holds without the sealed name record that comes with v20 (its directories are named by id, and the ids of the open
  spaces are known, so comparing the two may be enough: to check in the code).

**After the hosts' and the coordinator's answers (2026-12-21; all by reading).** The contract fits Mimir, Anghammarad and Ilmarinen.
None calls `remove` or `retain_data_here`; only Ilmarinen calls `retain` (one site, name and dot to hand). The coordinator has accepted
all of the below. Settled for the code:
- **An author retired for good** (must be in 0.9.0; the coordinator). Its untagged claims drop once **every remaining agreed member**
  has vouched, each vouch made after the retirement. Not "every member that holds them", as was suggested: a holder without the
  space vouches trivially, so where only such nodes hold an object the retired author committed, that rule frees live data.
  The vouch therefore re-claims all its spaces' heads refer to, whoever wrote it, under the dot that head's clock has for the author.
  Needs Dannan 0.16.0's agreed roster. A member away holds it back.
- **A space directory no host opens** holds the vouch back. First check whether Dagda can read such a directory's head itself, by
  its id, and vouch without the host. Otherwise an explicit, logged operator step, two different ones: *drop this node's
  replica* of a space, allowed only while a peer has it open with a head that has seen all this one has; and *end the space*
  (stage 4), refused while any peer advertises it or any agreed member is away. Real case: `ang.queue` on a node no longer an MX.
- **retain for a space not open** completes with `finished` false, every id in `unheld`, and `why`; `retain_data_here` returns every id.
- **The audit answers only from a majority view** (Anghammarad): the answering node must reach most of the agreed members and have caught up
  since it last could not; otherwise "cannot say". Cost: a cluster with half or more away frees nothing by audit.
- **A node with a space's directory unopened never answers "none"** (stage 3): it cannot say.
- **An unclaimed copy's window** stays `garbage_grace`, 30 days by default (docs/guide/objects.md:49), then stage 3's answers besides.
  Changed by stage 3: a node with no space open keeps such a copy for ever today.
- **No way back:** any commit writes tagged claims, on the author and on each 0.9.0 peer that claims for it, and the lease space
  commits too. So the first commit after the upgrade ends the rollback. It goes **first**
  in the release notes (the coordinator, who plans each cluster's move as one-way with the maintainer), and in the docs.
- **The old forms are removed** with the v20 cut, which reads no untagged claim; that release has no number yet.

**For the v20 cut:** a holder without a space has only its id, a hash of a name it does not know, so it cannot compute the
v20 id. The prepare's old-to-new map must carry space ids, from the nodes that hold the space.

## Stage 1, as written (2026-12-21, 6001c2540 and 47a33fc86; state of its runs in ACTIVE.md)

As designed below, with these settled in the writing: `contract::claims_gate` is due and nothing else;
`Collector::claims_pass` shares the sweep and prune with `data_step` and reads, builds and publishes no inventory;
`InventoryCurrency::by_claims()` is asked under the claim stripe and again with the copy marked, so an owner or space
that comes meanwhile keeps the copy; `heads::open_register_spaces` is the one count of open spaces, thread-safe. An
inventory a gone owner left is not read. `gc.skipped` no longer counts these passes; `gc.passes` does.

## Stage 1, the design from the code (2026-12-21; line numbers are `build/wt-holder`, off `develop` 70a6b2cb8)

**The three reds are seen (build-host-1, 3530404f6, 2026-12-21 12:14Z; gate-holder.out):** each still holds the copy no claim keeps, as the
design says, and the two guards beside them pass. The code is being written on `feature/holder-sweep`.

- **Already there:** with no owner, `CollectorOptions::data_sweepable` (node.cpp:824) lets the sweep take only an object
  claimed here and wholly released. That is the holder's rule; what stops it is the gates round it.
- **The gates that stop it with no space open:** `gc_pass_locked` returns first (node.cpp:882); past it,
  `RegisterReachability::release_head()` is none with no space open (register_reachability.cpp:214), and `data_gate`
  shuts on that (contract/gates.cpp:70). So removing the first check alone frees nothing.
- **The change:** a pass of the collector for a node with neither owner nor open space: the DATA sweep on the claims alone
  (no inventory built, **none published**, no release, no CONTROL step), then the prune. An empty inventory must never
  be published for it: `remove_here` and repair would read it as "nothing is referenced". `gc_step` keeps its order:
  claim check, sighting matured, claim check again under the mark, orphan grace (at least the 5 minute retry window).
- **The instant delete** (store/remove.cpp:91): with neither owner nor open space, the claims decide: any claim left keeps the copy;
  a record with every claim released lets it go; no record keeps it. A node that has an owner or a space keeps today's rule
  whole (no inventory, incomplete, or behind: kept). `InventoryCurrency` is where the node says which it is.
- **Why it is safe:** releasing an object with no claim record leaves no record (ledger/retention.cpp:176), so a copy made by
  repair, which carries no claim, never looks released and is kept until stage 3. In the start window a sighting is
  forgotten while the object is live, so the whole grace runs again from the first pass that sees it unreferenced.
- **The hazard that stays until stage 3 (sets travel), to state in the docs:** a holder that was away when an object was
  referenced again has only the old, released claim, and frees its copy. The nodes claimed at that commit keep theirs, so this
  costs a copy that repair restores, unless every one of them is lost first. Reason to land stage 3 in 0.9.0 too if it can be; to put to
  the maintainer when stage 1 is green, not before.
- **Tests to change with the code, never deleted:** `NodeMaintenance.WithNoProviderTheCollectorRemovesNothingAndSaysSo` (:107; an unclaimed
  orphan is still kept, the words and counters change), `StoreRemove.ANodeWithNoInventoryPublishedKeepsItsCopy` (:442).

**Tests, split (3530404f6, replacing f45695cec's two), seen red:** the sweep, claims released on each node directly, the copy kept
inside the grace and gone after it, a claimed copy kept: `NodeMaintenance.AHolderWithNoOwnerAndNoSpaceOpenFreesWhatNoClaimKeeps` and
`NodeMaintenance.AHolderRestartedBeforeAnySpaceIsReopenedFreesWhatNoClaimKeeps`. The instant delete, with a shared and a never-claimed copy kept:
`StoreRemove.AHolderWithNoOwnerAndNoSpaceOpenDecidesByItsClaims`. Still to write with the code: an owner registered with no current inventory keeps.

**The change, piece by piece:**

- `store/remove.h`, `InventoryCurrency`: a third answer beside `behind` and `owned`, default false: whether the claims alone decide here (neither owner
  nor open space). `Node::Currency` answers it false with an owner registered, false while `_currency_open` is false (starting or stopping), else
  `open_spaces() == 0`. `remove_here` asks before deciding and again once the deletions are marked, as it does `behind`: an owner or space
  that came between keeps them all. With no claim record: `absent` when no copy is here, else `kept_referenced`.
- An inventory left by an owner since gone is not read then: the claims decide. Test for it, with the code.
- `contract/gates`: a gate for this pass, due and not busy only. `ledger::Collector`: a pass that runs that gate, the DATA sweep and the prune; the sweep's
  body shared with `data_step`, not copied. Its `superseded` is an owner or space having come since the pass began.
- `node.cpp:882`: runs that pass instead of returning; counted in `gc.passes`, `gc.state` says it ran on the claims alone and why. Status before
  the first pass (:1759) says the same, not "removes nothing". `collector()`, `publish_inventory()` and the inventory step before repair (:1458) keep their checks.
- Comments to bring true: `remove.h` (states, `RemoveReplica`, `remove_here`), `node.h:281,288,767`, `register_reachability.h:66`, `collector.h` (`data_sweepable`, the pass),
  `store_remove_test.cpp:103-107`. Docs: the registers guide, the collector and remove docs, CHANGELOG.

## The work as first planned (done: steps 1 to 3)


1. **Claims and releases.** Trace how a claim reaches an object's holders and how a release does: who sends
   it, to whom, when, what orders a release against a later claim, what a holder that was away misses, and
   whether a holder can prove its claims complete. Start at `store/remove.cpp:59-104` (`release_observed`,
   `claims.claims`), `ledger/collector.cpp` (release step, `tombstone_step`), `ledger/retention_ledger.h`,
   `contract/object_ledger.h`, the `retain_objects` path in `store/distributed_store.cpp`, and
   `heads/register_reachability.h`. Paths and lines in the report.
2. **The liveness audit.** For each promise (deletion, repair, tombstones, leases, set-aside heads, sightings,
   CONTROL sweep, head-space census), say whether a test proves it eventually happens on every node
   configuration: owner; spaces open; neither; just restarted; storage-only. A list of gaps with file
   references.
3. Bring both to the maintainer. He chooses. Then tests first, red before green: an ordinary delete with a
   holder that has no word, and node 4 dropping its copy in the split test.

## Who waits

- The coordinator ("Lir Development Cluster") holds its design question to the maintainer; it has the
  quotes and the live-versus-latent facts above. It recommended the catalogue on my proposal: tell it the
  maintainer rejected that, and why.
- Mimir, Anghammarad and Ilmarinen should not design round this: it is Dagda's fault and is fixed here.
- Fix (2) of the push-back work (tombstones to absent members) waits on this: it is the same question.

## References held in agreement registers (recommended to the coordinator, 2026-12-23)

A Dannan agreement register's value is opaque to Dagda, so a reference held only there is invisible to the
collector: kept for ever today, and freed while still named once stage 1 (an object also claimed, every claim
released) or stage 3 (the unclaimed rule) lands. Every system naming objects from agreement is reached
(Anghammarad, Kvasir's manifests, Mimir's ranges, Lugh). Recommended: an agreement space is a claim space
like any other, and its host answers the audit. The host claims what an agreement change names before
committing it; on each node serving the space the host gives Dagda, in the composition root, a reader that
says which of a page of ids the space still names at its chosen value, with that version; the audit asks it
in place of an inventory, and the unclaimed rule asks it too. No reader, or no answer: holders keep and say
why. Rejected: parsing references from agreement values (a format in Dannan's opaque values), a global
reachability provider (a view of the domain), mirroring into register spaces (writes twice). Rides stage 2
(0.10.0, v20). Until then the rule, documented from 0.9.0: an object named from an agreement register is
also named from a Dagda register or head space, or claimed. Accepted by the coordinator 2026-12-23: the reader's port goes in stage 2's red tests; the interim rule is documented on develop (6136bfde0).
