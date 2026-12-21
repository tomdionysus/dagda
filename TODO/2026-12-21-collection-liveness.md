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
