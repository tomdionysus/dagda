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
`SimStore.NodesCutOffTogetherCopyNothingDeletedToTheMajority`, feature/return-pushback 678ca2ed3, node 4).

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
part done; the facts so far, all at feature/upgrade-check b9b7ea17a:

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

**Direction being evaluated (not chosen, for the maintainer):** finish the reference list and make it the
holder's only authority. The reference state of an object lives on that object's holders and nowhere
else; the nodes that hold a space (the only ones that can trace it) send releases to the holders as they
send claims, owed to absent holders and paid on return; the claim state replicates among an object's
holders with the object (put, repair, return), joining by maximum; every DATA holder runs the sweep on
its claim state alone, whatever is open; a claim names its space so a holder can audit an old claim
against a node that holds that space. No node gains a domain-wide view.

**Still to read before the report:** whether a register commit issues any release or remove today;
whether repair and prompt replication carry claims to a new holder (`store/storage_server.cpp:205`,
`:430`, the repair path); how a head exchange finds the nodes holding a space; what the owed ledger can
carry (`ledger/owed_copies.h`); what layout v20 (`2026-12-06-layout-v20.md`) fixes of the claim record;
then step 2, the liveness audit.

## The work, reading only, in order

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
