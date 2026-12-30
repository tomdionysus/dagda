# TODO: what each file is

`ACTIVE.md` is the plan: Resume here, the open items with their owner and wait, and the Decisions that still
govern. `COMPLETED.md` is the record, newest first, with gate counts. The dated files are designs and audits;
their state as of 2026-12-11:

## Live: being built or waiting to be

| File | What | State |
|---|---|---|
| `2026-12-06-wrap2.md` | P0: the post-quantum key wrap | Built on `feature/wrap2`; gating |
| `2026-12-06-layout-v20.md` | P0: SHA-384 layout v20, in place | Ids built; prepare in 0.9.0, the cut the minor after |
| `2026-12-07-retire-and-edge.md` | Retiring a node from canonical hosting | Designed with the maintainer; the contract shape goes to him before code |
| `2026-12-01-lease-secret.md` | The lease-bound secret, for Manannan | Agreed; not built |
| `2026-12-01-acceptor-store.md` | The durable AcceptorStore | Proposed; waits on Kvasir |
| `2026-12-11-restored-node.md` | A restored node loses writes: the guard, first in 0.8.6 | Accepted 2026-12-11; tests first |
| `2026-12-11-forgotten-node.md` | A register space releasing what a forgotten node claimed: the fault and its mend | In 0.8.5 |
| `2026-12-11-upgrade-check.md` | Checking a stopped store before an upgrade | Draft by reading; to the coordinator at 0.8.5's tag |
| `2026-12-11-notes-085.md` | 0.8.5's findings, reasons and rulings | Settled; the work is in `ACTIVE.md` |
| `2026-12-21-collection-liveness.md` | P0: a holder with no word on what is referenced frees nothing | Open; reading only, held for the maintainer |
| `2026-12-24-collector-proof.md` | How the collector learns that an author is a space's own; the fix for 0.9.0 | Accepted 2026-12-24; nothing built yet |
| `2026-12-26-cluster-design-dagda-half.md` | Dagda's half of the cluster design (Dannan's draft 4f): the state table's rows, every condition raised and how it was taken | Agreed 2026-12-26; the build order is in `ACTIVE.md`; step 1 (the version 10 header) done |
| `2026-12-27-collection-rethink.md` | The collection rule rethought (draft 3): old data safe, new data safe, the way back, the operator's check | The master for 0.9.0; tests first, product code not begun |
| `2026-12-27-collection-rule.md` | The collection rule as it stood before the rethink, several heads included | Input to draft 3 |
| `2026-12-28-macha-control-evidence.md` | What Macha changes to read a CONTROL claim's evidence | For Macha's session, when it opens; needs 0.9.0 |
| `2026-12-30-real-clock-waits.md` | The survey of waits on the real clock (LDC's ask (b)): four kinds, every product site | Input to item 6, parts (1) to (3); sent to LDC |
| `2026-12-11-repair-unnamed.md` | Repair of what nothing names, 0.8.6 | Accepted 2026-12-11; after the restore guard |
| `2026-12-11-journal-damage.md` | Damage in the middle of a journal, 0.8.6 | Accepted 2026-12-11: the mend in 0.8.5, the rest second in 0.8.6 |

## Reference: still binding, read when the subject comes up

| File | What |
|---|---|
| `2026-11-03-stack.md` | How Dannan, Dagda and Lugh divide the work: the stack's one copy |
| `2026-11-03-macha-store-requirements.md` | Macha's store requirements: the port's gates |
| `2026-11-05-test-mapping.md` | Every Macha case mapped to Dagda's: no case removed |
| `2026-11-13-three-systems-design.md` | Macha, Lugh and Lir as first-class hosted systems |
| `2026-11-14-macha-store-map.md`, `macha-store-map/` | Macha's store call by call onto Dagda: the bar |
| `2026-11-20-dependants.md` | What each dependant uses and needs |
| `2026-11-20-special-roles-audit.md` | No special roles or nodes: the audit |
| `2026-11-20-duplication-audit.md` | Shared function lives in the lowest project: the audit |

## Done: the record of a design that shipped

| File | Shipped |
|---|---|
| `2026-11-05-heads-plan.md` | Heads, H1 to H30 |
| `2026-11-12-journal-mapping.md` | Macha's journal lines restored |
| `2026-11-15-side-by-side-harness.md` | The harness and its figures |
| `2026-11-16-repair-redesign.md` | Repair stages 1 to 4 |
| `2026-11-19-migrate-speed.md` | 0.3.1 |
| `2026-12-10-convergence-thread.md` | 0.8.4 |
| `2026-11-20-louhi-reads.md` | 0.5.0 to 0.6.0, all but the AcceptorStore |
| `2026-11-20-register-map.md` | 0.5.0 |
| `2026-11-23-head-backed-leases.md` | 0.5.0 |
| `2026-11-29-nanny-audit.md` | 0.5.1, items 1 to 10; item 11 is an open item in `ACTIVE.md` |
| `2026-12-01-caught-up.md` | 0.6.0 |

## Historical

| File | Why kept |
|---|---|
| `2026-11-05-second-cutover.md` | Macha's cutover stopped being Dagda's concern (2026-11-20) |
| `2026-11-10-dagda-capabilities.md` | The capability report at 0.1.3, for the port's review |
| `2026-12-26-working-notes.md` | Working notes to 26 December, moved out of `ACTIVE.md`; the detail behind items still open there |
