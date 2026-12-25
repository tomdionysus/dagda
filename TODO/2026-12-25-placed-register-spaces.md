# Register spaces held by some nodes (L2), 0.10.0

Ordered by the coordinator, 2026-12-25: designed first, sent to it, no code before its answer. **State: inputs
gathered; the design is not written.** All of what follows is from reading; nothing was run or measured.

## What it is bound by

- The maintainer, 2026-12-24: any number of nodes, which come and go, add redundancy and capacity; no node special, no
  permanent role special. Full replication stays a valid case, so `every_node` stays.
- L2's holder rule (`2026-11-05-heads-plan.md`): the majority, the leases and the collector's sweep answers count the space's
  holders, not the roster; a departed holder is replaced by placement, by capacity, and its history is moved before it
  stops counting; the lease records go under the same rule. Its test is C12, `HeadsPlacement.ThreeReplicasOnFiveNodes`.
- D1 (`2026-11-13-three-systems-design.md`): N nodes, the owner's salt, restricted to nodes advertising a capability, the
  replica set given as evidence. A node outside the set holds nothing of the space; its reads are forwarded and fail closed.
- Dannan's placement design with L2's five asks taken: versioned sets; a counted view (members not retired) and a wanted
  view (active); `on_roster` with the old and new versions; `Placement::founded()` and `on_founded`; `Nodes::members()` the
  counted view after founding. Weighted rendezvous over the agreed roster; holders keep a lost slot's data until it is handed over.
- Node-by-node upgrades are required from 0.10.0.

## Today's code (feature/stack-090, 1821b2a29)

`Policy::Kind::replicas` exists and `policy_refusal` refuses it. These count or ask every node:

- `heads/exchange.cpp`: `publish_to_active` (941); `majority_nodes`, from `nodes().members()` (943), used by `confirm` (951) and
  `read_by_majority` (1560); `discover_or_form` (1461) and `read_base` (1536), over `active()`; `others` (1548).
- `heads/caught_up.cpp`, `heads/space.cpp`, `heads/spaces.cpp` (claims at `ClaimScope::every_node`), `heads/head_records.h` and
  `heads/lease_space.h` (an every-node policy).

## What the design must settle

1. What `held`, `needed` and `members` count: the space's holders at one roster version, by the counted view.
2. How holders are chosen: scheme, salt, capability, count, and a roster smaller than the count.
3. Handover: majorities in the old and the new set until the new holders have caught up.
4. Reads and commits from a node that is no holder, and the evidence that names the set.
5. Founding: it waits for `Placement::founded()`; no founder is special.
6. Leases and caught-up under the same rule.
7. The collector. A node holding a space's DATA or CONTROL without the space must not free it. This rests on collection
   liveness stage 2 (the space in the claim, the audit) and stage 3 (holders' answers).
8. Claims of CONTROL on the space's holders rather than on every node. No code on claims following placement until it is sequenced.
9. `HeldEvidence` for safe-to-remove.
10. The upgrade from 0.9.0, node by node.

## Lir's needs (its message, 2026-12-25; a request to weigh, not a shape to build to)

Wills: one register per connection, `<node id>/<connection token>`; put before CONNACK, removed when the connection ends;
when a node goes, whoever takes its lease lists the prefix, removes each and publishes it.

1. A will outlives its own node and preferably one more loss: 3 holders, or every member of a smaller cluster.
2. Holders are placement's choice and move; any node can put, remove and read, holder or not.
3. `held` counts distinct agreed members with the commit durable, the author only if it is one; the evidence tells whether
   a node other than the author has it. Copies in transit and a departing holder's copy are not counted.
4. Listing a prefix from any node is complete or says it could not be, during a handover too.
5. A remove tells whether a value was there; a removed key does not come back from a replaced or returning holder.
6. A node that is no holder can learn that another node removed one of its keys, after a heal too: a watch by prefix or its like.
7. Several keys in one commit, or what replaces it if keys can fall to different holders.

Client ids and retained messages, besides:

8. A node cut off from every holder still accepts the write, reports it short of its majority and hands it over later;
   later write wins at the heal.
9. An ordered listing by topic prefix and notice of changes from any node; a read of one key. If a holder must be asked, the
   cost, and "could not read" distinct from "nothing there".

If 8 or 9 does not fit the first version, wills alone need 1 to 7, and the design says so for the coordinator to place.
Open, the maintainer's and not yet asked by Lir: whether a CONNECT with a will is refused when no other node confirms a copy.
